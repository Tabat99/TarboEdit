#!/usr/bin/env bash
# Populate the staged AppDir with host-compatible runtime libraries, loaders, and notices.
# Assemble the AppDir from a staged CMake installation.
set -euo pipefail
shopt -s nullglob
export LC_ALL=C
# Resolve dependencies using the host defaults, not build-time loader overrides.
unset LD_LIBRARY_PATH LD_PRELOAD LD_AUDIT

appdir="$1"
packaging="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$packaging/release-metadata.sh"
version="${2:-unknown}"
usr="$appdir/usr"
share="$usr/share"
lib="$usr/lib"
data="${TARBOEDIT_SYSTEM_DATA:-/usr/share}"
notices="$share/doc/tarboedit/runtime-notices"
mkdir -p "$lib/pixbuf-loaders" "$notices"

# Read ELF class, byte order, and machine so staged loaders match the application.
elf_target() {
    local header
    header="$(readelf -hW -- "$1")" || return
    printf '%s\n' "$header" | awk -F: '
        $1 ~ /^[[:space:]]*(Class|Data|Machine)$/ {
            sub(/^[[:space:]]+/, "", $2); print $2; count++
        }
        END { if (count != 3) exit 1 }
    '
}

declare -A libraries=() host_libraries=() loader_sources=()
# Collect resolved shared libraries, excluding the host loader and C runtime.
collect_dependencies() {
    local binary="$1" line output name path
    local host='^(ld-linux.*|lib(c|m|pthread|dl|rt|resolv|util|anl|nss_[^.]*)\.so\.[0-9]+)$'
    local resolved='^[[:space:]]*([^[:space:]]+)[[:space:]]+=>[[:space:]]+(/.*[^[:space:]])[[:space:]]+\(0x[[:xdigit:]]+\)$'

    output="$(env -u LD_LIBRARY_PATH -u LD_PRELOAD -u LD_AUDIT ldd -- "$binary")"
    while IFS= read -r line; do
        if [[ "$line" == *'=> not found'* ]]; then
            printf '%s has an unresolved dependency: %s\n' "$binary" "$line" >&2
            return 1
        fi
        if [[ "$line" =~ $resolved ]]; then
            name="${BASH_REMATCH[1]}"
            path="${BASH_REMATCH[2]}"
            if [[ ! "$name" =~ $host ]]; then
                libraries["$name"]="$path"
            else
                host_libraries["$name"]="$path"
            fi
        fi
    done <<< "$output"
}

# Stage the first matching native image loader and add a relocatable cache entry.
install_pixbuf_loader() {
    local format="$1" cache entry path relative
    shift
    local loader='^"([^"]*/libpixbufloader[_-]'${format}'\.so)"$'
    for cache in "$@"; do
        entry="$(awk -v RS='' -v format="$format" -F '\n' '
            $1 ~ ("^\".*[/]libpixbufloader[_-]" format "[.]so\"$") {print; exit}
        ' "$cache")"
        [[ "${entry%%$'\n'*}" =~ $loader ]] || continue
        path="${BASH_REMATCH[1]}"
        [[ -f "$path" && "$(elf_target "$path" 2>/dev/null)" == "$target" ]] || continue

        relative="usr/lib/pixbuf-loaders/${path##*/}"
        cp -L -- "$path" "$appdir/$relative"
        loader_sources["$relative"]="$path"
        printf '"@APPDIR@/%s"\n%s\n\n' "$relative" "${entry#*$'\n'}" >> "$lib/pixbuf-loaders.cache"
        collect_dependencies "$path"
        return
    done
    printf 'No %s loader matches the TarboEdit executable. Check native librsvg and GdkPixbuf packages and refresh the loader cache.\n' "$format" >&2
    return 1
}

# Locate Debian package copyright notices for a bundled library.
copy_notices() {
    local name="$1" path="$2" owners owner package doc stem version major
    local found=0
    local -a packages
    owners="$(dpkg-query -S -- "$path" "$(realpath -- "$path")" 2>/dev/null || true)"
    while IFS= read -r owner; do
        [[ "$owner" == *': /'* ]] || continue
        IFS=', ' read -ra packages <<< "${owner%%: /*}"
        for package in "${packages[@]}"; do
            package="${package%%:*}"
            doc="/usr/share/doc/$package/copyright"
            if [[ -f "$doc" ]]; then
                cp -L -- "$doc" "$notices/$package.copyright"
                found=1
            fi
        done
    done <<< "$owners"

    if ((!found)); then
        # Some minimal build systems do not retain the dpkg database.
        stem="${name%%.so*}"
        stem="${stem,,}"
        stem="${stem//_/-}"
        version="${name#*.so.}"
        major="${version%%.*}"
        for doc in "/usr/share/doc/$stem"*/copyright "/usr/share/doc/$stem-$major"*/copyright; do
            package="${doc%/copyright}"
            cp -L -- "$doc" "$notices/${package##*/}.copyright"
        done
    fi
}

executable="$usr/bin/tarboedit"
target="$(elf_target "$executable")"
collect_dependencies "$executable"
pixbuf="${libraries[libgdk_pixbuf-2.0.so.0]:-}"
if [[ -z "$pixbuf" ]]; then
    echo 'Could not find the GdkPixbuf library linked to TarboEdit.' >&2
    exit 1
fi
pixbuf_dir="$(dirname "$(realpath -- "$pixbuf")")"
# Look at the linked library's cache first, then check other multiarch caches.
caches=("$pixbuf_dir"/gdk-pixbuf-2.0/*/loaders.cache /usr/lib/*/gdk-pixbuf-2.0/*/loaders.cache)
: > "$lib/pixbuf-loaders.cache"
install_pixbuf_loader svg "${caches[@]}"

for name in "${!libraries[@]}"; do
    path="${libraries[$name]}"
    if [[ "$(elf_target "$path")" != "$target" ]]; then
        printf 'Library %s does not match the TarboEdit executable: %s\n' "$name" "$path" >&2
        exit 1
    fi
    cp -L -- "$path" "$lib/$name"
    copy_notices "$name" "$path"
done

cp -aL -- "$data/gtksourceview-4" "$share/"
for theme in Adwaita hicolor; do
    mkdir -p "$share/icons/$theme"
    cp -aL -- "$data/icons/$theme/." "$share/icons/$theme/"
done
schemas="$share/glib-2.0/schemas"
mkdir -p "$schemas"
cp -L -- "$data"/glib-2.0/schemas/org.gtk.*.gschema.xml "$schemas/"
glib-compile-schemas --strict "$schemas"

for package in adwaita-icon-theme hicolor-icon-theme libgtk-3-common libgtksourceview-4-common; do
    if [[ -f "$data/doc/$package/copyright" ]]; then
        cp -L -- "$data/doc/$package/copyright" "$notices/$package.copyright"
    fi
done
install -m 755 -- "$packaging/AppRun" "$appdir/AppRun"
cp -- "$share/applications/org.tarboedit.TarboEdit.desktop" "$appdir/"
cp -- "$packaging/tarboedit.svg" "$appdir/"
ln -s tarboedit.svg "$appdir/.DirIcon"

# Exact binary inventory; distinguish bundled bytes from build-host libraries
# intentionally supplied by the target Linux system.
inventory="$share/doc/tarboedit/runtime-dependencies.tsv"
{
    inventory_header
    inventory_file bundled usr/bin/tarboedit "$executable" TarboEdit "$version"
    for name in "${!libraries[@]}"; do
        debian_inventory_file bundled "usr/lib/$name" "$lib/$name" "${libraries[$name]}"
    done
    for relative in "${!loader_sources[@]}"; do
        debian_inventory_file bundled "$relative" "$appdir/$relative" "${loader_sources[$relative]}"
    done
    for name in "${!host_libraries[@]}"; do
        path="${host_libraries[$name]}"
        debian_inventory_file host-linked "$name" "$path" "$path"
    done
} > "$inventory"
