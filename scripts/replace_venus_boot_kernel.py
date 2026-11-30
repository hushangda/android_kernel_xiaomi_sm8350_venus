#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Replace only the kernel block of a strict Venus Android boot-v3 image.

Accepts an unpatched or official-ksud-patched image. Keeps the compressed
ramdisk byte-for-byte, changes only kernel_size in the header, and refuses
trailing data, nonzero alignment padding, and output overwrites. No device I/O.
"""
import argparse
import json
import os
from pathlib import Path
import struct
import sys
import zlib

from pack_venus_sukisu_lkm import PAGE, kernel_info, parse_boot, publish, require, sha, stamp


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("base", "kernel", "output"):
        parser.add_argument("--" + name, required=True, type=Path)
    parser.add_argument("--serial", help="record only; never accesses a device")
    args = parser.parse_args()
    try:
        output = args.output.expanduser().absolute()
        require(not os.path.lexists(output) and
                not os.path.lexists(output.with_suffix(".json")),
                "refusing to overwrite an existing image or manifest")
        paths = {name: getattr(args, name).expanduser().resolve()
                 for name in ("base", "kernel")}
        before = {name: stamp(path) for name, path in paths.items()}
        data = {name: path.read_bytes() for name, path in paths.items()}
        header, old_kernel, ramdisk = parse_boot(data["base"])
        info = kernel_info(data["kernel"])
        require(0 < len(data["kernel"]) <= 0xffffffff, "invalid kernel size")
        new_header = bytearray(header)
        struct.pack_into("<I", new_header, 8, len(data["kernel"]))
        require(new_header[:8] == header[:8] and new_header[12:] == header[12:],
                "unexpected boot header change")
        image = bytes(new_header) + data["kernel"]
        image += b"\0" * (-len(data["kernel"]) % PAGE)
        image += ramdisk + b"\0" * (-len(ramdisk) % PAGE)
        check_header, check_kernel, check_ramdisk = parse_boot(image)
        require(check_kernel == data["kernel"] and check_ramdisk == ramdisk,
                "kernel or ramdisk round-trip mismatch")
        require(all(stamp(paths[name]) == state for name, state in before.items()),
                "input changed while replacing kernel")
        manifest = {
            "format": "venus-boot-v3-kernel-replacement",
            "header_preserved_except": ["kernel_size"],
            "inputs": {name: {"path": str(paths[name]), "bytes": len(value),
                             "sha256": sha(value)}
                       for name, value in data.items()},
            "output": {"path": str(output), "bytes": len(image), "sha256": sha(image)},
            "previous_kernel_sha256": sha(old_kernel),
            "ramdisk_preserved_exactly": True,
            "ramdisk_sha256": sha(ramdisk),
            "kernel": info,
            "expected_build": info["expected_build"],
            "device_actions_performed": False,
        }
        if args.serial:
            manifest["serial"] = args.serial
        metadata = publish(output, image, manifest)
        print(json.dumps({"ok": True, "image": str(output), "manifest": str(metadata),
                          "sha256": sha(image), "expected_build": info["expected_build"]},
                         ensure_ascii=False, indent=2))
        return 0
    except (OSError, ValueError, zlib.error, struct.error) as error:
        print(json.dumps({"ok": False, "error": str(error)}, ensure_ascii=False),
              file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
