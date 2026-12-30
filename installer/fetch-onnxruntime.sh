#!/usr/bin/env bash
# fetch the pinned onnx runtime for linux and macos builds, the depth models run on it.
# windows gets its own from cmake/DirectML.cmake. prints the cmake arguments
set -euo pipefail

case "$(uname -s)-$(uname -m)" in
    Linux-x86_64) version=1.24.4; target=linux-x64; sha=3a211fbea252c1e66290658f1b735b772056149f28321e71c308942cdb54b747 ;;
    Linux-aarch64) version=1.24.4; target=linux-aarch64; sha=866109a9248d057671a039b9d725be4bd86888e3754140e6701ec621be9d4d7e ;;
    Darwin-arm64) version=1.24.4; target=osx-arm64; sha=93787795f47e1eee369182e43ed51b9e5da0878ab0346aecf4258979b8bba989 ;;
    # the last one there is for intel macs
    Darwin-x86_64) version=1.23.2; target=osx-x86_64; sha=d10359e16347b57d9959f7e80a225a5b4a66ed7d7e007274a15cae86836485a6 ;;
    *) echo "fetch-onnxruntime: no pinned build for $(uname -s) $(uname -m)" >&2; exit 1 ;;
esac

dest=${1:?usage: fetch-onnxruntime.sh <folder>}
name=onnxruntime-$target-$version
mkdir -p "$dest"
curl -fsSL --retry 3 -o "$dest/$name.tgz" \
    "https://github.com/microsoft/onnxruntime/releases/download/v$version/$name.tgz"
if command -v sha256sum > /dev/null; then
    echo "$sha  $dest/$name.tgz" | sha256sum -c - >&2
else
    echo "$sha  $dest/$name.tgz" | shasum -a 256 -c - >&2
fi
tar -xzf "$dest/$name.tgz" -C "$dest"
root=$(cd "$dest/$name" && pwd)
echo "-DZ_ONNXRUNTIME_ROOT=$root"
