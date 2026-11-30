#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Pack a temporary Venus boot-v3 image with a custom SukiSU LKM. Never flash.

Preserve every unrelated newc record byte-for-byte. Refuse already-patched
ramdisks, unexpected padding/tails, changed inputs, and existing output paths.
"""
import argparse
import ctypes
import gzip
import hashlib
import io
import json
import os
from pathlib import Path
import re
import stat
import struct
import sys
import tempfile
import zlib

PAGE = 4096
V3_HEADER = 1580
TARGETS = {b'init', b'init.real', b'kernelsu.ko', b'ksu_config'}


def require(ok, message):
    if not ok:
        raise ValueError(message)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def align(size, boundary=PAGE):
    return (size + boundary - 1) // boundary * boundary


def stamp(path):
    s = path.stat()
    return (s.st_dev, s.st_ino, s.st_size, s.st_mtime_ns, s.st_ctime_ns)


def gzip_one(data, label):
    decoder = zlib.decompressobj(31)
    raw = decoder.decompress(data) + decoder.flush()
    require(decoder.eof and not decoder.unused_data and not decoder.unconsumed_tail,
            label + ': incomplete gzip or extra data/member')
    return raw


def deterministic_gzip(raw):
    output = io.BytesIO()
    with gzip.GzipFile(filename='', mode='wb', fileobj=output,
                       compresslevel=9, mtime=0) as stream:
        stream.write(raw)
    return output.getvalue()


def parse_boot(data):
    require(len(data) >= PAGE and data[:8] == b'ANDROID!', 'invalid Android boot header')
    kernel_size, ramdisk_size = struct.unpack_from('<II', data, 8)
    header_size = struct.unpack_from('<I', data, 20)[0]
    version = struct.unpack_from('<I', data, 40)[0]
    require(version == 3 and header_size == V3_HEADER, 'only boot v3/header_size=1580 supported')
    require(kernel_size > 0 and ramdisk_size > 0, 'kernel and ramdisk must be nonempty')
    ramdisk_start = PAGE + align(kernel_size)
    end = ramdisk_start + align(ramdisk_size)
    require(len(data) == end, 'boot size mismatch: truncated image or unexpected trailing data')
    for label, padding in [('header', data[header_size:PAGE]),
                           ('kernel', data[PAGE + kernel_size:ramdisk_start]),
                           ('ramdisk', data[ramdisk_start + ramdisk_size:end])]:
        require(not any(padding), label + ': nonzero alignment padding unsupported')
    return data[:PAGE], data[PAGE:PAGE + kernel_size], data[ramdisk_start:ramdisk_start + ramdisk_size]


def canonical_name(name):
    require(name and not name.startswith(b'/'), 'newc: empty or absolute path unsupported')
    parts = [part for part in name.split(b'/') if part not in (b'', b'.')]
    require(b'..' not in parts, 'newc: parent path component unsupported')
    return b'/'.join(parts)


def parse_newc(raw):
    view, offset, entries = memoryview(raw), 0, []
    while offset < len(raw):
        start = offset
        require(offset + 110 <= len(raw), 'newc: truncated header')
        require(raw[offset:offset + 6] == b'070701', 'newc: only 070701 archives supported')
        try:
            fields = [int(raw[offset + 6 + i * 8:offset + 14 + i * 8], 16) for i in range(13)]
        except ValueError as error:
            raise ValueError('newc: invalid hexadecimal field') from error
        filesize, namesize = fields[6], fields[11]
        require(namesize > 1, 'newc: invalid name size')
        name_start, name_end = offset + 110, offset + 110 + namesize
        data_start = align(name_end, 4)
        data_end = data_start + filesize
        offset = align(data_end, 4)
        require(offset <= len(raw), 'newc: record outside archive')
        name = raw[name_start:name_end]
        require(name.endswith(b'\0') and b'\0' not in name[:-1], 'newc: invalid path terminator')
        name = name[:-1]
        key = canonical_name(name)
        require(fields[12] == 0, 'newc: unexpected checksum for 070701')
        entry = {'name': name, 'key': key, 'fields': fields,
                 'data': view[data_start:data_end], 'raw': view[start:offset]}
        if name == b'TRAILER!!!':
            require(filesize == 0 and offset == len(raw), 'newc: trailer data or extra archive tail')
            return entries, entry
        entries.append(entry)
    raise ValueError('newc: missing trailer')


def newc_record(name, fields, data):
    values = list(fields)
    values[6], values[11], values[12] = len(data), len(name) + 1, 0
    require(all(0 <= item <= 0xffffffff for item in values), 'newc field overflow')
    record = bytearray(b'070701' + b''.join(f'{value:08x}'.encode('ascii') for value in values))
    record.extend(name + b'\0')
    record.extend(b'\0' * (-len(record) % 4))
    record.extend(data)
    record.extend(b'\0' * (-len(record) % 4))
    return record


def elf64(data, label, allowed):
    require(len(data) >= 64 and data[:7] == b'\x7fELF\x02\x01\x01',
            label + ': expected ELF64 little endian')
    header = struct.unpack_from('<HHIQQQIHHHHHH', data, 16)
    require(header[0] in allowed and header[1] == 183,
            label + ': expected AArch64 and compatible ELF type')
    return header


def check_loader(data):
    header = elf64(data, 'ksuinit', (2, 3))
    phoff, phsize, phnum = header[4], header[8], header[9]
    require(phsize == 56 and phnum > 0 and phoff + phsize * phnum <= len(data),
            'ksuinit: invalid program headers')
    loads = 0
    for i in range(phnum):
        kind, _flags, offset, _vaddr, _paddr, size, _memsize, _align = struct.unpack_from(
            '<IIQQQQQQ', data, phoff + i * phsize)
        require(kind != 3, 'ksuinit: PT_INTERP present; a static loader is required')
        require(offset + size <= len(data), 'ksuinit: program segment outside ELF')
        loads += kind == 1
        if kind == 2:
            require(size % 16 == 0, 'ksuinit: invalid dynamic segment')
            for at in range(offset, offset + size, 16):
                tag, _value = struct.unpack_from('<qQ', data, at)
                if tag == 0:
                    break
                require(tag != 1, 'ksuinit: DT_NEEDED present; external libraries unsupported')
    require(loads > 0, 'ksuinit: no loadable segment')


def patch_ramdisk(raw, loader, module):
    entries, trailer = parse_newc(raw)
    targets = [entry for entry in entries if entry['key'] in TARGETS]
    require(len(targets) == 1 and targets[0]['key'] == b'init',
            'ramdisk must have exactly one init and no init.real/kernelsu.ko/ksu_config')
    old_init = targets[0]
    require(stat.S_IFMT(old_init['fields'][1]) in (stat.S_IFREG, stat.S_IFLNK),
            'original init must be a regular file or symlink')
    inode = max(entry['fields'][0] for entry in [*entries, trailer]) + 1
    require(inode + 2 <= 0xffffffff, 'no room for three unique newc inode numbers')

    def regular(name, mode, content, number):
        return newc_record(name, [number, stat.S_IFREG | mode, 0, 0, 1, 0,
                                 0, 0, 0, 0, 0, 0, 0], content)

    rebuilt = bytearray()
    for entry in entries:
        if entry is old_init:
            rebuilt.extend(regular(b'init', 0o755, loader, inode))
            rebuilt.extend(newc_record(b'init.real', entry['fields'], entry['data']))
        else:
            rebuilt.extend(entry['raw'])
    rebuilt.extend(regular(b'kernelsu.ko', 0o644, module, inode + 1))
    rebuilt.extend(regular(b'ksu_config', 0o644, b'', inode + 2))
    rebuilt.extend(trailer['raw'])
    after, after_trailer = parse_newc(rebuilt)
    preserved_before = [entry['raw'] for entry in entries if entry is not old_init]
    preserved_after = [entry['raw'] for entry in after if entry['key'] not in TARGETS]
    require(preserved_before == preserved_after and trailer['raw'] == after_trailer['raw'],
            'internal check: unrelated newc records changed')
    actual = {entry['key']: entry for entry in after if entry['key'] in TARGETS}
    require(len(actual) == 4, 'internal check: target entries missing')
    old_fields, real_fields = old_init['fields'][:], actual[b'init.real']['fields'][:]
    old_fields[11] = real_fields[11]
    require(old_fields == real_fields and old_init['data'] == actual[b'init.real']['data'],
            'internal check: original init metadata/data changed')
    return rebuilt, {'original_records_including_trailer': len(entries) + 1,
                     'output_records_including_trailer': len(after) + 1,
                     'preserved_records_including_trailer': len(preserved_before) + 1,
                     'preserved_records_byte_identical': True, 'trailer_byte_identical': True,
                     'changed_names': ['init', 'init.real', 'kernelsu.ko', 'ksu_config'],
                     'replaced': ['init'], 'added': ['init.real', 'kernelsu.ko', 'ksu_config'],
                     'original_init_name': old_init['name'].decode('utf-8', errors='backslashreplace'),
                     'new_inodes': {'init': inode, 'kernelsu.ko': inode + 1, 'ksu_config': inode + 2}}


def kernel_info(data):
    raw = gzip_one(data, 'kernel') if data.startswith(b'\x1f\x8b') else data
    require(len(raw) >= 64 and raw[56:60] == b'ARM\x64', 'kernel: missing ARM64 Image magic')
    banners = [match.group().decode('utf-8', errors='replace') for match in
               re.finditer(rb'Linux version [0-9][^\x00\r\n]{1,2048}', raw)]
    numbered = list(dict.fromkeys(banner for banner in banners
                                 if re.search(r'#\d+\b', banner)))
    require(len(numbered) <= 1, 'kernel: conflicting numbered Linux banners')
    banner = numbered[0] if numbered else (banners[0] if banners else None)
    build = re.search(r'#(\d+)\b', banner or '')
    return {'banner': banner, 'expected_build': int(build.group(1)) if build else None,
            'uncompressed_bytes': len(raw), 'uncompressed_sha256': sha(raw)}


def rename_noreplace(source, target):
    libc = ctypes.CDLL(None, use_errno=True)
    rename = getattr(libc, 'renameat2', None)
    require(rename is not None, 'atomic no-replace publication requires Linux renameat2')
    rename.argtypes = [ctypes.c_int, ctypes.c_char_p, ctypes.c_int, ctypes.c_char_p, ctypes.c_uint]
    rename.restype = ctypes.c_int
    if rename(-100, os.fsencode(source), -100, os.fsencode(target), 1):
        error = ctypes.get_errno()
        raise OSError(error, os.strerror(error), str(target))


def publish(output, image, manifest):
    metadata = output.with_suffix('.json')
    require(output != metadata, '--output must not have a .json extension')
    require(output.parent.is_dir(), 'output parent directory must already exist')
    require(not os.path.lexists(output) and not os.path.lexists(metadata),
            'refusing to overwrite an existing image or manifest')
    temporaries, published_metadata, committed = [], None, False
    try:
        payloads = [json.dumps(manifest, ensure_ascii=False, indent=2, sort_keys=True).encode() + b'\n', image]
        for target, payload in zip((metadata, output), payloads):
            with tempfile.NamedTemporaryFile(prefix='.' + target.name + '.', dir=target.parent,
                                             delete=False) as stream:
                temporary = Path(stream.name)
                temporaries.append(temporary)
                os.fchmod(stream.fileno(), 0o644)
                stream.write(payload)
                stream.flush()
                os.fsync(stream.fileno())
        published_metadata = stamp(temporaries[0])
        rename_noreplace(temporaries[0], metadata)
        rename_noreplace(temporaries[1], output)
        committed = True
        descriptor = os.open(output.parent, os.O_RDONLY | os.O_DIRECTORY)
        try:
            os.fsync(descriptor)
        finally:
            os.close(descriptor)
    finally:
        for temporary in temporaries:
            temporary.unlink(missing_ok=True)
        if not committed and published_metadata and metadata.exists():
            if stamp(metadata)[:3] == published_metadata[:3]:
                metadata.unlink()
    return metadata


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('base', 'kernel', 'module', 'init', 'output'):
        parser.add_argument('--' + name, required=True, type=Path)
    parser.add_argument('--serial', help='optional device identifier recorded in the manifest only')
    args = parser.parse_args()
    try:
        output = args.output.expanduser().absolute()
        require(not os.path.lexists(output) and not os.path.lexists(output.with_suffix('.json')),
                'refusing to overwrite an existing image or manifest')
        paths = {name: getattr(args, name).expanduser().resolve() for name in ('base', 'kernel', 'module', 'init')}
        snapshots = {name: stamp(path) for name, path in paths.items()}
        inputs = {name: path.read_bytes() for name, path in paths.items()}
        require(all(inputs.values()), 'all inputs must be nonempty')
        header, _old_kernel, compressed = parse_boot(inputs['base'])
        raw = gzip_one(compressed, 'base ramdisk')
        elf64(inputs['module'], 'module', (1,))
        check_loader(inputs['init'])
        info = kernel_info(inputs['kernel'])
        patched, changes = patch_ramdisk(raw, inputs['init'], inputs['module'])
        packed = deterministic_gzip(patched)
        require(len(inputs['kernel']) <= 0xffffffff and len(packed) <= 0xffffffff, 'boot size field overflow')
        new_header = bytearray(header)
        struct.pack_into('<II', new_header, 8, len(inputs['kernel']), len(packed))
        require(new_header[:8] == header[:8] and new_header[16:] == header[16:], 'boot header preservation failed')
        image = bytes(new_header) + inputs['kernel'] + b'\0' * (-len(inputs['kernel']) % PAGE)
        image += packed + b'\0' * (-len(packed) % PAGE)
        parse_boot(image)
        require(gzip_one(packed, 'output ramdisk') == patched, 'gzip round-trip mismatch')
        require(all(stamp(paths[name]) == before for name, before in snapshots.items()), 'inputs changed while packing')
        manifest = {'format': 'venus-sukisu-lkm-boot-v3', 'header_version': 3, 'page_size': PAGE,
                    'header_preserved_except': ['kernel_size', 'ramdisk_size'],
                    'inputs': {name: {'path': str(paths[name]), 'bytes': len(data), 'sha256': sha(data)}
                               for name, data in inputs.items()},
                    'output': {'path': str(output), 'bytes': len(image), 'sha256': sha(image)},
                    'ramdisk': {'before': {'compressed_bytes': len(compressed), 'compressed_sha256': sha(compressed),
                                           'raw_bytes': len(raw), 'raw_sha256': sha(raw)},
                                'after': {'compressed_bytes': len(packed), 'compressed_sha256': sha(packed),
                                          'raw_bytes': len(patched), 'raw_sha256': sha(patched)},
                                'gzip_mtime': 0, **changes},
                    'kernel': info, 'expected_build': info['expected_build'],
                    'device_actions_performed': False}
        if args.serial:
            manifest['serial'] = args.serial
        metadata = publish(output, image, manifest)
        print(json.dumps({'ok': True, 'image': str(output), 'manifest': str(metadata),
                          'sha256': manifest['output']['sha256'], 'expected_build': info['expected_build']},
                         ensure_ascii=False, indent=2))
        return 0
    except (OSError, ValueError, zlib.error, struct.error) as error:
        print(json.dumps({'ok': False, 'error': str(error)}, ensure_ascii=False), file=sys.stderr)
        return 1


if __name__ == '__main__':
    sys.exit(main())
