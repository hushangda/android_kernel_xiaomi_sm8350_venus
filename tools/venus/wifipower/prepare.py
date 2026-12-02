"""Adapt this exact Xiaomi Wi-Fi telemetry daemon to the Venus VNDK and chip."""
import hashlib
import struct
import sys
from pathlib import Path

src, dst = map(Path, sys.argv[1:])
b = bytearray(src.read_bytes())
if hashlib.sha256(b).hexdigest() != '7fd13f93e7272c68b6215b92fbaf51bd4105536322ac7796a6abaad053c43228':
    raise SystemExit("unexpected mipower_hal input")
# The vendor@30 namespace has the real Android-17 C++ runtime under this
# private SONAME; the power service already ships it at /vendor/lib64/libv++.so.
assert b.count(b'libc++.so\0') == 1
off = b.index(b'libc++.so\0')
b[off:off + 10] = b'libv++.so\0'

def word(offset):
    return struct.unpack_from('<Q', b, offset)[0]

def cstring(position):
    return bytes(b[position:b.index(0, position)]).decode()

phoff = word(32)
phentsize, phnum = struct.unpack_from('<HH', b, 54)
phdrs = [struct.unpack_from('<IIQQQQQQ', b, phoff + n * phentsize)
         for n in range(phnum)]
def offset(va):
    return next(p[2] + va - p[3] for p in phdrs
                if p[0] == 1 and p[3] <= va < p[3] + p[5])
dynamic = next(p for p in phdrs if p[0] == 2)
base, size = dynamic[2], dynamic[5]
tags = [struct.unpack_from('<QQ', b, i) for i in range(base, base + size, 16)]
strtab = offset(next(v for t,v in tags if t == 5))
unused = {'libbinder.so','libcrypto.so','libnetutils.so','libsysutils.so','libbase.so','libutils.so'}
kept = [(t,v) for t,v in tags if not (t == 1 and cstring(strtab + v) in unused)]
assert len(tags) - len(kept) == len(unused)
b[base:base+size] = b''.join(struct.pack('<QQ', *p) for p in kept).ljust(size, b'\0')

# Select the daemon's existing literal-path copy on a board whose WLAN chip
# property ("685x") and kernel driver's sysfs directory ("wifi") differ.
src_word = offset(0x65a0)
assert struct.unpack_from('<I', b, src_word)[0] == 0x340000e8
struct.pack_into('<I', b, src_word, 0x14000000 | ((0x65dc - 0x65a0) // 4))
old, new = b'/sys/kernel/peach_v2/power_stats\0', b'/sys/kernel/wifi/power_stats\0'
assert b.count(old) == 1
start = b.index(old)
b[start:start+len(old)] = new.ljust(len(old), b'\0')
dst.write_bytes(b)
dst.chmod(0o755)
