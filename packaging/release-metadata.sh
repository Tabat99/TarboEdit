# Sourced by the Linux and MSYS2 release scripts.
# File hashes identify exact shipped bytes, while package data comes from
# the package manager on the build host (unknown if not owned by a package).
release_checksum() {
    local artifact="$1" folder name
    folder="$(dirname -- "$artifact")"
    name="$(basename -- "$artifact")"
    (cd "$folder" && sha256sum -- "$name" > "$name.sha256")
}

inventory_header() {
    printf 'scope\tpath\tpackage\tversion\tsha256\n'
}

inventory_file() {
    local scope="$1" relative="$2" file="$3" package="$4" version="$5" digest
    digest="$(sha256sum < "$file")"
    printf '%s\t%s\t%s\t%s\t%s\n' "$scope" "$relative" "$package" "$version" "${digest%% *}"
}

# Resolve usrmerge aliases and multiarch package names without guessing a version.
debian_owner() {
    local source="$1" canonical candidate owners line package info
    canonical="$(realpath -- "$source")"
    local -a paths=("$source" "$canonical")
    for candidate in "$source" "$canonical"; do
        case "$candidate" in
            /usr/lib/*|/usr/lib64/*|/usr/bin/*) paths+=("${candidate#/usr}") ;;
            /lib/*|/lib64/*|/bin/*) paths+=("/usr$candidate") ;;
        esac
    done
    owners="$(dpkg-query -S -- "${paths[@]}" 2>/dev/null || true)"
    while IFS= read -r line; do
        [[ "$line" == *': /'* ]] || continue
        package="${line%%: /*}"
        # Skip diversions and multi-owner descriptions rather than invent an owner.
        [[ "$package" =~ ^[a-zA-Z0-9.+-]+(:[a-zA-Z0-9_-]+)?$ ]] || continue
        info="$(dpkg-query -W -f='${binary:Package}\t${Version}' "$package" 2>/dev/null || true)"
        if [[ "$info" == *$'\t'* ]]; then
            printf '%s\n' "$info"
            return
        fi
    done <<< "$owners"
    printf 'unknown\tunknown\n'
}

debian_inventory_file() {
    local scope="$1" relative="$2" file="$3" source="$4" package version
    IFS=$'\t' read -r package version <<< "$(debian_owner "$source")"
    inventory_file "$scope" "$relative" "$file" "$package" "$version"
}

require_scan_tools() {
    [[ "${TARBOEDIT_SECURITY_SCAN:-0}" == 1 ]] || return 0
    command -v syft >/dev/null && command -v grype >/dev/null ||
        { echo 'Security scan requested: install Syft and Grype and put them on PATH.' >&2; return 1; }
}

# Scanner is deliberately opt-in; do not install tools or alter package caches.
scan_staged_runtime() {
    local stage="$1" prefix="$2"
    [[ "${TARBOEDIT_SECURITY_SCAN:-0}" == 1 ]] || return 0
    require_scan_tools || return 1
    syft scan "dir:$stage" -o "cyclonedx-json=$prefix.sbom.cdx.json" || return 1
    test -s "$prefix.sbom.cdx.json" || return 1
    # Always retain the findings when Grype returns a nonzero severity result.
    if ! grype "sbom:$prefix.sbom.cdx.json" -o json --fail-on high > "$prefix.vulnerabilities.json"; then
        echo "Dependency scan failed or found high/critical vulnerabilities. Review $prefix.vulnerabilities.json before distributing the installer." >&2
        return 1
    fi
}
