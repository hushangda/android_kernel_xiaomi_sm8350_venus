#!/usr/bin/env python3
"""Stage the checked Venus ROM's surfaceflinger.rc for a Metis-enabled kernel."""
import argparse
import hashlib
import os
from pathlib import Path
import tempfile

ORIGINAL_SHA256 = "85a5df7858ec15ce135a30e15909313af44de32de040771cb23c7f80fdf27905"
MEMORY_PID = b"/proc/mi_mem_engine/sf_pid"
METIS_TID = b"/sys/module/metis/parameters/common_persist_vip_task"
ORIGINAL = b"    writepid " + MEMORY_PID + b" " + METIS_TID + b"\n"
REORDERED = b"    writepid " + METIS_TID + b" " + MEMORY_PID + b"\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="original or previously staged surfaceflinger.rc")
    parser.add_argument("staging_root", type=Path)
    args = parser.parse_args()
    data = args.source.read_bytes()
    original = data.replace(REORDERED, ORIGINAL)
    if hashlib.sha256(original).hexdigest() != ORIGINAL_SHA256 or original.count(ORIGINAL) != 1:
        parser.error("surfaceflinger.rc differs from the verified ROM input")
    output = args.staging_root / "system/etc/init/surfaceflinger.rc"
    if output.resolve() == args.source.resolve():
        parser.error("select a separate staging root to preserve the source")
    data = original.replace(ORIGINAL, REORDERED)
    if output.exists():
        if output.read_bytes() != data:
            parser.error(f"another surfaceflinger.rc exists at {output}")
    else:
        output.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.NamedTemporaryFile(dir=output.parent, delete=False) as staged:
            temp_path = Path(staged.name)
            try:
                staged.write(data)
                staged.flush()
                os.fchmod(staged.fileno(), 0o644)
                # Publish complete data without overwriting another writer's file.
                try:
                    os.link(temp_path, output)
                except FileExistsError:
                    if output.read_bytes() != data:
                        raise
            finally:
                temp_path.unlink()
    print(f"{hashlib.sha256(data).hexdigest()}  {output}")


if __name__ == "__main__":
    main()
