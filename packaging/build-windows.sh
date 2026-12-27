#!/usr/bin/env bash
# Build and stage the Windows executable, its runtime DLLs, and GTK data under MSYS2 UCRT64.
set -euo pipefail

root="$1"
prefix=/ucrt64
build="$root/out/build/windows-package"
stage="$root/out/windows-stage"
export PATH="$prefix/bin:/usr/bin:$PATH"

packages=(
    mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,pkgconf,gtksourceview4,librsvg,adwaita-icon-theme,hunspell,libarchive}
)
missing=()
for package in "${packages[@]}"; do
    if ! pacman -Qq -- "$package" >/dev/null 2>&1; then
        missing+=("$package")
    fi
done
if ((${#missing[@]})); then
    printf 'Missing UCRT64 package: %s\n' "${missing[@]}" >&2
    if ! pacman -S --needed --noconfirm -- "${missing[@]}"; then
        echo 'Could not install missing UCRT64 packages. If MSYS2 reports outdated package databases, run pacman -Syu in an MSYS2 terminal, then retry.' >&2
        exit 1
    fi
fi

for tool in cmake ninja gcc pkg-config objdump glib-compile-schemas glib-compile-resources; do
    command -v "$tool" >/dev/null || { echo "Missing UCRT64 tool: $tool" >&2; exit 1; }
done
if [[ "$(gcc -dumpmachine)" != x86_64-w64-mingw32 ]]; then
    echo 'Use the MSYS2 UCRT64 compiler.' >&2
    exit 1
fi

# Pin pkg-config to UCRT64 even if the calling environment sets another prefix.
native_prefix="$(cygpath -m "$prefix")"
export PKG_CONFIG_LIBDIR="$native_prefix/lib/pkgconfig;$native_prefix/share/pkgconfig"
unset PKG_CONFIG_PATH
pkg_config="$prefix/bin/pkg-config.exe"
if ! "$pkg_config" --print-errors --exists 'gtksourceview-4 >= 4.0'; then
    echo 'UCRT64 GtkSourceView metadata is unavailable. If the package is installed, reinstall mingw-w64-ucrt-x86_64-gtksourceview4 in MSYS2 UCRT64.' >&2
    exit 1
fi

cmake -S "$root" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_WIN32_EXECUTABLE=ON \
    "-DPKG_CONFIG_EXECUTABLE=$native_prefix/bin/pkg-config.exe"
cmake --build "$build" --clean-first
new_stage="$(mktemp -d "$root/out/windows-stage.XXXXXXXX")"
trap 'rm -rf -- "$new_stage"' EXIT
cmake --install "$build" --strip --prefix "$(cygpath -m "$new_stage")"

bin="$new_stage/bin"
share="$new_stage/share"
pixbuf='gdk-pixbuf-2.0/2.10.0/loaders'
mkdir -p "$new_stage/lib/$pixbuf" "$share/glib-2.0/schemas" "$share/icons" "$share/doc/runtime-notices"
cp -a "$prefix/share/gtksourceview-4" "$share/"
cp -a "$prefix/share/icons/Adwaita" "$prefix/share/icons/hicolor" "$share/icons/"
cp "$prefix"/share/glib-2.0/schemas/org.gtk.*.gschema.xml "$share/glib-2.0/schemas/"
glib-compile-schemas --strict "$share/glib-2.0/schemas"
cp "$prefix/bin/gdk-pixbuf-query-loaders.exe" "$bin/"
cp "$prefix/lib/$pixbuf/"*.dll "$new_stage/lib/$pixbuf/"

# Include the transitive PE imports of the editor, the pixbuf loaders and their registrar.
pending=("$bin/tarboedit.exe" "$bin/gdk-pixbuf-query-loaders.exe" "$new_stage/lib/$pixbuf/"*.dll)
windows_dir="${SYSTEMROOT:-${SystemRoot:-C:\Windows}}"
system32="$(cygpath -u "$windows_dir")/System32"
declare -A included=()
for (( i=0; i<${#pending[@]}; i++ )); do
    imports="$(objdump -p "${pending[i]}" | awk '/DLL Name:/ {print $3}')"
    for dll in $imports; do
        key="${dll,,}"
        if [[ -n "${included[$key]:-}" ]]; then continue; fi
        included[$key]=1
        if [[ -f "$prefix/bin/$dll" ]]; then
            cp "$prefix/bin/$dll" "$bin/"
            pending+=("$bin/$dll")
            owner="$(pacman -Qoq "$prefix/bin/$dll")"
            licenses="$prefix/share/licenses/${owner#mingw-w64-ucrt-x86_64-}"
            if [[ -d "$licenses" ]]; then
                cp -a "$licenses" "$share/doc/runtime-notices/"
            fi
        elif [[ "$key" != api-ms-win-* && "$key" != ext-ms-win-* && ! -f "$system32/$dll" ]]; then
            echo "Unresolved DLL import: $dll (from ${pending[i]})" >&2
            exit 1
        fi
    done
done

rm -rf -- "$stage"
mv -- "$new_stage" "$stage"
