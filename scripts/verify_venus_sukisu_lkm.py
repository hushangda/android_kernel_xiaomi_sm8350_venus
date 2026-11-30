#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Check Venus SukiSU LKM artifacts; ksuinit resolves unexported symbols.

This is a static check, not proof of successful boot. Refuse ambiguous loader
symbol names and files changed during verification. Never rewrite artifacts.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys


def digest(path):
    h = hashlib.sha256()
    with path.open('rb') as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b''):
            h.update(chunk)
    return h.hexdigest()


def stamp(path):
    s = path.stat()
    return (s.st_dev, s.st_ino, s.st_size, s.st_mtime_ns, s.st_ctime_ns)


def require(condition, message):
    if not condition:
        raise ValueError(message)


def elf_header(data, label, types):
    require(len(data) >= 64 and data[:4] == b'\x7fELF', label + ': invalid ELF')
    require(data[4:7] == b'\x02\x01\x01', label + ': expected ELF64 little endian')
    h = struct.unpack_from('<HHIQQQIHHHHHH', data, 16)
    require(h[0] in types, label + ': unexpected ELF type')
    require(h[1] == 183, label + ': expected AArch64 (EM_AARCH64=183)')
    return h


def module_data(data):
    h = elf_header(data, 'module', (1,))
    shoff, shentsize, shnum, shstrndx = h[5], h[10], h[11], h[12]
    require(shentsize == 64 and shnum > 0, 'module: unsupported section table')
    require(shoff + shentsize * shnum <= len(data), 'module: truncated section table')
    sections = [struct.unpack_from('<IIQQQQIIQQ', data, shoff + i * 64)
                for i in range(shnum)]
    require(shstrndx < shnum, 'module: invalid section name table')

    def payload(section):
        off, size = section[4], section[5]
        require(off + size <= len(data), 'module: section outside ELF')
        return data[off:off + size]

    def string(table, off):
        require(off < len(table), 'module: invalid string offset')
        end = table.find(b'\0', off)
        require(end >= off, 'module: unterminated ELF string')
        return table[off:end].decode('utf-8', errors='strict')

    names = payload(sections[shstrndx])
    named = {string(names, s[0]): s for s in sections}
    require('.symtab' in named and '.modinfo' in named, 'module: missing symtab/modinfo')
    symtab = named['.symtab']
    require(symtab[9] == 24 and symtab[5] % 24 == 0, 'module: invalid symbol entries')
    require(symtab[6] < shnum, 'module: invalid symbol string table')
    strings = payload(sections[symtab[6]])
    unresolved = {}
    symbols = payload(symtab)
    for i in range(0, len(symbols), 24):
        name, info, _other, shndx, _value, _size = struct.unpack_from('<IBBHQQ', symbols, i)
        if shndx == 0 and name:
            unresolved.setdefault(string(strings, name), set()).add(info >> 4)
    modinfo = {}
    for item in payload(named['.modinfo']).split(b'\0'):
        if b'=' in item:
            key, value = item.decode('utf-8').split('=', 1)
            modinfo.setdefault(key, []).append(value)
    versions = {name: s[5] for name, s in named.items()
                if name in ('__versions', '__version_ext_crcs', '__version_ext_names')}
    return unresolved, modinfo, versions


def loader_name(name):
    # Match userspace/ksuinit/src/lib.rs: '$' has precedence over '.llvm.'.
    pos = name.find('$')
    if pos < 0:
        pos = name.find('.llvm.')
    return name if pos < 0 else name[:pos]


def config_values(text):
    result = {}
    for line in text.splitlines():
        if line.startswith('CONFIG_') and '=' in line:
            key, value = line.split('=', 1)
            result[key] = value
        elif line.startswith('# CONFIG_') and line.endswith(' is not set'):
            result[line[2:-11]] = 'n'
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out', required=True, type=Path)
    parser.add_argument('--module', type=Path)
    args = parser.parse_args()
    out = args.out.resolve()
    module = (args.module or out / 'drivers/kernelsu/kernelsu.ko').resolve()
    report = {'ok': False, 'out': str(out), 'module': str(module),
              'checks': {}, 'errors': [], 'sha256': {},
              'limits': ['Static artifact verification; device boot and runtime kallsyms still require validation.',
                         'Distinct addresses for a required normalized loader name are rejected as ambiguous.']}
    snapshots = {}

    def track(path):
        require(path.is_file(), 'required file missing: ' + str(path))
        snapshots[path] = stamp(path)
        return path

    def check(name, condition, detail):
        report['checks'][name] = {'ok': bool(condition), 'detail': detail}
        if not condition:
            report['errors'].append(name + ': ' + str(detail))

    try:
        config_path = track(out / '.config')
        config = config_values(config_path.read_text())
        expected = {'CONFIG_KSU': 'm', 'CONFIG_MODULES': 'y',
                    'CONFIG_KPROBES': 'y', 'CONFIG_KALLSYMS': 'y',
                    'CONFIG_KALLSYMS_ALL': 'y', 'CONFIG_MODVERSIONS': 'n'}
        actual = {key: config.get(key, 'n') for key in expected}
        check('config', actual == expected, {'actual': actual, 'expected': expected})
        track(module)
        vmlinux = track(out / 'vmlinux')
        uts = track(out / 'include/generated/utsrelease.h')
        builtin = track(out / 'modules.builtin')
        symvers = track(out / 'Module.symvers')
        autoconf = track(out / 'include/generated/autoconf.h')
        defines = dict(re.findall(r'^#define\s+(CONFIG_\w+)\s+(\S+)',
                                  autoconf.read_text(), re.M))
        expected_defines = {'CONFIG_KSU_MODULE': '1', 'CONFIG_MODULES': '1',
                            'CONFIG_KPROBES': '1', 'CONFIG_KALLSYMS': '1',
                            'CONFIG_KALLSYMS_ALL': '1'}
        synced = all(defines.get(k) == v for k, v in expected_defines.items())
        synced = synced and 'CONFIG_KSU' not in defines and 'CONFIG_MODVERSIONS' not in defines
        check('generated_config', synced, {key: defines.get(key)
              for key in (*expected_defines, 'CONFIG_KSU', 'CONFIG_MODVERSIONS')})
        unresolved, modinfo, versions = module_data(module.read_bytes())
        with vmlinux.open('rb') as stream:
            elf_header(stream.read(64), 'vmlinux', (2, 3))
        check('elf', True, 'module ELF64/LE/AArch64 ET_REL; vmlinux ELF64/LE/AArch64')
        check('module_name', modinfo.get('name') == ['kernelsu'], modinfo.get('name'))
        check('symbol_versions', all(size == 0 for size in versions.values()),
              {'CONFIG_MODVERSIONS': actual['CONFIG_MODVERSIONS'], 'sections': versions,
               'absent_or_empty_accepted': True})
        release_match = re.search(r'^#define\s+UTS_RELEASE\s+"([^"]+)"', uts.read_text(), re.M)
        require(release_match is not None, 'cannot parse UTS_RELEASE')
        release = release_match.group(1)
        vermagic = release + ' '
        for key, text in [('CONFIG_SMP', 'SMP ')]:
            if config.get(key) == 'y':
                vermagic += text
        if config.get('CONFIG_PREEMPT_RT') == 'y':
            vermagic += 'preempt_rt '
        elif config.get('CONFIG_PREEMPT_BUILD') == 'y':
            vermagic += 'preempt '
        for key, text in [('CONFIG_MODULE_UNLOAD', 'mod_unload '),
                          ('CONFIG_MODVERSIONS', 'modversions ')]:
            if config.get(key) == 'y':
                vermagic += text
        vermagic += 'aarch64'
        if any(config.get(key) == 'y' for key in ('CONFIG_RANDSTRUCT_FULL', 'CONFIG_RANDSTRUCT_PERFORMANCE')):
            seed = track(out / 'include/generated/randstruct_hash.h').read_text()
            seed_match = re.search(r'#define\s+RANDSTRUCT_HASHED_SEED\s+"([^"]+)"', seed)
            require(seed_match is not None, 'cannot parse RANDSTRUCT_HASHED_SEED')
            vermagic += 'RANDSTRUCT_' + seed_match.group(1)
        report['utsrelease'] = release
        check('vermagic', modinfo.get('vermagic') == [vermagic],
              {'actual': modinfo.get('vermagic'), 'expected': vermagic})
        builtin_hits = [line for line in builtin.read_text().splitlines()
                        if re.search(r'(^|/)kernelsu(?:/|\.ko$)', line)]
        check('modules_builtin', not builtin_hits, builtin_hits)
        nm = shutil.which('llvm-nm') or shutil.which('nm')
        require(nm is not None, 'llvm-nm or nm required in PATH')
        command = subprocess.run([nm, '-P', '-n', '--defined-only', str(vmlinux)],
                                 text=True, capture_output=True, env={**os.environ, 'LC_ALL': 'C'})
        require(command.returncode == 0, 'nm failed: ' + command.stderr.strip())
        defined = {}
        builtin_symbols = []
        for line in command.stdout.splitlines():
            fields = line.split()
            if len(fields) < 3 or len(fields[1]) != 1:
                continue
            name, kind, value = fields[:3]
            if kind in ('U', 'N', 'n', '?'):
                continue
            try:
                address = int(value, 16)
            except ValueError:
                continue
            key = loader_name(name)
            if key:
                defined.setdefault(key, set()).add(address)
            if key.startswith(('ksu_', 'kernelsu_')):
                builtin_symbols.append(name)
        check('no_builtin_ksu', not builtin_symbols, sorted(set(builtin_symbols)))
        missing = sorted(name for name in unresolved if name not in defined or defined[name] == {0})
        ambiguous = {name: [hex(addr) for addr in sorted(defined[name])]
                     for name in sorted(unresolved) if len(defined.get(name, ())) > 1}
        exported = {fields[1] for line in symvers.read_text().splitlines()
                    if len(fields := line.split()) >= 3 and fields[2] == 'vmlinux'}
        nonexported = sorted(set(unresolved) - exported)
        report['symbols'] = {'undefined_total': len(unresolved),
                             'exported_by_vmlinux': len(set(unresolved) & exported),
                             'resolved_unexported_count': len([name for name in nonexported
                                                              if name in defined and name not in missing]),
                             'unexported': nonexported,
                             'weak_undefined': sorted(name for name, bindings in unresolved.items() if 2 in bindings),
                             'missing': missing, 'ambiguous': ambiguous}
        check('all_symbols_resolvable', not missing and not ambiguous and bool(unresolved),
              {'missing': missing, 'ambiguous': ambiguous, 'undefined_total': len(unresolved)})
        for label, path in [('module', module), ('vmlinux', vmlinux), ('config', config_path)]:
            report['sha256'][label] = digest(path)
        changed = [str(path) for path, before in snapshots.items()
                   if not path.exists() or stamp(path) != before]
        check('stable_files', not changed, changed)
    except (OSError, ValueError, UnicodeError, struct.error) as error:
        report['errors'].append(str(error))
    report['ok'] = not report['errors']
    print(json.dumps(report, ensure_ascii=False, indent=2, sort_keys=True))
    return 0 if report['ok'] else 1


if __name__ == '__main__':
    sys.exit(main())
