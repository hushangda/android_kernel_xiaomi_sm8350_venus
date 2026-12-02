#!/usr/bin/env bash
# Stage the pinned 18P userspace for an offline Venus ROM build.
set -euo pipefail
if (( $# != 2 )); then
    echo "usage: $0 EXTRACTED_DONOR_VENDOR NEW_OUTPUT_DIRECTORY" >&2
    exit 2
fi
src=$(realpath -e -- "$1")
out=$(realpath -m -- "$2")
here=$(cd "$(dirname "$0")" && pwd)
test ! -e "$out" || { echo "Output already exists: $out" >&2; exit 1; }
(cd "$src" && sha256sum -c "$here/SHA256SUMS")
mkdir -p -- "$(dirname "$out")"
tmp=$(mktemp -d -- "$out.tmp.XXXXXXXX")
trap 'rm -rf -- "$tmp"' EXIT
while read -r digest name; do
    mode=0644
    [[ $name != bin/* ]] || mode=0755
    dest=$name
    if [[ $name = lib64/libc++.so ]]; then
        dest=lib64/libv++.so
    fi
    install -D -m "$mode" -- "$src/$name" "$tmp/vendor/$dest"
    cmp -- "$src/$name" "$tmp/vendor/$dest"
    python3 "$here/../private_libcpp.py" "$name" "$tmp/vendor/$dest"
done < "$here/SHA256SUMS"
python3 "$here/prepare_empty_modem.py" "$tmp/vendor/lib64/vendor.xiaomi.aidl.mipowerhal@1.0-impl.so"
install -D -m 0644 -- "$here/manifest.xml" "$tmp/vendor/etc/vintf/manifest/venus-mipowerhal.xml"
install -D -m 0644 -- "$here/mipowerhal.rc" "$tmp/vendor/etc/init/vendor.xiaomi.aidl.mipowerhal@1.0-service.rc"
chmod 0755 "$tmp"
mv -T --no-clobber -- "$tmp" "$out"
test ! -d "$tmp" || { echo "Could not install $out" >&2; exit 1; }
