#!/usr/bin/env bash
set -euo pipefail
root=$(dirname "$0")/..
destination="$root/build/dependencies"
mkdir -p "$destination/include/blockmalloc"
if (( $# )); then
    install -m 644 "$1/include/blockmalloc/"{blockmalloc,lock}.h "$destination/include/blockmalloc/"
    exit 0
fi
version=$(jq -er '.blockmalloc' "$root/deps.json")
archive="blockmalloc-abi-$version-linux-x86_64"
gh release download "$version" --repo array2d/blockmalloc --pattern "$archive.tar.gz" --output - |
    tar -xzf - -C "$destination" --strip-components=1 "$archive/include/blockmalloc/"{blockmalloc,lock}.h
