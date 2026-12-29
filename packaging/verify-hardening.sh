#!/usr/bin/env bash
# Inspect the actual release executable; refuse to package missing protections.
set -euo pipefail
export LC_ALL=C
platform="$1"
binary="$2"
fail() { printf 'Hardening check failed (%s): %s\n' "$binary" "$*" >&2; exit 1; }
case "$platform" in
    linux)
        header="$(readelf -hW -- "$binary")"
        program="$(readelf -lW -- "$binary")"
        dynamic="$(readelf -dW -- "$binary")"
        symbols="$(readelf --dyn-syms -W -- "$binary")"
        [[ "$header" =~ Type:[[:space:]]+DYN ]] || fail 'not a PIE executable'
        [[ "$dynamic" =~ FLAGS_1.*PIE ]] || fail 'missing PIE dynamic flag'
        [[ "$symbols" =~ __stack_chk_fail ]] || fail 'stack-protector runtime reference missing'
        [[ "$program" =~ GNU_RELRO ]] || fail 'missing RELRO segment'
        [[ "$dynamic" =~ BIND_NOW || "$dynamic" =~ FLAGS_1.*NOW ]] || fail 'missing immediate binding (full RELRO)'
        awk '$1 == "GNU_STACK" {found=1; if ($(NF-1) ~ /E/) bad=1} END {exit (!found || bad)}' <<< "$program" ||
            fail 'missing non-executable stack'
        ;;
    windows)
        pe="$(objdump -p -- "$binary")"
        sections="$(objdump -h -- "$binary")"
        [[ "$pe" =~ DYNAMIC_BASE ]] || fail 'ASLR flag missing'
        [[ "$pe" =~ NX_COMPAT ]] || fail 'DEP/NX flag missing'
        [[ "$pe" =~ HIGH_ENTROPY_VA ]] || fail '64-bit high-entropy ASLR flag missing'
        [[ "$sections" =~ [[:space:]]\.reloc[[:space:]] ]] || fail 'missing relocation section'
        ;;
    *) fail 'unknown platform' ;;
esac
printf 'Verified %s executable hardening: %s\n' "$platform" "$binary"
