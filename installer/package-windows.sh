#!/usr/bin/env bash
set -euo pipefail

fail() {
    echo "package-windows: $*" >&2
    exit 1
}

if [[ $# -ne 2 ]]; then
    echo "Usage: package-windows.sh <z.exe> <empty output directory>" >&2
    exit 1
fi

# work from the script location so the callers cwd doesnt matter
repo=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)

exe=$(cygpath -u "$1")
out=$(cygpath -u "$2")
if [[ ! -f "$exe" || ! -d "$out" || -n "$(ls -A "$out")" ]]; then
    fail "expected an existing executable and an empty output directory"
fi
exe=$(cd "$(dirname "$exe")" && pwd)/$(basename "$exe")
out=$(cd "$out" && pwd)

# outside an msys2 shell the prefix comes from wherever windeployqt6 lives
prefix="${MINGW_PREFIX:-}"
if [[ -z "$prefix" ]]; then
    deploy_tool=$(command -v windeployqt6.exe || true)
    [[ -n "$deploy_tool" ]] && prefix=$(dirname "$(dirname "$deploy_tool")")
fi
if [[ -z "$prefix" || ! -d "$prefix/bin" ]]; then
    fail "could not find the MSYS2 environment. Run from an MSYS2 shell or put its bin folder on PATH"
fi
echo "Packaging with MSYS2 environment: $prefix"

# check the whole payload up front so a missing piece fails before anything is staged
command -v windeployqt6.exe > /dev/null || fail "windeployqt6.exe is not on PATH"
[[ -f "$prefix/bin/ffmpeg.exe" ]] || fail "ffmpeg.exe is missing from $prefix/bin"
[[ -f "$repo/LICENSE" ]] || fail "LICENSE is missing from $repo"
[[ -d "$repo/plugins" ]] || fail "the shader library is missing from $repo/plugins"
shaders=$(find "$repo/plugins" -type f -name '*.frag' | wc -l)
(( shaders > 0 )) || fail "no shaders found under $repo/plugins"
modules=$(find "$repo/plugins" -type f -name '*.wasm' | wc -l)

cp "$exe" "$out/z.exe"
runtime_dir=$(dirname "$exe")
if [[ -f "$runtime_dir/onnxruntime.dll" ]]; then
    for library in onnxruntime onnxruntime_providers_shared DirectML; do
        [[ -f "$runtime_dir/$library.dll" ]] || fail "$library.dll is missing next to $exe"
        cp "$runtime_dir/$library.dll" "$out/"
    done
    [[ -d "$runtime_dir/directml-licenses" ]] || fail "directml-licenses is missing next to $exe"
    cp -r "$runtime_dir/directml-licenses" "$out/"
fi
cp "$prefix/bin/ffmpeg.exe" "$out/"
cp -r "$repo/plugins" "$out/"
cp "$repo/LICENSE" "$out/LICENSE.txt"

windeployqt6.exe --no-translations --no-system-d3d-compiler --dir "$out" "$out/z.exe"

# ldd walks transitive dependencies so check the exes and every deployed qt plugin
export PATH="$out:$PATH"
bundled=0
while IFS= read -r -d '' binary; do
    echo "Checking dependencies: $binary"
    deps=$(ldd "$binary")
    if grep -qi 'not found' <<< "$deps"; then
        echo "$deps" >&2
        fail "unresolved dependencies in $binary"
    fi
    while IFS= read -r dep; do
        [[ -z "$dep" ]] && continue
        target="$out/$(basename "$dep")"
        if [[ ! -e "$target" ]]; then
            cp "$dep" "$target"
            bundled=$((bundled + 1))
        fi
    done < <(awk -v bin="$prefix/bin/" 'index($3, bin) == 1 { print $3 }' <<< "$deps")
done < <(find "$out" -type f \( -iname '*.exe' -o -iname '*.dll' \) -print0)

# ship the license of every msys2 package a staged binary came from
origins=()
while IFS= read -r -d '' binary; do
    origin="$prefix/bin/$(basename "$binary")"
    [[ -f "$origin" ]] && origins+=("$origin")
done < <(find "$out" -maxdepth 1 -type f \( -iname '*.exe' -o -iname '*.dll' \) -print0)
if command -v pacman > /dev/null && (( ${#origins[@]} > 0 )); then
    mapfile -t packages < <(pacman -Qqo "${origins[@]}" | sort -u)
    # with no names pacman would list every installed package
    (( ${#packages[@]} > 0 )) || fail "pacman does not know where the bundled libraries came from"
    # ask pacman which files are license texts since the folder isnt always named after the package
    licensed=" "
    while read -r package path; do
        [[ -f "$path" ]] || continue
        relative=${path#"$prefix/share/licenses/"}
        mkdir -p "$out/licenses/$(dirname "$relative")"
        cp "$path" "$out/licenses/$relative"
        licensed+="$package "
    done < <(pacman -Ql "${packages[@]}" | grep -F " $prefix/share/licenses/" || true)
    for package in "${packages[@]}"; do
        [[ "$licensed" == *" $package "* ]] || echo "No license text installed for $package"
    done
else
    echo "pacman is not available; third-party license texts were not collected" >&2
fi

# nothing the app needs at runtime is allowed to go missing quietly
for item in z.exe ffmpeg.exe LICENSE.txt platforms/qwindows.dll; do
    [[ -f "$out/$item" ]] || fail "the staged package is missing $item"
done
staged=$(find "$out/plugins" -type f -name '*.frag' | wc -l)
(( staged == shaders )) || fail "staged $staged of $shaders shaders"
staged_modules=$(find "$out/plugins" -type f -name '*.wasm' | wc -l)
(( staged_modules == modules )) || fail "staged $staged_modules of $modules sandboxed plugins"

echo "Windows package staged in $out ($staged shaders, $staged_modules sandboxed plugins, $bundled bundled libraries)"
