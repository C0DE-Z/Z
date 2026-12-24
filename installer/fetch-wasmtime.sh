#!/usr/bin/env bash
# fetch the pinned wasmtime c api for linux and macos builds (msys2 has a
# package, ubuntu has none and homebrew's is a shared library). prints the
# cmake arguments that link it statically, so the app needs nothing extra at runtime
set -euo pipefail

version=38.0.2
case "$(uname -s)-$(uname -m)" in
    Linux-x86_64) target=x86_64-linux; sha=87124ac17b39f7baec278d24d0cab9bcbb50fa235f0436cd227c9231dc82a60a ;;
    Darwin-arm64) target=aarch64-macos; sha=a958a50fe992e6cf734cb4c5be2d424561a607879540c8025c9d40ae4de51fc9 ;;
    Darwin-x86_64) target=x86_64-macos; sha=004cfb321a8a52b273d6c677f999d32cdc7e51f92468845d5cc81c2cd332f202 ;;
    *) echo "fetch-wasmtime: no pinned build for $(uname -s) $(uname -m)" >&2; exit 1 ;;
esac

dest=${1:?usage: fetch-wasmtime.sh <folder>}
name=wasmtime-v$version-$target-c-api
mkdir -p "$dest"
curl -fsSL --retry 3 -o "$dest/$name.tar.xz" \
    "https://github.com/bytecodealliance/wasmtime/releases/download/v$version/$name.tar.xz"
if command -v sha256sum > /dev/null; then
    echo "$sha  $dest/$name.tar.xz" | sha256sum -c - >&2
else
    echo "$sha  $dest/$name.tar.xz" | shasum -a 256 -c - >&2
fi
tar -xJf "$dest/$name.tar.xz" -C "$dest"
root=$(cd "$dest/$name" && pwd)
echo "-DWASMTIME_INCLUDE_DIR=$root/include -DWASMTIME_LIBRARY=$root/lib/libwasmtime.a"
