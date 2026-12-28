#!/bin/sh
# Build TarboEdit on Debian-based systems, installing only missing build dependencies.
set -e

set --
for package in build-essential cmake pkg-config libgtksourceview-4-dev libfontconfig-dev libhunspell-dev libarchive-dev; do
    if [ "$(dpkg-query -W -f='${db:Status-Status}' "$package" 2>/dev/null)" != installed ]; then
        set -- "$@" "$package"
    fi
done

if [ "$#" -gt 0 ]; then
    sudo apt install "$@"
fi

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
# Rebuild all targets to avoid stale objects and embedded resources.
cmake --build build --clean-first
