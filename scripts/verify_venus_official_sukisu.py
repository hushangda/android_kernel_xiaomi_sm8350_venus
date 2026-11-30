#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Statically verify a published SukiSU LKM against a Venus kernel build.

Inputs are read-only; JSON is written to stdout. Exit 0 means the implemented
static gates pass, 1 means a mismatch, and 2 means an input/tool error. A device
boot is still required. The original KO is never rewritten: any vermagic
difference is reported as requiring the official ksuinit retry mechanism.

Compile scripts/verify_venus_sukisu_btf.c against this kernel tree's built
libbpf.a and pass the resulting HOST executable via --btf-check.

Optional ABI profile schema (offsets in BITS, sizes in BYTES):
{
  "format": "venus-sukisu-abi-v1",
  "module_sha256": "optional lowercase SHA-256 tying the profile to a KO",
  "required_runtime_symbols": ["optional_additional_symbol"],
  "structs": {
    "module": {
      "size": 1664,
      "members": {"init": 3008, "exit": {"bit_offset": 12288}}
    }
  }
}
A member specification may additionally contain bitfield_size and size.
Dotted member paths describe embedded records; anonymous records are flattened.
Only explicitly supplied profile constraints are verified. Metadata/provenance
may be added at the top level. Multiple BTF candidates or member paths fail
rather than being silently resolved.

An optional function_entry_kcfi block uses format aarch64-function-entry-kcfi-v1,
architecture AArch64, byte_order little, prefix_offset 4, and a reference
vmlinux SHA-256. Its required_functions object maps imported names to nonzero
32-bit hashes ("0x12345678"). uncovered_reference_functions records reference
functions lacking a provable prefix with reference_status and reason. coverage
records reference_imported_function_count, required_function_count, and
uncovered_function_count. Required entries are hard gates; uncovered entries
are explicitly reported. These are actual function-definition hashes, not
old-style declaration ABS IDs. All existing struct constraints still apply.
"""

import argparse
import bisect
import hashlib
import json
import mmap
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys

DEFAULT_TYPES = (
    "module", "task_struct", "thread_info", "thread_struct", "cred", "file",
    "inode", "path", "dentry", "super_block", "mm_struct", "vm_area_struct",
    "nsproxy", "task_security_struct", "cred_security_struct",
    "file_security_struct", "inode_security_struct",
)
REQUIRED_RUNTIME_SYMBOLS = {
    "static_calls_table": "official LSM hook scans this table via a string lookup",
    "lsm_active_cnt": "official LSM hook obtains the target kernel's active LSM count",
    "kallsyms_lookup_size_offset": "official LSM hook queries the runtime table size instead of a compiled-size fallback",
}
VERSION_NAMES = ("__versions", "__version_ext_crcs", "__version_ext_names")
STRUCT_FORMAT = "venus-sukisu-abi-v1"


def require(condition, message):
    if not condition:
        raise ValueError(message)


def digest(path):
    value = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            value.update(chunk)
    return value.hexdigest()


def stamp(path):
    value = path.stat()
    return (value.st_dev, value.st_ino, value.st_size,
            value.st_mtime_ns, value.st_ctime_ns)


def unique_object(pairs):
    result = {}
    for key, value in pairs:
        require(key not in result, "duplicate JSON key: " + key)
        result[key] = value
    return result


def load_json(text):
    return json.loads(text, object_pairs_hook=unique_object)


def elf_header(data, label, types):
    require(len(data) >= 64 and data[:7] == b"\x7fELF\x02\x01\x01",
            label + ": expected ELF64 little endian")
    header = struct.unpack_from("<HHIQQQIHHHHHH", data, 16)
    require(header[0] in types and header[1] == 183,
            label + ": expected compatible AArch64 ELF type")
    return header


def module_data(data):
    header = elf_header(data, "module", (1,))
    offset, stride, count, strings_index = header[5], header[10], header[11], header[12]
    require(stride == 64 and count > 0 and offset + count * stride <= len(data),
            "module: invalid or extended ELF section table")
    require(strings_index < count, "module: invalid section string table")
    sections = [struct.unpack_from("<IIQQQQIIQQ", data, offset + i * stride)
                for i in range(count)]

    def payload(section):
        require(section[1] != 8, "module: requested payload of NOBITS section")
        start, size = section[4:6]
        require(start + size <= len(data), "module: section extends beyond ELF")
        return data[start:start + size]

    def string(table, index):
        require(index < len(table), "module: invalid ELF string offset")
        end = table.find(b"\0", index)
        require(end >= index, "module: unterminated ELF string")
        return table[index:end].decode("utf-8")

    names = payload(sections[strings_index])
    named = {}
    for index, section in enumerate(sections):
        name = string(names, section[0])
        require(name not in named, "module: duplicate ELF section name " + name)
        named[name] = (index, section)
    require(".symtab" in named and ".modinfo" in named, "module: missing symtab/modinfo")
    symtab_index, symtab = named[".symtab"]
    require(symtab[1] == 2 and symtab[9] == 24 and symtab[5] % 24 == 0,
            "module: invalid symbol table")
    require(symtab[6] < count, "module: invalid symbol string-table index")
    strings, raw_symbols = payload(sections[symtab[6]]), payload(symtab)
    symbols, undefined, absolute_kcfi = [], {}, {}
    for pos in range(0, len(raw_symbols), 24):
        name, info, other, shndx, value, size = struct.unpack_from(
            "<IBBHQQ", raw_symbols, pos)
        name = string(strings, name)
        symbol = {"name": name, "binding": info >> 4, "type": info & 15,
                  "other": other, "shndx": shndx, "value": value, "size": size}
        symbols.append(symbol)
        if shndx == 0 and name:
            undefined.setdefault(name, set()).add(info >> 4)
        if shndx == 0xfff1 and name.startswith("__kcfi_typeid_"):
            absolute_kcfi.setdefault(name, set()).add(value)
    modinfo = {}
    for item in payload(named[".modinfo"][1]).split(b"\0"):
        if b"=" in item:
            key, value = item.decode("utf-8").split("=", 1)
            modinfo.setdefault(key, []).append(value)

    versions = {name: payload(named[name][1]) for name in VERSION_NAMES if name in named}
    instances = [symbol for symbol in symbols
                 if symbol["name"] == "__this_module" and symbol["shndx"] != 0]
    this_module = {"symbols": instances, "relocations": []}
    if len(instances) == 1:
        entry = instances[0]
        require(entry["shndx"] < count, "__this_module: invalid section index")
        section = sections[entry["shndx"]]
        this_module["section_size"] = section[5]
        this_module["section_name"] = string(names, section[0])
        for reloc in sections:
            if reloc[1] != 4 or reloc[7] != entry["shndx"]:
                continue
            require(reloc[6] == symtab_index and reloc[9] == 24 and reloc[5] % 24 == 0,
                    "__this_module: unsupported relocation table")
            raw = payload(reloc)
            for pos in range(0, len(raw), 24):
                where, info, addend = struct.unpack_from("<QQq", raw, pos)
                require(info >> 32 < len(symbols), "__this_module: invalid relocation symbol")
                this_module["relocations"].append({
                    "offset": where, "symbol": symbols[info >> 32]["name"],
                    "type": info & 0xffffffff, "addend": addend,
                })
    return {
        "undefined": undefined, "modinfo": modinfo, "versions": versions,
        "sections": {name: section[5] for name, (_index, section) in named.items()},
        "this_module": this_module, "kcfi": absolute_kcfi,
    }


def loader_name(name):
    # Exact official ksuinit rule: '$' has precedence over '.llvm.'.
    pos = name.find("$")
    if pos < 0:
        pos = name.find(".llvm.")
    return name if pos < 0 else name[:pos]


def config_values(text):
    result = {}
    for line in text.splitlines():
        if line.startswith("CONFIG_") and "=" in line:
            key, value = line.split("=", 1)
            result[key] = value
        elif line.startswith("# CONFIG_") and line.endswith(" is not set"):
            result[line[2:-11]] = "n"
    return result


def version_tables(tables):
    result = {"sections": {name: len(value) for name, value in tables.items()},
              "valid": True, "errors": [], "entries": {}, "source": None}
    extended = "__version_ext_crcs" in tables
    if extended != ("__version_ext_names" in tables):
        result["errors"].append("extended CRC and name sections must occur together")
    basic = tables.get("__versions", b"")
    if len(basic) % 64:
        result["errors"].append("__versions size is not a multiple of 64")
    basic_entries = {}
    for pos in range(0, len(basic) - len(basic) % 64, 64):
        name = basic[pos + 8:pos + 64]
        if b"\0" not in name:
            result["errors"].append("unterminated basic symbol-version name")
            continue
        key = name.split(b"\0", 1)[0].decode("utf-8")
        if not key or key in basic_entries:
            result["errors"].append("empty or duplicate basic version name: " + key)
            continue
        basic_entries[key] = struct.unpack_from("<Q", basic, pos)[0] & 0xffffffff
    if extended and "__version_ext_names" in tables:
        crcs, names = tables["__version_ext_crcs"], tables["__version_ext_names"]
        if len(crcs) % 4:
            result["errors"].append("extended CRC size is not a multiple of 4")
        entries, position = {}, 0
        for pos in range(0, len(crcs) - len(crcs) % 4, 4):
            end = names.find(b"\0", position)
            if end < 0:
                result["errors"].append("more extended CRCs than terminated names")
                break
            key = names[position:end].decode("utf-8")
            position = end + 1
            if not key or key in entries:
                result["errors"].append("empty or duplicate extended version name: " + key)
                continue
            entries[key] = struct.unpack_from("<I", crcs, pos)[0]
        if any(names[position:]):
            result["errors"].append("unexpected nonzero unused extended names")
        if not crcs and names not in (b"", b"\0"):
            result["errors"].append("unsupported empty-CRC extended-name encoding")
        result.update({"entries": entries, "source": "extended",
                       "empty_crc_single_nul_name": not crcs and names == b"\0"})
    elif "__versions" in tables:
        result.update({"entries": basic_entries, "source": "basic"})
    result["valid"] = not result["errors"]
    return result


def expected_vermagic(config, release, randstruct_seed=None):
    result = release + " "
    if config.get("CONFIG_SMP") == "y":
        result += "SMP "
    if config.get("CONFIG_PREEMPT_RT") == "y":
        result += "preempt_rt "
    elif config.get("CONFIG_PREEMPT_BUILD") == "y":
        result += "preempt "
    for key, word in (("CONFIG_MODULE_UNLOAD", "mod_unload "),
                      ("CONFIG_MODVERSIONS", "modversions ")):
        if config.get(key) == "y":
            result += word
    result += "aarch64"
    if randstruct_seed is not None:
        result += "RANDSTRUCT_" + randstruct_seed
    return result


def validate_function_entry_kcfi(spec):
    """Validate definition-prefix constraints, never declaration ABS type IDs."""
    require(isinstance(spec, dict)
            and spec.get("format") == "aarch64-function-entry-kcfi-v1",
            "ABI profile: unsupported function-entry KCFI format")
    require(spec.get("architecture") == "AArch64"
            and spec.get("byte_order") == "little"
            and spec.get("prefix_offset") == 4,
            "ABI profile: unsupported KCFI architecture or prefix layout")
    reference = spec.get("reference_vmlinux_sha256")
    require(isinstance(reference, str) and re.fullmatch(r"[0-9a-f]{64}", reference),
            "ABI profile: KCFI reference_vmlinux_sha256 must be a lowercase SHA-256")
    required = spec.get("required_functions")
    uncovered = spec.get("uncovered_reference_functions")
    require(isinstance(required, dict) and bool(required),
            "ABI profile: KCFI required_functions must be a nonempty object")
    require(isinstance(uncovered, dict),
            "ABI profile: KCFI uncovered_reference_functions must be an object")
    require(not (required.keys() & uncovered.keys()),
            "ABI profile: required and uncovered KCFI functions overlap")
    names = [*required, *uncovered]
    require(all(isinstance(name, str)
                and re.fullmatch(r"[A-Za-z_][A-Za-z_0-9.$]*", name)
                for name in names),
            "ABI profile: invalid KCFI function name")
    require(len({loader_name(name) for name in names}) == len(names),
            "ABI profile: KCFI names collide after official loader normalization")
    for name, value in required.items():
        require(isinstance(value, str)
                and re.fullmatch(r"0x[0-9a-f]{8}", value)
                and int(value, 16) != 0,
                "ABI profile: invalid nonzero 32-bit KCFI hash for " + name)
    for name, detail in uncovered.items():
        require(isinstance(detail, dict)
                and isinstance(detail.get("reference_status"), str)
                and detail["reference_status"] not in ("", "verified_kcfi_prefix")
                and isinstance(detail.get("reason"), str) and detail["reason"],
                "ABI profile: missing explanation for uncovered KCFI function " + name)
    counts = spec.get("coverage")
    expected = {
        "reference_imported_function_count": len(names),
        "required_function_count": len(required),
        "uncovered_function_count": len(uncovered),
    }
    require(isinstance(counts, dict)
            and all(type(counts.get(key)) is int and counts[key] == value
                    for key, value in expected.items()),
            "ABI profile: inconsistent KCFI coverage counts")
    return spec


def read_function_entry_kcfi(vmlinux, names):
    """Read only proven ARM64 $d(entry-4)/$x(entry) definition prefixes.

    An arbitrary preceding instruction, SHN_ABS declaration ID, or normalized
    symbol with multiple addresses is never accepted as an entry hash.
    """
    wanted = {loader_name(name) for name in names}
    with Path(vmlinux).open("rb") as stream, mmap.mmap(
            stream.fileno(), 0, access=mmap.ACCESS_READ) as data:
        header = elf_header(data, "KCFI vmlinux", (2, 3))
        start, stride, count, string_index = header[5], header[10], header[11], header[12]
        require(stride == 64 and count > 0 and start + count * stride <= len(data),
                "KCFI vmlinux: invalid or extended section table")
        require(string_index < count, "KCFI vmlinux: invalid section-name table")
        sections = [struct.unpack_from("<IIQQQQIIQQ", data, start + i * stride)
                    for i in range(count)]

        def payload(section):
            require(section[1] != 8 and section[4] + section[5] <= len(data),
                    "KCFI vmlinux: unreadable section payload")
            return data[section[4]:section[4] + section[5]]

        def string(table, offset):
            require(offset < len(table), "KCFI vmlinux: invalid string offset")
            end = table.find(b"\0", offset)
            require(end >= offset, "KCFI vmlinux: unterminated ELF string")
            return table[offset:end].decode("utf-8")

        section_strings = payload(sections[string_index])
        section_names = [string(section_strings, section[0]) for section in sections]
        symtabs = [section for section in sections if section[1] == 2]
        require(len(symtabs) == 1, "KCFI vmlinux: require one unambiguous symbol table")
        symtab = symtabs[0]
        require(symtab[9] == 24 and symtab[5] % 24 == 0 and symtab[6] < count,
                "KCFI vmlinux: invalid symbol table")
        require(symtab[4] + symtab[5] <= len(data),
                "KCFI vmlinux: symbol table extends beyond ELF")
        symbol_strings = payload(sections[symtab[6]])
        functions, mapping_values = {}, {}
        for pos in range(symtab[4], symtab[4] + symtab[5], 24):
            name, info, _other, shndx, value, size = struct.unpack_from("<IBBHQQ", data, pos)
            name = string(symbol_strings, name)
            if not (0 < shndx < count):
                continue
            if re.fullmatch(r"\$[dx](?:[.$].*)?", name):
                mapping_values.setdefault(shndx, {}).setdefault(value, set()).add(name[1])
            key = loader_name(name)
            if (info & 15) == 2 and key in wanted:
                functions.setdefault(key, []).append({
                    "symbol": name, "section_index": shndx, "address": value, "size": size,
                })
        mapping_addresses = {index: sorted(values)
                             for index, values in mapping_values.items()}

        def mapping_at(index, address):
            addresses = mapping_addresses.get(index, ())
            pos = bisect.bisect_right(addresses, address) - 1
            if pos < 0:
                return None
            base = addresses[pos]
            kinds = mapping_values[index][base]
            kind = next(iter(kinds)) if len(kinds) == 1 else "ambiguous:" + ",".join(sorted(kinds))
            return {"address": hex(base), "kind": kind}

        results = {}
        for name in names:
            symbols = functions.get(loader_name(name), [])
            locations = {(item["section_index"], item["address"]) for item in symbols}
            result = {"symbol": name, "normalized_name": loader_name(name)}
            results[name] = result
            if not locations:
                result["status"] = "not_a_defined_function"
                continue
            if len(locations) != 1:
                result.update(status="ambiguous_function_name", definitions=[
                    {"symbol": item["symbol"], "section": section_names[item["section_index"]],
                     "address": hex(item["address"]), "size": item["size"]}
                    for item in symbols])
                continue
            index, address = next(iter(locations))
            section = sections[index]
            offset = address - section[3]
            result.update(section=section_names[index], address=hex(address),
                          definition_symbols=sorted({item["symbol"] for item in symbols}),
                          sizes=sorted({item["size"] for item in symbols}))
            if (not address or address % 4 or not section[2] & 4 or section[1] == 8
                    or offset < 4 or offset >= section[5]
                    or any(offset + item["size"] > section[5] for item in symbols)
                    or section[4] + section[5] > len(data)):
                result["status"] = "no_readable_executable_prefix"
                continue
            before = mapping_at(index, address - 4)
            at = mapping_at(index, address)
            value = struct.unpack_from("<I", data, section[4] + offset - 4)[0]
            result.update(prefix_mapping=before, entry_mapping=at,
                          raw_prefix_u32=f"0x{value:08x}")
            if before != {"address": hex(address - 4), "kind": "d"} or at != {
                    "address": hex(address), "kind": "x"}:
                result["status"] = "unproven_kcfi_prefix"
            elif not value:
                result["status"] = "zero_prefix_not_accepted"
            else:
                result.update(status="verified_kcfi_prefix", hash=f"0x{value:08x}")
        return results


def compare_function_entry_kcfi(vmlinux, spec, module_imports, resolved_symbols=None):
    """Enforce reference definition hashes for every required imported function."""
    validate_function_entry_kcfi(spec)
    required = spec["required_functions"]
    uncovered = spec["uncovered_reference_functions"]
    imports = set(module_imports)
    entries = read_function_entry_kcfi(vmlinux, [*required, *uncovered])
    unknown = sorted((required.keys() | uncovered.keys()) - imports)
    comparisons, mismatches = {}, {}
    for name, expected in required.items():
        actual = entries[name]
        errors = []
        if name not in imports:
            errors.append("profile function is not an undefined symbol in this module")
        if actual.get("status") != "verified_kcfi_prefix":
            errors.append("target has no unique, proven nonzero KCFI definition prefix")
        elif actual["hash"] != expected:
            errors.append("actual definition-prefix hash differs from reference")
        if resolved_symbols is not None:
            addresses = set(resolved_symbols.get(loader_name(name), ()))
            address = int(actual["address"], 16) if "address" in actual else None
            if not address or addresses != {address}:
                errors.append("ELF function entry is not the unique nonzero loader resolution")
        item = {"ok": not errors, "expected_hash": expected,
                "actual": actual, "errors": errors}
        comparisons[name] = item
        if errors:
            mismatches[name] = item
    return {
        "provided": True, "ok": not mismatches and not unknown,
        "reference_vmlinux_sha256": spec["reference_vmlinux_sha256"],
        "required_count": len(required), "matched_count": len(required) - len(mismatches),
        "mismatch_count": len(mismatches), "mismatches": mismatches,
        "comparisons": comparisons, "profile_names_not_imported_by_module": unknown,
        "uncovered_reference_count": len(uncovered),
        "uncovered_reference_functions": {
            name: {**detail, "candidate_observation": entries[name], "enforced": False}
            for name, detail in uncovered.items()
        },
        "other_module_imports_without_function_entry_constraints":
            sorted(imports - required.keys() - uncovered.keys()),
        "scope": (
            "Required imported functions must match reference-proven definition prefixes. "
            "The explicitly uncovered reference functions, other imports, and unenumerated "
            "dynamic call targets are not certified. ABS declaration IDs are not definition hashes."
        ),
    }


def inspect_arm64_current_registers(path, names):
    """Inspect actual executable MRS/MSR instructions, not source declarations."""
    wanted = {loader_name(name) for name in names}
    with Path(path).open("rb") as stream, mmap.mmap(
            stream.fileno(), 0, access=mmap.ACCESS_READ) as data:
        header = elf_header(data, "ARM64 current ABI", (1, 2, 3))
        start, stride, count = header[5], header[10], header[11]
        require(stride == 64 and count > 0 and start + count * stride <= len(data),
                "ARM64 current ABI: invalid section table")
        sections = [struct.unpack_from("<IIQQQQIIQQ", data, start + i * stride)
                    for i in range(count)]
        tables = [section for section in sections if section[1] == 2]
        require(len(tables) == 1, "ARM64 current ABI: ambiguous symbol table")
        table = tables[0]
        require(table[9] == 24 and table[5] % 24 == 0 and table[6] < count
                and table[4] + table[5] <= len(data),
                "ARM64 current ABI: invalid symbol table")
        strings = sections[table[6]]
        require(strings[1] == 3 and strings[4] + strings[5] <= len(data),
                "ARM64 current ABI: invalid symbol strings")
        names_data = data[strings[4]:strings[4] + strings[5]]
        definitions, mappings = {}, {}
        for pos in range(table[4], table[4] + table[5], 24):
            off, info, _other, section, value, size = struct.unpack_from("<IBBHQQ", data, pos)
            require(off < len(names_data), "ARM64 current ABI: invalid name offset")
            end = names_data.find(b"\0", off)
            require(end >= off, "ARM64 current ABI: unterminated symbol")
            name = names_data[off:end].decode("utf-8")
            if not 0 < section < count:
                continue
            if re.fullmatch(r"\$[dx](?:[.$].*)?", name):
                mappings.setdefault(section, {}).setdefault(value, set()).add(name[1])
            if (info & 15) == 2 and loader_name(name) in wanted:
                definitions.setdefault(loader_name(name), set()).add((section, value, size))
        opcodes = {0xd5384100: ("mrs", "SP_EL0"),
                   0xd53bd060: ("mrs", "TPIDRRO_EL0"),
                   0xd5184100: ("msr", "SP_EL0"),
                   0xd51bd060: ("msr", "TPIDRRO_EL0")}
        results = {}
        for name in names:
            found = definitions.get(loader_name(name), set())
            result = {"symbol": name, "ok": False}
            results[name] = result
            if len(found) != 1:
                result["error"] = "missing or ambiguous function definition"
                continue
            index, address, size = next(iter(found))
            section = sections[index]
            relative = address - section[3]
            if (not size or size % 4 or address % 4 or not section[2] & 4
                    or section[1] == 8 or relative < 0 or relative + size > section[5]
                    or section[4] + section[5] > len(data)):
                result["error"] = "invalid executable function range"
                continue
            body = data[section[4] + relative:section[4] + relative + size]
            mapping = mappings.get(index, {})
            positions = sorted(mapping)
            operations, invalid_mappings = [], []
            for offset in range(0, len(body), 4):
                pc = address + offset
                mp = bisect.bisect_right(positions, pc) - 1
                if mp < 0 or mapping[positions[mp]] != {"x"}:
                    invalid_mappings.append(hex(pc))
                    continue
                opcode = struct.unpack_from("<I", body, offset)[0]
                kind = opcodes.get(opcode & 0xffffffe0)
                if kind:
                    operations.append({"address": hex(pc), "offset": offset,
                                       "instruction": kind[0], "system_register": kind[1],
                                       "operand_register": opcode & 31,
                                       "encoding": f"0x{opcode:08x}"})
            result.update(ok=not invalid_mappings, address=hex(address), size=size,
                          body_sha256=hashlib.sha256(body).hexdigest(),
                          operations=operations, invalid_instruction_mappings=invalid_mappings)
        return results


def compare_arm64_current_abi(vmlinux, module, spec):
    require(isinstance(spec, dict) and spec.get("format") == "arm64-current-sp-el0-v1"
            and spec.get("register") == "SP_EL0",
            "ABI profile: unsupported ARM64 current register contract")
    kernel = inspect_arm64_current_registers(vmlinux, ["__arm64_sys_getpid", "cpu_switch_to"])
    module_entries = inspect_arm64_current_registers(module, ["init_module"])
    failures = []
    for label, entry, instruction, operand in (
            ("kernel current reader", kernel["__arm64_sys_getpid"], "mrs", None),
            ("kernel task switch", kernel["cpu_switch_to"], "msr", 1),
            ("official module initializer", module_entries["init_module"], "mrs", None)):
        operations = entry.get("operations", [])
        matches = [op for op in operations if op["instruction"] == instruction
                   and op["system_register"] == "SP_EL0"
                   and (operand is None or op["operand_register"] == operand)]
        if not entry["ok"] or not matches:
            failures.append(label + " lacks a proven executable SP_EL0 operation")
        if any(op["system_register"] == "TPIDRRO_EL0" for op in operations):
            failures.append(label + " uses incompatible TPIDRRO_EL0 current convention")
    return {"provided": True, "ok": not failures, "register": "SP_EL0",
            "kernel": kernel, "module": module_entries, "errors": failures,
            "scope": "Actual instructions in the kernel current/pid reader, task switch, and "
                     "official module initializer. Exception entry, TLS and overflow handling "
                     "also require the coordinated source change and device boot validation."}


def validate_profile(profile):
    require(isinstance(profile, dict) and profile.get("format") == STRUCT_FORMAT,
            "ABI profile: unsupported format")
    runtime_symbols = profile.get("required_runtime_symbols", [])
    require(isinstance(runtime_symbols, list)
            and all(isinstance(name, str)
                    and re.fullmatch(r"[A-Za-z0-9_.$]+", name) is not None
                    for name in runtime_symbols),
            "ABI profile: required_runtime_symbols must be a list of nonempty symbol names")
    if "function_entry_kcfi" in profile:
        validate_function_entry_kcfi(profile["function_entry_kcfi"])
        require(isinstance(profile.get("module_sha256"), str)
                and re.fullmatch(r"[0-9a-f]{64}", profile["module_sha256"]),
                "ABI profile: function-entry KCFI constraints must be bound to module_sha256")
    entries = profile.get("structs")
    require(isinstance(entries, dict) and bool(entries), "ABI profile: structs must be a nonempty object")
    for name, entry in entries.items():
        require(re.fullmatch(r"[A-Za-z_][A-Za-z_0-9]*", name) is not None,
                "ABI profile: invalid type name " + name)
        require(isinstance(entry, dict) and bool(entry), "ABI profile: invalid type specification")
        require(set(entry) <= {"size", "kind", "members"},
                "ABI profile: unknown fields for " + name)
        if "size" in entry:
            require(type(entry["size"]) is int and entry["size"] >= 0,
                    "ABI profile: invalid size for " + name)
        if "kind" in entry:
            require(entry["kind"] in ("struct", "union"), "ABI profile: invalid kind")
        members = entry.get("members", {})
        require(isinstance(members, dict), "ABI profile: members must be an object")
        require("size" in entry or members, "ABI profile: no constraints for " + name)
        for path, value in members.items():
            require(isinstance(path, str) and path, "ABI profile: empty member path")
            if type(value) is int:
                require(value >= 0, "ABI profile: negative member bit offset")
                continue
            require(isinstance(value, dict) and "bit_offset" in value
                    and set(value) <= {"bit_offset", "bitfield_size", "size"},
                    "ABI profile: invalid member constraint for " + name + "." + path)
            require(all(type(item) is int and item >= 0 for item in value.values()),
                    "ABI profile: member sizes/offsets must be nonnegative integers")
    return entries


def inspect_runtime_symbols(defined, profile_symbols):
    """Include lookups made by name strings, which need not appear as ELF U."""
    requested = list(dict.fromkeys((*REQUIRED_RUNTIME_SYMBOLS, *profile_symbols)))
    resolutions, missing, zero, ambiguous = {}, [], [], {}
    for requested_name in requested:
        name = loader_name(requested_name)
        addresses = sorted(defined.get(name, ()))
        ok = len(addresses) == 1 and addresses[0] != 0
        reasons = []
        if requested_name in REQUIRED_RUNTIME_SYMBOLS:
            reasons.append(REQUIRED_RUNTIME_SYMBOLS[requested_name])
        if requested_name in profile_symbols:
            reasons.append("required by ABI profile.required_runtime_symbols")
        resolutions[requested_name] = {
            "ok": ok, "normalized_name": name,
            "addresses": [hex(value) for value in addresses], "reasons": reasons,
        }
        if not addresses:
            missing.append(requested_name)
        if 0 in addresses:
            zero.append(requested_name)
        if len(addresses) > 1:
            ambiguous[requested_name] = [hex(value) for value in addresses]
    return {
        "ok": all(value["ok"] for value in resolutions.values()),
        "mandatory": list(REQUIRED_RUNTIME_SYMBOLS),
        "profile_requested": list(profile_symbols), "required": requested,
        "resolutions": resolutions, "missing": missing,
        "zero_address": zero, "ambiguous": ambiguous,
    }


def unique_candidate(view, name):
    candidates = view.get("structs", {}).get(name, {}).get("candidates", [])
    if len(candidates) != 1 or candidates[0].get("truncated"):
        return None
    return candidates[0]


def member_candidates(candidate, name):
    return [item for item in candidate.get("members", []) if item.get("path") == name]


def compare_profile(view, entries):
    mismatches = []
    member_count = 0
    for name, wanted in entries.items():
        candidate = unique_candidate(view, name)
        if candidate is None:
            mismatches.append({"type": name, "error": "missing, ambiguous, or truncated BTF type"})
            continue
        for field in ("size", "kind"):
            if field in wanted and candidate.get(field) != wanted[field]:
                mismatches.append({"type": name, "field": field,
                                   "expected": wanted[field], "actual": candidate.get(field)})
        for path, value in wanted.get("members", {}).items():
            member_count += 1
            expected = {"bit_offset": value} if type(value) is int else value
            found = member_candidates(candidate, path)
            if len(found) != 1:
                mismatches.append({"type": name, "member": path,
                                   "error": "missing or ambiguous member", "candidates": found})
                continue
            for field, target in expected.items():
                if found[0].get(field) != target:
                    mismatches.append({"type": name, "member": path, "field": field,
                                       "expected": target, "actual": found[0].get(field)})
    return {"checked_types": len(entries), "checked_members": member_count,
            "mismatches": mismatches}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--module", required=True, type=Path)
    parser.add_argument("--expected-sha256", required=True)
    parser.add_argument("--btf-check", required=True, type=Path)
    parser.add_argument("--abi-profile", type=Path)
    args = parser.parse_args(argv)
    report = {
        "format": "venus-official-sukisu-static-v1", "ok": False,
        "checks": {}, "errors": [], "sha256": {}, "device_actions_performed": False,
        "inputs_modified": False,
        "limits": [
            "Static verification is not proof of a successful or stable device boot.",
            "nm plus CONFIG_KALLSYMS_ALL models resolver names; runtime kallsyms must still be checked.",
            "Split-BTF relocation does not prove all compiled field offsets or function calling conventions.",
            "Only explicitly supplied ABI profile constraints are enforced beyond struct module.",
            "Common ABS declaration IDs are compared only with ABS declarations; required profile function entries independently enforce reference-proven KCFI prefixes. Other imports/dynamic targets remain unverified.",
            "A vermagic difference is handled only by the official ksuinit normal retry, never by this tool.",
        ],
    }
    snapshots, exit_code = {}, 2

    def track(path):
        path = path.expanduser().resolve(strict=True)
        require(path.is_file(), "required regular file missing: " + str(path))
        snapshots[path] = stamp(path)
        return path

    def check(name, condition, **detail):
        report["checks"][name] = {"ok": bool(condition), **detail}

    try:
        require(re.fullmatch(r"[0-9A-Fa-f]{64}", args.expected_sha256) is not None,
                "--expected-sha256 must be 64 hexadecimal digits")
        out = args.out.expanduser().resolve(strict=True)
        module = track(args.module)
        helper = track(args.btf_check)
        require(os.access(helper, os.X_OK), "--btf-check must be an executable HOST binary")
        config_path = track(out / ".config")
        vmlinux = track(out / "vmlinux")
        autoconf = track(out / "include/generated/autoconf.h")
        uts = track(out / "include/generated/utsrelease.h")
        builtin = track(out / "modules.builtin")
        symvers = track(out / "Module.symvers")
        report.update({"out": str(out), "module": str(module), "btf_check": str(helper)})
        report["sha256"]["module"] = digest(module)
        check("published_module_sha256",
              report["sha256"]["module"] == args.expected_sha256.lower(),
              expected=args.expected_sha256.lower(), actual=report["sha256"]["module"])

        config = config_values(config_path.read_text())
        expected = {"CONFIG_MODULES": "y", "CONFIG_KPROBES": "y",
                    "CONFIG_KALLSYMS": "y", "CONFIG_KALLSYMS_ALL": "y",
                    "CONFIG_DEBUG_INFO_BTF": "y", "CONFIG_DEBUG_INFO_BTF_MODULES": "y",
                    "CONFIG_CFI": "y", "CONFIG_CFI_ICALL_NORMALIZE_INTEGERS": "y",
                    "CONFIG_SHADOW_CALL_STACK": "y", "CONFIG_CFI_PERMISSIVE": "n",
                    "CONFIG_CC_HAVE_STACKPROTECTOR_SYSREG": "y",
                    "CONFIG_STACKPROTECTOR_PER_TASK": "y",
                    "CONFIG_MODULE_ALLOW_BTF_MISMATCH": "n"}
        actual = {key: config.get(key, "n") for key in expected}
        check("required_config", actual == expected, expected=expected, actual=actual)
        check("ksu_not_builtin_config", config.get("CONFIG_KSU", "n") in ("n", "m"),
              CONFIG_KSU=config.get("CONFIG_KSU", "n"))
        defines = dict(re.findall(r"^#define\s+(CONFIG_\w+)\s+(\S+)",
                                  autoconf.read_text(), re.M))
        synced = all((defines.get(key) == "1") == (value == "y")
                     for key, value in expected.items())
        synced &= "CONFIG_KSU" not in defines
        synced &= (defines.get("CONFIG_KSU_MODULE") == "1") == (config.get("CONFIG_KSU") == "m")
        for key in ("CONFIG_MODVERSIONS", "CONFIG_MODULE_UNLOAD", "CONFIG_CFI_CLANG",
                    "CONFIG_MODULE_SIG_FORCE"):
            synced &= (defines.get(key) == "1") == (config.get(key) == "y")
        check("generated_config_matches", synced)
        report["config"] = {key: config.get(key, "n") for key in (
            *expected, "CONFIG_KSU", "CONFIG_MODVERSIONS", "CONFIG_MODULE_UNLOAD",
            "CONFIG_CFI_CLANG", "CONFIG_CFI_PERMISSIVE", "CONFIG_MODULE_SIG_FORCE",
            "CONFIG_PREEMPT_BUILD", "CONFIG_PREEMPT_RT", "CONFIG_SMP",
        )}
        # Presence of an appended signature does not establish trust in the
        # target kernel keyring; this tool cannot certify enforced signatures.
        check("signature_enforcement_not_unverified",
              config.get("CONFIG_MODULE_SIG_FORCE") != "y",
              CONFIG_MODULE_SIG_FORCE=config.get("CONFIG_MODULE_SIG_FORCE", "n"))

        metadata = module_data(module.read_bytes())
        with vmlinux.open("rb") as stream:
            elf_header(stream.read(64), "vmlinux", (2, 3))
        check("aarch64_elf", True)
        check("module_name", metadata["modinfo"].get("name") == ["kernelsu"],
              actual=metadata["modinfo"].get("name"))
        tables = version_tables(metadata["versions"])
        report["symbol_versions"] = tables
        check("symbol_version_sections", tables["valid"], errors=tables["errors"],
              sections=tables["sections"])
        check("version_table_presence",
              config.get("CONFIG_MODVERSIONS") != "y" or tables["source"] is not None,
              CONFIG_MODVERSIONS=config.get("CONFIG_MODVERSIONS", "n"),
              version_source=tables["source"])
        release_match = re.search(r'^#define\s+UTS_RELEASE\s+"([^"]+)"', uts.read_text(), re.M)
        require(release_match is not None, "cannot parse UTS_RELEASE")
        seed = None
        if any(config.get(key) == "y" for key in (
                "CONFIG_RANDSTRUCT_FULL", "CONFIG_RANDSTRUCT_PERFORMANCE")):
            seed_file = track(out / "include/generated/randstruct_hash.h")
            match = re.search(r'#define\s+RANDSTRUCT_HASHED_SEED\s+"([^"]+)"', seed_file.read_text())
            require(match is not None, "cannot parse RANDSTRUCT_HASHED_SEED")
            seed = match.group(1)
        target_magic = expected_vermagic(config, release_match.group(1), seed)
        actual_magic = metadata["modinfo"].get("vermagic", [])
        check("unambiguous_vermagic", len(actual_magic) == 1 and bool(actual_magic[0]),
              actual=actual_magic)
        report["vermagic"] = {
            "module": actual_magic, "target": target_magic,
            "equal": actual_magic == [target_magic],
            "official_loader_retry_required": actual_magic != [target_magic],
            "module_modified": False,
        }
        builtin_hits = [line for line in builtin.read_text().splitlines()
                        if re.search(r"(^|/)kernelsu(?:/|\.ko$)", line, re.I)]
        check("modules_builtin", not builtin_hits, matches=builtin_hits)

        nm = shutil.which("llvm-nm") or shutil.which("nm")
        require(nm is not None, "llvm-nm or nm is required in PATH")
        result = subprocess.run(
            [nm, "-P", "-n", "--defined-only", str(vmlinux)], text=True,
            capture_output=True, timeout=120, env={**os.environ, "LC_ALL": "C"})
        require(result.returncode == 0, "nm failed: " + result.stderr.strip())
        defined, builtins, kernel_kcfi = {}, [], {}
        for line in result.stdout.splitlines():
            fields = line.split()
            if len(fields) < 3 or len(fields[1]) != 1:
                continue
            name, kind, value = fields[:3]
            if kind in ("U", "N", "n", "?"):
                continue
            try:
                address = int(value, 16)
            except ValueError:
                continue
            key = loader_name(name)
            if key:
                defined.setdefault(key, set()).add(address)
            if key.startswith(("ksu_", "kernelsu_")):
                builtins.append(name)
            if name.startswith("__kcfi_typeid_") and kind in ("a", "A"):
                kernel_kcfi.setdefault(name, set()).add(address)
        check("no_builtin_ksu_symbols", not builtins, matches=sorted(set(builtins)))
        undefined = metadata["undefined"]
        missing = sorted(name for name in undefined
                         if not defined.get(name) or defined[name] == {0})
        ambiguous = {name: [hex(value) for value in sorted(defined[name])]
                     for name in sorted(undefined) if len(defined.get(name, ())) > 1}
        exported, export_crc = set(), {}
        for line in symvers.read_text().splitlines():
            fields = line.split()
            if len(fields) >= 3 and fields[2] == "vmlinux":
                exported.add(fields[1])
                export_crc[fields[1]] = int(fields[0], 16)
        report["symbols"] = {
            "undefined_total": len(undefined), "missing": missing, "ambiguous": ambiguous,
            "exported_count": len(undefined.keys() & exported),
            "unexported": sorted(undefined.keys() - exported),
            "weak_undefined": sorted(name for name, bindings in undefined.items() if 2 in bindings),
            "resolutions": {name: [hex(value) for value in sorted(defined.get(name, ()))]
                            for name in sorted(undefined)},
        }
        check("all_dependencies_resolve_unambiguously",
              bool(undefined) and not missing and not ambiguous,
              undefined_total=len(undefined), missing=missing, ambiguous=ambiguous)
        crc_mismatches = {
            name: {"module": hex(value), "target": hex(export_crc[name])}
            for name, value in tables["entries"].items()
            if name in export_crc and value != export_crc[name]
        } if config.get("CONFIG_MODVERSIONS") == "y" else {}
        check("available_symbol_crcs_match", not crc_mismatches,
              mismatches=crc_mismatches,
              compared_count=len(tables["entries"].keys() & export_crc.keys())
              if config.get("CONFIG_MODVERSIONS") == "y" else 0)
        common = metadata["kcfi"].keys() & kernel_kcfi.keys()
        comparisons = {
            name: {"module": [hex(value) for value in sorted(metadata["kcfi"][name])],
                   "target": [hex(value) for value in sorted(kernel_kcfi[name])],
                   "equal": len(metadata["kcfi"][name]) == len(kernel_kcfi[name]) == 1
                            and metadata["kcfi"][name] == kernel_kcfi[name]}
            for name in sorted(common)
        }
        report["kcfi"] = {
            "module_absolute_typeids": len(metadata["kcfi"]),
            "target_absolute_typeids": len(kernel_kcfi),
            "common_typeids": len(common), "comparisons": comparisons,
            "coverage": "common ABS declarations only; actual function-entry constraints are checked independently",
        }
        check("common_exposed_kcfi_typeids_match",
              all(value["equal"] for value in comparisons.values()),
              compared_count=len(common),
              mismatches=[name for name, value in comparisons.items() if not value["equal"]])

        profile, profile_entries = None, {}
        if args.abi_profile:
            profile_path = track(args.abi_profile)
            profile = load_json(profile_path.read_text())
            profile_entries = validate_profile(profile)
            report["abi_profile"] = {"path": str(profile_path), "sha256": digest(profile_path),
                                     "provided": True}
            if "module_sha256" in profile:
                check("abi_profile_matches_module",
                      profile["module_sha256"] == report["sha256"]["module"],
                      expected=profile["module_sha256"], actual=report["sha256"]["module"])
        else:
            report["abi_profile"] = {"provided": False,
                                     "coverage": "struct module structural checks only"}
        if profile is not None and "arm64_current_abi" in profile:
            current_abi = compare_arm64_current_abi(vmlinux, module, profile["arm64_current_abi"])
            report["arm64_current_abi"] = current_abi
            check("arm64_current_register_contract", current_abi["ok"],
                  errors=current_abi["errors"], register=current_abi["register"])
        else:
            report["arm64_current_abi"] = {"provided": False}
        if profile is not None and "function_entry_kcfi" in profile:
            entry_check = compare_function_entry_kcfi(
                vmlinux, profile["function_entry_kcfi"], undefined, defined)
            report["kcfi"]["function_entries"] = entry_check
            check("required_function_entry_kcfi", entry_check["ok"],
                  required_count=entry_check["required_count"],
                  matched_count=entry_check["matched_count"],
                  mismatch_count=entry_check["mismatch_count"],
                  mismatches=entry_check["mismatches"],
                  profile_names_not_imported_by_module=entry_check["profile_names_not_imported_by_module"],
                  uncovered_reference_count=entry_check["uncovered_reference_count"])
        else:
            report["kcfi"]["function_entries"] = {
                "provided": False, "coverage": "No actual function-entry constraints supplied",
            }
        runtime = inspect_runtime_symbols(
            defined, profile.get("required_runtime_symbols", []) if profile else [])
        report["runtime_symbols"] = runtime
        check("required_runtime_symbols", runtime["ok"],
              reason="String-based official LSM lookups are not fully represented by ELF undefined symbols; require unique nonzero target addresses.",
              required=runtime["required"], resolutions=runtime["resolutions"],
              missing=runtime["missing"], zero_address=runtime["zero_address"],
              ambiguous=runtime["ambiguous"])
        types = list(dict.fromkeys((*DEFAULT_TYPES, *profile_entries)))
        require(len(types) <= 512, "too many BTF types requested")
        command = [str(helper), "--vmlinux", str(vmlinux), "--module", str(module)]
        for name in types:
            command.extend(("--type", name))
        result = subprocess.run(command, text=True, capture_output=True, timeout=120,
                                env={**os.environ, "LC_ALL": "C"})
        inspection = load_json(result.stdout)
        require(isinstance(inspection, dict) and inspection.get("format") == "venus-sukisu-btf-v1",
                "BTF helper returned an unsupported JSON format")
        report["btf"] = inspection
        report["btf_helper_stderr"] = result.stderr
        check("split_btf_sections",
              metadata["sections"].get(".BTF", 0) > 0
              and metadata["sections"].get(".BTF.base", 0) > 0,
              sizes={name: metadata["sections"].get(name) for name in (".BTF", ".BTF.base")})
        check("split_btf_relocation", result.returncode == 0 and inspection.get("ok")
              and inspection.get("relocation_ok"), returncode=result.returncode,
              error=inspection.get("error"))
        target_view = inspection.get("vmlinux", {})
        target_module = unique_candidate(target_view, "module")
        this_module = metadata["this_module"]
        report["this_module"] = this_module
        instances = this_module["symbols"]
        size_ok = (target_module is not None and len(instances) == 1
                   and instances[0]["value"] == 0
                   and instances[0]["size"] == this_module.get("section_size")
                   == target_module["size"])
        check("this_module_size", size_ok,
              symbol_sizes=[entry["size"] for entry in instances],
              section_size=this_module.get("section_size"),
              target_btf_size=target_module["size"] if target_module else None)
        for symbol, member in (("init_module", "init"), ("cleanup_module", "exit")):
            relocs = [value for value in this_module["relocations"] if value["symbol"] == symbol]
            members = member_candidates(target_module, member) if target_module else []
            matches = (len(relocs) == len(members) == 1
                       and members[0]["bit_offset"] % 8 == 0
                       and relocs[0]["offset"] == members[0]["bit_offset"] // 8
                       and relocs[0]["type"] == 0x101 and relocs[0]["addend"] == 0)
            check("this_module_" + member + "_offset", matches,
                  module_relocations=relocs, target_members=members)
        if profile is not None:
            comparison = compare_profile(target_view, profile_entries)
            check("explicit_abi_profile", not comparison["mismatches"], **comparison)

        for label, path in (("vmlinux", vmlinux), ("config", config_path),
                            ("btf_check", helper), ("Module.symvers", symvers)):
            report["sha256"][label] = digest(path)
        changed = [str(path) for path, before in snapshots.items()
                   if not path.exists() or stamp(path) != before]
        check("stable_inputs", not changed, changed=changed)
        exit_code = 0 if all(value["ok"] for value in report["checks"].values()) else 1
    except (OSError, ValueError, UnicodeError, struct.error, subprocess.SubprocessError) as error:
        report["errors"].append(str(error))
    report.update({"ok": exit_code == 0, "exit_status": exit_code,
                   "status": ("verified", "mismatch", "error")[exit_code]})
    print(json.dumps(report, ensure_ascii=False, indent=2, sort_keys=True))
    return exit_code


if __name__ == "__main__":
    sys.exit(main())
