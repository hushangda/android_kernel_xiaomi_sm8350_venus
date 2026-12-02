#!/usr/bin/env bash
# Stage the verified donor payload in an unused ROM build directory.
set -euo pipefail
if (( $# != 2 )); then
    echo "usage: $0 EXTRACTED_DONOR_VENDOR NEW_STAGING_DIRECTORY" >&2
    exit 2
fi
src=$(realpath -e "$1")
dest=$(realpath -m "$2")
assets=$(cd -- "$(dirname -- "$0")" && pwd)
(cd "$src" && sha256sum --strict --check "$assets/SHA256SUMS")
if [[ -e "$dest" || -L "$dest" ]]; then
    echo "staging directory already exists: $dest" >&2
    exit 1
fi
mkdir -p "$(dirname "$dest")"
tmp=$(mktemp -d "$(dirname "$dest")/.minet-stage.XXXXXX")
trap 'rm -rf -- "$tmp"' EXIT
while read -r hash path; do
    mode=0644
    [[ $path == bin/* ]] && mode=0755
    target=$path
    if [[ $path == lib64/libc++.so ]]; then
        target=lib64/libv++.so
    fi
    install -D -m "$mode" "$src/$path" "$tmp/vendor/$target"
    echo "$hash  $tmp/vendor/$target" | sha256sum --strict --check --status
    if [[ $path != bin/minetd ]]; then
        python3 "$assets/../private_libcpp.py" "$path" "$tmp/vendor/$target"
    fi
done < "$assets/SHA256SUMS"
# The donor recreates /dev/socket/minetd and overwrites init's mode after bind.
# Use the same 0660 as the rc. The expected output hash pins every other byte.
python3 - "$tmp/vendor/bin/minetd" <<'PY'
import hashlib
import sys
from pathlib import Path

path = Path(sys.argv[1])
data = bytearray(path.read_bytes())
offset = 0x8840
if data[offset:offset + 8] != bytes.fromhex("c1368052 e7260094"):
    sys.exit("unexpected minetd chmod call")
data[offset:offset + 4] = bytes.fromhex("01368052")  # mov w1, #0660
if hashlib.sha256(data).hexdigest() != "705f2c4ae9f959025ef60fffd8f01b32966c73b97ce1edcbddbf288a739abd1a":
    sys.exit("unexpected adapted minetd hash")
path.write_bytes(data)
PY
install -D -m0644 "$assets/minet.rc" "$tmp/vendor/etc/init/venus-minet.rc"
install -D -m0644 "$assets/manifest.xml" "$tmp/vendor/etc/vintf/manifest/venus-minet.xml"
chmod 0755 "$tmp"
mv -Tn "$tmp" "$dest"
[[ ! -e "$tmp" ]]
