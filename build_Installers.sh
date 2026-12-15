#!/usr/bin/env bash
# Build the Linux release once and stage the requested Debian package and/or AppImage.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
build="$root/out/build/linux-package"
output="$root/installers"
mode=both
case "${1:-}" in
    --deb-only) mode=deb; shift ;;
    --appimage-only) mode=appimage; shift ;;
    -h|--help)
        echo 'Usage: ./build_Installers.sh [--deb-only|--appimage-only] [-- CMake options]'
        exit 0 ;;
esac
if (($#)); then
    if [[ "$1" != -- ]]; then echo "Unknown option: $1" >&2; exit 2; fi
    shift
fi

mkdir -p "$output"
cmake -S "$root" -B "$build" -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr "$@"
cmake --build "$build" --clean-first --parallel "${JOBS:-2}"
version="$(cat "$build/package-version.txt")"

if [[ "$mode" != appimage ]]; then
    deb_dir="$build/deb"
    dpkg_arch="$(dpkg --print-architecture)"
    cpack --config "$build/CPackConfig.cmake" -G DEB -B "$deb_dir"
    mv -- "$deb_dir/tarboedit_${version}_${dpkg_arch}.deb" "$output/"
    printf 'Created %s/tarboedit_%s_%s.deb\n' "$output" "$version" "$dpkg_arch"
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
    work="$(mktemp -d "$root/out/appimage.XXXXXXXX")"
    trap 'rm -rf -- "$work"' EXIT
    appdir="$work/TarboEdit.AppDir"
    DESTDIR="$appdir" cmake --install "$build" --strip --prefix /usr
    bash "$root/packaging/appimage.sh" "$appdir"
    image="$output/TarboEdit-$version-$arch.AppImage"
    mkdir -p "$work/tmp"
    TMPDIR="$work/tmp" ARCH="$arch" APPIMAGE_EXTRACT_AND_RUN=1 "$tool"         --runtime-file "$runtime" "$appdir" "$work/TarboEdit.AppImage"
    mv -- "$work/TarboEdit.AppImage" "$image"
    chmod +x "$image"
    printf 'Created %s\n' "$image"
fi
