#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
version=$(jq -er '.blockmalloc' deps.json)
archive="blockmalloc-abi-$version-linux-x86_64"
mkdir -p build/dependencies
gh release download "$version" --repo array2d/blockmalloc --pattern "$archive.tar.gz" --output - |
    tar -xzf - -C build/dependencies --strip-components=1 "$archive/include/blockmalloc/blockmalloc.h"
