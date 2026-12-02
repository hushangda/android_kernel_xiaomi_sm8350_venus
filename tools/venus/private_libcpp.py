#!/usr/bin/env python3
"""Retarget a verified 18P HAL ELF to the Venus vendor-private libc++."""
import argparse
import hashlib
import os
from pathlib import Path
import stat
import struct
import subprocess
import tempfile


OLD = b"libc++.so"
NEW = b"libv++.so"
RUNTIME = "lib64/libc++.so"
OUTPUTS = {
    RUNTIME: "578b595888deeb347b1a827d4ef5dba9f1ebdcacbed508df8b4ee0b3156d07f7",
    "bin/hw/vendor.xiaomi.aidl.minet@1.0-service": "dc74f30866c25a998a666333932c5f662e12b72603103d3be795dcf571eb67a0",
    "lib64/vendor.xiaomi.aidl.minet-V1-ndk.so": "017c46137a4b935066d6ace7cbd81d4906672a1f57947e5968427515d5ed1595",
    "lib64/vendor.xiaomi.aidl.miwill-V1-ndk.so": "dfe14ce830b48e51eaf587da4d03333b2571eac052fca668709fb179c59438e1",
    "lib64/vendor.qti.sla.service-V1-ndk.so": "bd287fe82d7d31062ac9c4592cf49b2c75ec81429ed0dbc59229fb5cdd66e0bd",
    "bin/hw/vendor.xiaomi.aidl.mipowerhal@1.0-service": "6546d26b5334359b54b5501dce90e503da85e90bb1f888f57b1790d02b1a23f0",
    "lib64/vendor.xiaomi.aidl.mipowerhal-V2-ndk.so": "fc7436335f6520df2a7da219f00f5a7d47f9469ec7888c082096a0097fc37504",
    "lib64/vendor.xiaomi.aidl.mipowerhal@1.0-impl.so": "c61010d8378958b07f4edf3a801b86c7bfeccc072618fb33adf2744a1b5efe9c",
    "lib64/power.hal.cachealloc-V1-ndk.so": "e56379a7937b90bc7c6b5c6103886d11d88dcc2120afd0089b9764185918e736",
}


def donor_digest(name):
    root = Path(__file__).resolve().parent
    hashes = set()
    for component in ("minet", "mipowerhal"):
        for line in (root / component / "SHA256SUMS").read_text().splitlines():
            digest, member = line.split()
            if member == name:
                hashes.add(digest)
    if len(hashes) != 1:
        raise ValueError(f"missing or conflicting donor SHA-256 for {name}")
    return hashes.pop()


def retarget(data, tag):
    # These hash-pinned inputs are ELF64 little-endian AArch64. Resolve
    # DT_STRTAB through its file-backed PT_LOAD segment before editing it.
    if data[:6] != b"\x7fELF\x02\x01" or struct.unpack_from("<H", data, 18)[0] != 183:
        raise ValueError("expected little-endian AArch64 ELF64")
    phoff, = struct.unpack_from("<Q", data, 32)
    size, count = struct.unpack_from("<HH", data, 54)
    segments = [struct.unpack_from("<IIQQQQQQ", data, phoff + i * size) for i in range(count)]
    dynamic, = [p for p in segments if p[0] == 2]  # PT_DYNAMIC
    tags = []
    for key, value in struct.iter_unpack("<qQ", data[dynamic[2]:dynamic[2] + dynamic[5]]):
        if key == 0:
            break
        tags.append((key, value))
    addr, = [v for k, v in tags if k == 5]     # DT_STRTAB
    length, = [v for k, v in tags if k == 10]  # DT_STRSZ
    load, = [p for p in segments if p[0] == 1 and p[3] <= addr and addr + length <= p[3] + p[5]]
    start = load[2] + addr - load[3]
    strings = data[start:start + length]
    offsets = [v for k, v in tags if k == tag and strings[v:v + len(OLD) + 1] == OLD + b"\0"]
    if len(offsets) != 1:
        raise ValueError("expected exactly one libc++ reference in the requested dynamic tag")
    pos = start + offsets[0]
    return data[:pos] + NEW + data[pos + len(OLD):]


def abi(path):
    # Includes overlapping/suffix references in dynstr, symbol versions and
    # relocations. A change beyond the approved SONAME/NEEDED line is fatal.
    return subprocess.check_output(
        ["llvm-readelf", "--wide", "--dynamic-table", "--dyn-syms", "--version-info",
         "--relocations", str(path)], env={**os.environ, "LC_ALL": "C"}
    )


def adapt(name, path):
    mode = path.lstat().st_mode
    if not stat.S_ISREG(mode):
        raise ValueError(f"staged ELF must be a regular file: {path}")
    data = path.read_bytes()
    digest = hashlib.sha256(data).hexdigest()
    if digest == OUTPUTS[name]:
        return
    if digest != donor_digest(name):
        raise ValueError(f"unexpected donor SHA-256 for {path}")
    result = retarget(data, 14 if name == RUNTIME else 1)  # DT_SONAME or DT_NEEDED
    if hashlib.sha256(result).hexdigest() != OUTPUTS[name]:
        raise ValueError(f"unexpected adapted SHA-256 for {name}")

    description = b"Library soname" if name == RUNTIME else b"Shared library"
    original = description + b": [" + OLD + b"]"
    expected = abi(path)
    if expected.count(original) != 1:
        raise ValueError("unexpected library entry in dynamic table")
    expected = expected.replace(original, description + b": [" + NEW + b"]")
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as tmp:
        temp = Path(tmp.name)
    try:
        temp.write_bytes(result)
        if abi(temp) != expected:
            raise ValueError("an additional ELF reference or symbol version changed")
        os.chmod(temp, stat.S_IMODE(mode))
        temp.replace(path)
    finally:
        temp.unlink(missing_ok=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("donor_path", choices=OUTPUTS)
    parser.add_argument("staged_elf", type=Path)
    args = parser.parse_args()
    try:
        adapt(args.donor_path, args.staged_elf)
    except (ValueError, OSError, subprocess.CalledProcessError) as exc:
        parser.exit(1, f"{parser.prog}: {exc}\n")
