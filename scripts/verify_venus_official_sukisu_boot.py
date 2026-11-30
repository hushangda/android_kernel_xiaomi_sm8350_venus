#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Verify an official SukiSU boot-patch result without modifying any input.

Only Android boot v3, one gzip member per ramdisk, and one newc archive are
supported. Kernel references may be raw ARM64 Image or a single gzip member.
References must already have been authenticated by the caller.
The JSON report describes exact payload matches and every permitted installer
transformation; matching a bundled marker alone never authenticates a module.

Default: JSON on stdout, no files written. Optional --manifest creates a new
report and refuses to overwrite any existing path. Exit 0: verified; 1:
verification mismatch; 2: malformed/unsupported input or an I/O error.

Policy: SukiSU Nova v3.0.0 boot_patch.rs and android_bootimg commit 150425b.
The latter sorts entries, assigns new inode numbers, normalizes bookkeeping
metadata, and omits the archive's "." entry. Those changes are reported, not
misrepresented as byte-for-byte preservation.
"""

import argparse
from collections import Counter
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import struct
import sys
import zlib

PAGE = 4096
V3_HEADER = 1580
MAX_BYTES = 1024 * 1024 * 1024
INPUT_NAMES = ("base", "kernel", "module", "init", "image")
TARGETS = {b"init", b"init.real", b"kernelsu.ko", b"ksu_config"}
FIELD_NAMES = (
    "ino", "mode", "uid", "gid", "nlink", "mtime", "filesize",
    "devmajor", "devminor", "rdevmajor", "rdevminor", "namesize", "check",
)
SEMANTIC_FIELDS = (1, 2, 3, 9, 10)
REMOVALS = {
    b"": "android_bootimg Cpio::load_from_data omits the root '.' entry",
    b"allow_shell": "boot_patch removes the legacy allow_shell file",
    b"ksu_spoof_release": "boot_patch removes the legacy release-spoof file",
    b"ksu_spoof_version": "boot_patch removes the legacy version-spoof file",
    b"force_debuggable": "default boot_patch removes force_debuggable",
    b"adb_debug.prop": "default boot_patch removes adb_debug.prop",
}
POLICY_SOURCES = [
    "https://github.com/SukiSU-Nova/SukiSU-Nova/blob/v3.0.0/userspace/ksud/src/boot_patch.rs",
    "https://github.com/5ec1cff/android_bootimg/blob/"
    "150425b027c76ea104c82e408571651f2181b2c2/android-bootimg/src/cpio.rs",
    "https://github.com/5ec1cff/android_bootimg/blob/"
    "150425b027c76ea104c82e408571651f2181b2c2/android-bootimg/src/patcher.rs",
]


def require(condition, message):
    if not condition:
        raise ValueError(message)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def align(size, boundary=PAGE):
    return (size + boundary - 1) // boundary * boundary


def stamp(value):
    return (value.st_dev, value.st_ino, value.st_size,
            value.st_mtime_ns, value.st_ctime_ns)


def display(name):
    return name.decode("utf-8", errors="backslashreplace") or "."


def read_input(path):
    with path.open("rb") as stream:
        before = os.fstat(stream.fileno())
        require(stat.S_ISREG(before.st_mode), str(path) + ": expected a regular file")
        require(0 < before.st_size <= MAX_BYTES,
                str(path) + ": empty file or input exceeds 1 GiB")
        data = stream.read(MAX_BYTES + 1)
        after = os.fstat(stream.fileno())
    require(stamp(before) == stamp(after) and len(data) == before.st_size,
            str(path) + ": input changed while being read")
    return data, stamp(after)


def gzip_one(data, label):
    require(data[:2] == b"\x1f\x8b", label + ": expected gzip")
    decoder = zlib.decompressobj(31)
    raw = decoder.decompress(data, MAX_BYTES + 1)
    require(len(raw) <= MAX_BYTES and not decoder.unconsumed_tail,
            label + ": decompressed data exceeds 1 GiB")
    raw += decoder.flush()
    require(len(raw) <= MAX_BYTES and decoder.eof and not decoder.unused_data,
            label + ": incomplete gzip, extra data/member, or size limit exceeded")
    return raw


def parse_boot(data, label):
    require(len(data) >= PAGE and data[:8] == b"ANDROID!",
            label + ": invalid Android boot header")
    kernel_size, ramdisk_size = struct.unpack_from("<II", data, 8)
    header_size = struct.unpack_from("<I", data, 20)[0]
    version = struct.unpack_from("<I", data, 40)[0]
    require(version == 3 and header_size == V3_HEADER,
            label + ": only boot v3/header_size=1580 is supported")
    require(kernel_size and ramdisk_size, label + ": empty kernel or ramdisk")
    ramdisk_start = PAGE + align(kernel_size)
    payload_end = ramdisk_start + align(ramdisk_size)
    require(payload_end <= len(data) and len(data) % PAGE == 0,
            label + ": truncated or non-page-aligned image")
    for name, padding in (
        ("header", data[header_size:PAGE]),
        ("kernel", data[PAGE + kernel_size:ramdisk_start]),
        ("ramdisk", data[ramdisk_start + ramdisk_size:payload_end]),
        ("tail", data[payload_end:]),
    ):
        require(not any(padding), label + ": nonzero " + name + " padding/tail")
    return {
        "header": data[:PAGE],
        "kernel": memoryview(data)[PAGE:PAGE + kernel_size],
        "ramdisk": memoryview(data)[ramdisk_start:ramdisk_start + ramdisk_size],
        "kernel_size": kernel_size, "ramdisk_size": ramdisk_size,
        "payload_end": payload_end, "zero_tail_bytes": len(data) - payload_end,
    }


def canonical_name(name):
    require(name and not name.startswith(b"/"), "newc: empty or absolute path")
    parts = [part for part in name.split(b"/") if part not in (b"", b".")]
    require(b".." not in parts, "newc: parent path component")
    return b"/".join(parts)


def parse_newc(raw, label):
    entries, names, offset = [], set(), 0
    view = memoryview(raw)
    while offset < len(raw):
        start = offset
        require(offset + 110 <= len(raw), label + ": truncated newc header")
        require(raw[offset:offset + 6] == b"070701", label + ": expected newc 070701")
        numbers = raw[offset + 6:offset + 110]
        require(re.fullmatch(rb"[0-9a-fA-F]{104}", numbers) is not None,
                label + ": invalid newc hexadecimal fields")
        fields = [int(numbers[i:i + 8], 16) for i in range(0, 104, 8)]
        size, name_size = fields[6], fields[11]
        require(name_size > 1, label + ": invalid newc name length")
        name_start = offset + 110
        name_end = name_start + name_size
        data_start = align(name_end, 4)
        data_end = data_start + size
        offset = align(data_end, 4)
        require(offset <= len(raw), label + ": newc record outside archive")
        name = raw[name_start:name_end]
        require(name[-1:] == b"\0" and b"\0" not in name[:-1],
                label + ": invalid newc name terminator")
        name = name[:-1]
        require(fields[12] == 0, label + ": nonzero newc checksum")
        if name == b"TRAILER!!!":
            require(size == 0 and not any(raw[offset:]),
                    label + ": trailer payload or extra archive/data")
            return entries, {
                "fields": fields, "raw_sha256": sha(view[start:offset]),
                "zero_tail_bytes": len(raw) - offset,
            }
        key = canonical_name(name)
        require(key not in names, label + ": duplicate/aliased path " + display(name))
        names.add(key)
        entries.append({
            "name": name, "key": key, "fields": fields,
            "data": view[data_start:data_end], "raw": view[start:offset],
            "padding_zero": not any(raw[name_end:data_start])
                            and not any(raw[data_end:offset]),
        })
    raise ValueError(label + ": missing newc trailer")


def describe(entry):
    return {
        "path": display(entry["name"]), "bytes": len(entry["data"]),
        "sha256": sha(entry["data"]),
        "metadata": dict(zip(FIELD_NAMES, entry["fields"])),
        "mode_octal": oct(entry["fields"][1]),
    }


def check(report, name, ok, **details):
    report["checks"][name] = {"ok": bool(ok), **details}


def elf64(data, label, types):
    require(len(data) >= 64 and data[:7] == b"\x7fELF\x02\x01\x01",
            label + ": expected ELF64 little endian")
    header = struct.unpack_from("<HHIQQQIHHHHHH", data, 16)
    require(header[0] in types and header[1] == 183,
            label + ": expected compatible AArch64 ELF type")
    return header


def validate_references(inputs):
    elf64(inputs["module"], "module", (1,))
    header = elf64(inputs["init"], "init", (2, 3))
    phoff, phsize, phnum = header[4], header[8], header[9]
    require(phsize == 56 and phnum and phoff + phsize * phnum <= len(inputs["init"]),
            "init: invalid ELF program headers")
    loads = 0
    for index in range(phnum):
        kind, _flags, off, _vaddr, _paddr, size, _memsz, _align = struct.unpack_from(
            "<IIQQQQQQ", inputs["init"], phoff + index * phsize)
        require(kind != 3, "init: dynamic interpreter present; expected a static loader")
        require(off + size <= len(inputs["init"]), "init: segment outside ELF")
        loads += kind == 1
        if kind == 2:
            require(size % 16 == 0, "init: invalid dynamic segment")
            for pos in range(off, off + size, 16):
                tag, _value = struct.unpack_from("<qQ", inputs["init"], pos)
                if tag == 0:
                    break
                require(tag != 1, "init: DT_NEEDED requires an external library")
    require(loads > 0, "init: no loadable ELF segment")
    encoding = "gzip" if inputs["kernel"].startswith(b"\x1f\x8b") else "raw"
    raw = gzip_one(inputs["kernel"], "kernel") if encoding == "gzip" else inputs["kernel"]
    require(len(raw) >= 64 and raw[56:60] == b"ARM\x64",
            "kernel: payload is not an ARM64 Image (possible double compression)")
    banners = re.findall(rb"Linux version [0-9][^\x00\r\n]{1,2048}", raw)
    numbered = list(dict.fromkeys(b for b in banners if re.search(rb"#\d+\b", b)))
    require(len(numbered) <= 1, "kernel: conflicting numbered Linux banners")
    banner = (numbered or banners or [b""])[0].decode("utf-8", errors="replace")
    return {
        "encoding": encoding, "uncompressed_bytes": len(raw), "uncompressed_sha256": sha(raw),
        "banner": banner or None,
    }


def split_config_tokens(text):
    # Match boot_patch.rs, retaining quotes/escapes in the stored tokens.
    tokens, current, quoted, escaped = [], [], False, False
    for char in text:
        if escaped:
            current.extend(("\\", char))
            escaped = False
        elif quoted and char == "\\":
            escaped = True
        elif char == '"':
            quoted = not quoted
            current.append(char)
        elif char in " \t\n\r" and not quoted:
            if current:
                tokens.append("".join(current))
                current = []
        else:
            current.append(char)
    require(not quoted and not escaped, "ksu_config: unterminated quote/escape")
    if current:
        tokens.append("".join(current))
    return tokens


def compare_preserved(before, after):
    problems = {}
    if before["data"] != after["data"]:
        problems["data"] = {"before_sha256": sha(before["data"]),
                            "after_sha256": sha(after["data"])}
    for index in SEMANTIC_FIELDS:
        if before["fields"][index] != after["fields"][index]:
            problems[FIELD_NAMES[index]] = {
                "before": before["fields"][index], "after": after["fields"][index],
            }
    return problems


def verify(report, inputs):
    report["kernel_reference"] = validate_references(inputs)
    base = parse_boot(inputs["base"], "base")
    image = parse_boot(inputs["image"], "image")
    check(report, "kernel_exact_bytes", image["kernel"] == inputs["kernel"],
          expected_sha256=sha(inputs["kernel"]), actual_sha256=sha(image["kernel"]))
    expected_header = bytearray(base["header"])
    struct.pack_into("<II", expected_header, 8, image["kernel_size"], image["ramdisk_size"])
    changed_header = [
        i for i, (old, new) in enumerate(zip(expected_header, image["header"]))
        if old != new
    ]
    check(report, "header_preserved_except_payload_sizes", not changed_header,
          unexpected_changed_offsets=changed_header)
    # The official patcher is run on a kernel-replaced, otherwise unpatched
    # intermediate image. It retains that input length when the payload shrinks.
    intermediate_bytes = PAGE + align(len(inputs["kernel"])) + align(base["ramdisk_size"])
    expected_length = max(intermediate_bytes, image["payload_end"])
    check(report, "image_length_matches_official_repacker",
          len(inputs["image"]) == expected_length,
          expected_bytes=expected_length, actual_bytes=len(inputs["image"]),
          zero_tail_bytes=image["zero_tail_bytes"],
          kernel_replaced_unpatched_source_bytes=intermediate_bytes)

    raw_base = gzip_one(base["ramdisk"], "base ramdisk")
    raw_image = gzip_one(image["ramdisk"], "image ramdisk")
    before, before_trailer = parse_newc(raw_base, "base ramdisk")
    after, after_trailer = parse_newc(raw_image, "image ramdisk")
    old = {entry["key"]: entry for entry in before}
    new = {entry["key"]: entry for entry in after}
    base_ok = b"init" in old and not (TARGETS - {b"init"}) & old.keys()
    check(report, "base_is_unpatched", base_ok,
          existing_target_paths=[display(key) for key in sorted(TARGETS & old.keys())])
    if not base_ok:
        return

    check(report, "original_init_supported",
          stat.S_IFMT(old[b"init"]["fields"][1]) in (stat.S_IFREG, stat.S_IFLNK))
    hardlinks = [
        display(e["name"]) for e in before
        if stat.S_IFMT(e["fields"][1]) == stat.S_IFREG and e["fields"][4] > 1
    ]
    check(report, "no_regular_hardlinks_lost_by_official_serializer", not hardlinks,
          paths=hardlinks)

    removed = old.keys() - new.keys()
    added = new.keys() - old.keys()
    expected_removed = old.keys() & REMOVALS.keys()
    expected_added = TARGETS - {b"init"}
    check(report, "ramdisk_path_set",
          removed == expected_removed and added == expected_added,
          removed=[display(key) for key in sorted(removed)],
          added=[display(key) for key in sorted(added)],
          unexpected_removed=[display(key) for key in sorted(removed - expected_removed)],
          unexpected_added=[display(key) for key in sorted(added - expected_added)],
          expected_removals_still_present=[
              display(key) for key in sorted(expected_removed & new.keys())
          ])
    deliberate = [
        {"action": "remove", "reason": REMOVALS[key], "before": describe(old[key])}
        for key in sorted(removed & REMOVALS.keys())
    ]
    preserved, metadata_counts, metadata_examples, issues = [], Counter(), {}, []
    for entry in before:
        key = entry["key"]
        if key in expected_removed:
            continue
        destination = b"init.real" if key == b"init" else key
        candidate = new.get(destination)
        if candidate is None:
            issues.append({"path": display(entry["name"]), "error": "missing preserved entry"})
            continue
        problems = compare_preserved(entry, candidate)
        if key != b"init" and entry["name"] != candidate["name"]:
            problems["name"] = {"before": display(entry["name"]),
                                "after": display(candidate["name"])}
        if problems:
            issues.append({"path": display(entry["name"]),
                           "output_path": display(candidate["name"]), "differences": problems})
        else:
            preserved.append(display(entry["name"]))
        for index, field in enumerate(FIELD_NAMES):
            if entry["fields"][index] != candidate["fields"][index]:
                metadata_counts[field] += 1
                examples = metadata_examples.setdefault(field, [])
                if len(examples) < 5:
                    examples.append({
                        "path": display(entry["name"]), "output_path": display(candidate["name"]),
                        "before": entry["fields"][index], "after": candidate["fields"][index],
                    })
    check(report, "original_contents_permissions_owners_rdev_preserved",
          not issues, preserved_entries=len(preserved), differences=issues)
    if b"init.real" in new:
        deliberate.append({
            "action": "rename", "from": "init", "to": "init.real",
            "before": describe(old[b"init"]), "after": describe(new[b"init.real"]),
        })

    normalization_errors = []
    ordered = [entry["name"] for entry in after]
    for index, entry in enumerate(after):
        expected = {0: 300000 + index, 4: 1, 5: 0, 7: 0, 8: 0, 12: 0}
        wrong = {FIELD_NAMES[i]: {"expected": value, "actual": entry["fields"][i]}
                 for i, value in expected.items() if entry["fields"][i] != value}
        if not entry["padding_zero"]:
            wrong["record_padding"] = "nonzero"
        if wrong:
            normalization_errors.append({"path": display(entry["name"]), "differences": wrong})
    trailer_expected = [300000 + len(after), 0o755, 0, 0, 1, 0, 0, 0, 0, 0, 0, 11, 0]
    check(report, "official_cpio_serialization",
          ordered == sorted(ordered) and not normalization_errors
          and after_trailer["fields"] == trailer_expected
          and after_trailer["zero_tail_bytes"] == 0,
          sorted_by_name=ordered == sorted(ordered), differences=normalization_errors,
          expected_trailer=trailer_expected, actual_trailer=after_trailer["fields"],
          archive_zero_tail_bytes=after_trailer["zero_tail_bytes"])

    for key, reference, mode in (
        (b"init", "init", 0o755), (b"kernelsu.ko", "module", 0o755),
    ):
        entry = new.get(key)
        exact = entry is not None and entry["data"] == inputs[reference]
        regular = entry is not None and (
            entry["fields"][1:4] == [stat.S_IFREG | mode, 0, 0]
            and entry["fields"][9:11] == [0, 0]
        )
        check(report, reference + "_official_reference_exact_bytes",
              exact and regular, expected_sha256=sha(inputs[reference]),
              actual=describe(entry) if entry else None,
              exact_bytes=exact, expected_mode_octal=oct(stat.S_IFREG | mode))
        if entry is not None:
            deliberate.append({"action": "replace" if key == b"init" else "add",
                               "after": describe(entry)})

    config = new.get(b"ksu_config")
    config_report = {"present": config is not None}
    config_ok = False
    if config is not None:
        try:
            payload = bytes(config["data"])
            require(b"\0" not in payload, "ksu_config: embedded NUL")
            text = payload.decode("utf-8")
            tokens = split_config_tokens(text)
            bundled = [token for token in tokens
                       if token.split("=", 1)[0].replace('"', "") == "bundled"]
            config_ok = (
                bundled == ["bundled=1"] and text == " ".join(tokens)
                and "--" not in [token.replace('"', "") for token in tokens]
                and config["fields"][1:4] == [stat.S_IFREG | 0o644, 0, 0]
                and config["fields"][9:11] == [0, 0]
            )
            config_report.update({
                "text": text, "tokens": tokens, "bundled_tokens": bundled,
                "additional_tokens": [token for token in tokens if token != "bundled=1"],
                "metadata": describe(config),
            })
        except (ValueError, UnicodeError) as error:
            config_report["error"] = str(error)
        deliberate.append({"action": "add", "after": describe(config)})
    check(report, "actual_ramdisk_bundled_parameter", config_ok, **config_report)
    report["ramdisk"] = {
        "before": {"entries": len(before), "compressed_sha256": sha(base["ramdisk"]),
                   "raw_bytes": len(raw_base), "raw_sha256": sha(raw_base),
                   "trailer": before_trailer},
        "after": {"entries": len(after), "compressed_sha256": sha(image["ramdisk"]),
                  "raw_bytes": len(raw_image), "raw_sha256": sha(raw_image),
                  "trailer": after_trailer},
        "intentional_installer_changes": deliberate,
        "bookkeeping_changes": {
            "policy": {"order": "name-sorted", "ino": "300000 + output entry index",
                       "nlink": 1, "mtime": 0, "devmajor": 0, "devminor": 0,
                       "init_namesize": "init renamed to init.real"},
            "changed_entry_counts": dict(metadata_counts),
            "examples": metadata_examples,
        },
        "all_original_records_byte_identical": all(
            entry["key"] in new and entry["raw"] == new[entry["key"]]["raw"]
            for entry in before
        ),
        "unrelated_records_byte_identical_count": sum(
            entry["key"] not in TARGETS and entry["key"] in new
            and entry["raw"] == new[entry["key"]]["raw"] for entry in before
        ),
        "original_root_entry_omitted": b"" in removed,
        "preserved_contents_permissions_owners_rdev_count": len(preserved),
    }


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    for name in INPUT_NAMES:
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--manifest", type=Path,
                        help="create a new JSON report; never overwrite an existing path")
    args = parser.parse_args(argv)
    report = {
        "format": "venus-official-sukisu-boot-verification-v1",
        "policy_sources": POLICY_SOURCES,
        "reference_authentication": "caller supplies independently authenticated release files",
        "device_actions_performed": False, "inputs_modified": False,
        "inputs": {}, "checks": {}, "errors": [],
    }
    exit_code = 2
    try:
        paths = {name: getattr(args, name).expanduser().resolve(strict=True)
                 for name in INPUT_NAMES}
        inputs, snapshots = {}, {}
        for name, path in paths.items():
            data, snapshot = read_input(path)
            inputs[name], snapshots[name] = data, snapshot
            report["inputs"][name] = {
                "path": str(path), "bytes": len(data), "sha256": sha(data),
            }
        verify(report, inputs)
        changed = [name for name, path in paths.items()
                   if stamp(path.stat()) != snapshots[name]]
        check(report, "inputs_unchanged_during_verification", not changed, changed=changed)
        exit_code = 0 if all(item["ok"] for item in report["checks"].values()) else 1
    except (OSError, ValueError, zlib.error, struct.error) as error:
        report["errors"].append(str(error))
    report.update({"ok": exit_code == 0, "exit_status": exit_code,
                   "status": ("verified", "mismatch", "error")[exit_code]})
    if args.manifest:
        target = args.manifest.expanduser().absolute()
        try:
            report["manifest_path"] = str(target)
            payload = json.dumps(report, ensure_ascii=False, indent=2, sort_keys=True) + "\n"
            with target.open("x", encoding="utf-8") as stream:
                stream.write(payload)
                stream.flush()
                os.fsync(stream.fileno())
        except OSError as error:
            report.pop("manifest_path", None)
            report["errors"].append("cannot create manifest: " + str(error))
            report.update({"ok": False, "exit_status": 2, "status": "error"})
            exit_code = 2
    print(json.dumps(report, ensure_ascii=False, indent=2, sort_keys=True))
    return exit_code


if __name__ == "__main__":
    sys.exit(main())
