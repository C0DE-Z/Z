#!/usr/bin/env bash
set -euo pipefail

if [[ $# -ne 2 ]]; then
    echo "Usage: package-windows.sh <z.exe> <empty output directory>" >&2
    exit 1
fi

exe=$(cygpath -u "$1")
out=$(cygpath -u "$2")
if [[ ! -f "$exe" || ! -d "$out" || -n "$(ls -A "$out")" ]]; then
    echo "Expected an existing executable and an empty output directory." >&2
    exit 1
fi
out=$(cd "$out" && pwd)

cp "$exe" "$out/z.exe"
cp /mingw64/bin/ffmpeg.exe "$out/"
cp -r plugins docs "$out/"

windeployqt6.exe --no-translations --no-system-d3d-compiler --dir "$out" "$out/z.exe"
test -f "$out/platforms/qwindows.dll"

# ldd resolves transitive dependencies; inspect executables and every deployed Qt plugin.
export PATH="$out:$PATH"
while IFS= read -r -d '' binary; do
    echo "Checking dependencies: $binary"
    deps=$(ldd "$binary")
    if grep -qi 'not found' <<< "$deps"; then
        echo "$deps" >&2
        exit 1
    fi
    while IFS= read -r dep; do
        [[ -z "$dep" ]] && continue
        cp -n "$dep" "$out/"
    done < <(awk '$3 ~ /^\/mingw64\/bin\// { print $3 }' <<< "$deps")
done < <(find "$out" -type f \( -iname '*.exe' -o -iname '*.dll' \) -print0)

echo "Windows package staged in $out"
