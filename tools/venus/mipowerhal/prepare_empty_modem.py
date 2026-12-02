#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Accept zero events from the pinned 18P modem sampler after libc++ staging."""

import hashlib
from pathlib import Path
import struct
import sys


def prepare(path: Path) -> None:
    blob = bytearray(path.read_bytes())
    if hashlib.sha256(blob).hexdigest() != "c61010d8378958b07f4edf3a801b86c7bfeccc072618fb33adf2744a1b5efe9c":
        raise ValueError("unexpected 18P MiPowerHAL implementation or private libc++ stage")
    # getModemStatsInternal returns NULL on an ioctl error. After successful
    # I/O it tests the unsigned count using SUB #1001, CMN #1001, B.HI.
    # C is set for [0, 1000]. B.HI also requires !Z, dropping only zero.
    offset = 0x9390
    if struct.unpack_from("<III", blob, offset) != (0x510FA488, 0x310FA51F, 0x54000348):
        raise ValueError("unexpected modem count validation")
    struct.pack_into("<I", blob, offset + 8, 0x54000342)  # B.HS, same success path
    previous = b"Invalid event count: %d (valid range: 1-%d)"
    if blob.count(previous) != 1:
        raise ValueError("unexpected modem error message")
    path.write_bytes(blob.replace(previous, previous.replace(b"1-", b"0-")))


if __name__ == "__main__":
    prepare(Path(sys.argv[1]))
