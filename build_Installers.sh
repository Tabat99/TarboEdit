#!/usr/bin/env bash
# Build the Linux release once and stage the requested Debian package and/or AppImage.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
build="$root/out/build/linux-package"
output="$root/installers"
source "$root/packaging/release-metadata.sh"
mode=both
case "${1:-}" in
    --deb-only) mode=deb; shift ;;
    --appimage-only) mode=appimage; shift ;;
    -h|--help)
        echo 'Usage: ./build_Installers.sh [--deb-only|--appimage-only] [-- CMake options]'
        echo 'Set TARBOEDIT_SECURITY_SCAN=1 to additionally generate a Syft SBOM and scan with Grype.'
        exit 0 ;;
esac
if (($#)); then
    if [[ "$1" != -- ]]; then echo "Unknown option: $1" >&2; exit 2; fi
    shift
fi

require_scan_tools
mkdir -p "$output"
cmake -S "$root" -B "$build" -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr "$@"
cmake --build "$build" --clean-first --parallel "${JOBS:-2}"
version="$(cat "$build/package-version.txt")"
bash "$root/packaging/verify-hardening.sh" linux "$build/tarboedit"

if [[ "$mode" != appimage ]]; then
    deb_dir="$build/deb"
    dpkg_arch="$(dpkg --print-architecture)"
    cpack --config "$build/CPackConfig.cmake" -G DEB -B "$deb_dir"
    deb="$output/tarboedit_${version}_${dpkg_arch}.deb"
    mv -- "$deb_dir/tarboedit_${version}_${dpkg_arch}.deb" "$deb"
    release_checksum "$deb"
    # DEBs ship the editor, not the system libraries. Record the declared
    # dependencies and exact linked versions on this build host separately.
    (
        unpacked="$(mktemp -d "$root/out/deb-audit.XXXXXXXX")"
        trap 'rm -rf -- "$unpacked"' EXIT
        dpkg-deb -x "$deb" "$unpacked"
        dpkg-deb -f "$deb" Depends > "$deb.depends.txt"
        binary="$unpacked/usr/bin/tarboedit"
        bash "$root/packaging/verify-hardening.sh" linux "$binary"
        {
            inventory_header
            inventory_file bundled usr/bin/tarboedit "$binary" TarboEdit "$version"
            deps="$(env -u LD_LIBRARY_PATH -u LD_PRELOAD -u LD_AUDIT ldd -- "$binary")"
            while IFS= read -r line; do
                if [[ "$line" == *'=> not found'* ]]; then
                    echo "Unresolved Debian dependency: $line" >&2; exit 1
                fi
                if [[ "$line" =~ ^[[:space:]]*([^[:space:]]+)[[:space:]]+'=>'[[:space:]]+(/.*[^[:space:]])[[:space:]]+\(0x[[:xdigit:]]+\)$ ]]; then
                    name="${BASH_REMATCH[1]}"
                    path="${BASH_REMATCH[2]}"
                    debian_inventory_file host-linked "$name" "$path" "$path"
                fi
            done <<< "$deps"
        } > "$deb.dependencies.tsv"
        rm -f -- "$deb.sbom.cdx.json" "$deb.vulnerabilities.json"
        scan_staged_runtime "$unpacked" "$deb"
    )
    printf 'Created %s and release metadata\n' "$deb"
fi
if [[ "$mode" != deb ]]; then
    tools="$root/out/tools"
    mkdir -p "$tools"
    case "$(uname -m)" in
        x86_64)
            arch=x86_64
            tool_sha=ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0
            runtime_sha=2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d ;;
        aarch64)
            arch=aarch64
            tool_sha=f0837e7448a0c1e4e650a93bb3e85802546e60654ef287576f46c71c126a9158
            runtime_sha=00cbdfcf917cc6c0ff6d3347d59e0ca1f7f45a6df1a428a0d6d8a78664d87444 ;;
        *) echo "Unsupported AppImage architecture: $(uname -m)" >&2; exit 1 ;;
    esac
    # Verify downloaded and cached tool binaries against their pinned digests.
    download() {
        local path="$1" url="$2" digest="$3" actual
        if [[ ! -f "$path" ]]; then
            curl -fL --retry 2 --max-time 180 "$url" -o "$path.part"
            actual="$(sha256sum < "$path.part")"
            if [[ "${actual%% *}" != "$digest" ]]; then
                rm -f -- "$path.part"
                echo "Checksum mismatch: $url" >&2
                return 1
            fi
            mv -- "$path.part" "$path"
        fi
        actual="$(sha256sum < "$path")"
        [[ "${actual%% *}" == "$digest" ]] || { echo "Checksum mismatch: $path" >&2; return 1; }
    }

    tool="${APPIMAGETOOL:-$tools/appimagetool-1.9.1-$arch.AppImage}"
    runtime="${APPIMAGE_RUNTIME:-$tools/runtime-20251108-$arch}"
    if [[ -z "${APPIMAGETOOL:-}" ]]; then
        download "$tool" "https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-$arch.AppImage" "$tool_sha"
        chmod +x "$tool"
    fi
    if [[ -z "${APPIMAGE_RUNTIME:-}" ]]; then
        download "$runtime" "https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-$arch" "$runtime_sha"
    fi
    # Explicit local overrides remain supported, but require their own pinned digest.
    verify_override() {
        local path="$1" expected="$2" actual
        [[ "$expected" =~ ^[[:xdigit:]]{64}$ ]] ||
            { echo "A SHA-256 digest is required for overridden tool $path." >&2; return 1; }
        actual="$(sha256sum < "$path")"
        [[ "${actual%% *}" == "${expected,,}" ]] ||
            { echo "Checksum mismatch: $path" >&2; return 1; }
    }
    if [[ -n "${APPIMAGETOOL:-}" ]]; then
        verify_override "$tool" "${APPIMAGETOOL_SHA256:-}"
    fi
    if [[ -n "${APPIMAGE_RUNTIME:-}" ]]; then
        verify_override "$runtime" "${APPIMAGE_RUNTIME_SHA256:-}"
    fi
    work="$(mktemp -d "$root/out/appimage.XXXXXXXX")"
    trap 'rm -rf -- "$work"' EXIT
    appdir="$work/TarboEdit.AppDir"
    DESTDIR="$appdir" cmake --install "$build" --strip --prefix /usr
    bash "$root/packaging/appimage.sh" "$appdir" "$version"
    bash "$root/packaging/verify-hardening.sh" linux "$appdir/usr/bin/tarboedit"
    image="$output/TarboEdit-$version-$arch.AppImage"
    mkdir -p "$work/tmp"
    TMPDIR="$work/tmp" ARCH="$arch" APPIMAGE_EXTRACT_AND_RUN=1 "$tool"         --runtime-file "$runtime" "$appdir" "$work/TarboEdit.AppImage"
    mv -- "$work/TarboEdit.AppImage" "$image"
    chmod +x "$image"
    release_checksum "$image"
    cp -- "$appdir/usr/share/doc/tarboedit/runtime-dependencies.tsv" "$image.dependencies.tsv"
    runtime_version=20251108
    if [[ -n "${APPIMAGE_RUNTIME:-}" ]]; then runtime_version=override; fi
    inventory_file build-input AppImage-runtime "$runtime" AppImage-type2-runtime "$runtime_version" >> "$image.dependencies.tsv"
    rm -f -- "$image.sbom.cdx.json" "$image.vulnerabilities.json"
    scan_staged_runtime "$appdir" "$image"
    printf 'Created %s and release metadata\n' "$image"
fi
