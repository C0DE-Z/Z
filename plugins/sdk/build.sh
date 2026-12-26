#!/usr/bin/env bash
# build a Z plugin: bash build.sh my_effect.cpp [my_effect.wasm]
# needs clang with the wasm32 target and wasm-ld (lld). CXX picks another clang
set -euo pipefail

if [[ $# -lt 1 ]]; then
    echo "usage: $0 source.cpp [output.wasm]" >&2
    exit 2
fi
source="$1"
output="${2:-${source%.*}.wasm}"
sdk="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

"${CXX:-clang++}" --target=wasm32 -O2 -std=c++20 -nostdlib -ffreestanding \
    -fno-exceptions -fno-rtti -fno-threadsafe-statics -mbulk-memory \
    -Wl,--no-entry -Wl,--strip-all -Wl,-z,stack-size=1048576 \
    -I "$sdk" "$source" -o "$output"
echo "built $output"
