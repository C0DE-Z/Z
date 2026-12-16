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

# The MSYS2 environment that built z.exe (e.g. /ucrt64 or /mingw64). An MSYS2
# shell sets MINGW_PREFIX; when called from a batch file (deploy.bat), use the
# environment that provides windeployqt6 on PATH.
prefix="${MINGW_PREFIX:-}"
if [[ -z "$prefix" ]]; then
    deploy_tool=$(command -v windeployqt6.exe || true)
    [[ -n "$deploy_tool" ]] && prefix=$(dirname "$(dirname "$deploy_tool")")
fi
if [[ -z "$prefix" || ! -d "$prefix/bin" ]]; then
    echo "Could not find the MSYS2 environment. Run from an MSYS2 UCRT64 shell, or put its bin folder on PATH." >&2
    exit 1
fi
echo "Packaging with MSYS2 environment: $prefix"

cp "$exe" "$out/z.exe"
runtime_dir=$(dirname "$exe")
if [[ -f "$runtime_dir/onnxruntime.dll" ]]; then
    cp "$runtime_dir"/{onnxruntime,onnxruntime_providers_shared,DirectML}.dll "$out/"
    cp -r "$runtime_dir/directml-licenses" "$out/"
fi
cp "$prefix/bin/ffmpeg.exe" "$out/"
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
    done < <(awk -v bin="$prefix/bin/" 'index($3, bin) == 1 { print $3 }' <<< "$deps")
done < <(find "$out" -type f \( -iname '*.exe' -o -iname '*.dll' \) -print0)

echo "Windows package staged in $out"
