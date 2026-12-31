#!/usr/bin/env bash
# Linux-only fixture tests; no network, real scanner or GUI needed.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source "$root/packaging/release-metadata.sh"
cc="${1:-cc}"
work="$(mktemp -d)"
trap 'rm -rf -- "$work"' EXIT
mkdir "$work/tools"
cat > "$work/probe.c" <<'C'
#include <stdio.h>
int main(int argc, char **argv) {
    char buffer[64];
    if (argc != 2) return 1;
    snprintf(buffer, sizeof buffer, "%s", argv[1]);
    puts(buffer);
    return 0;
}
C
"$cc" -O2 -fstack-protector-strong -fPIE -pie -Wl,-z,relro,-z,now,-z,noexecstack "$work/probe.c" -o "$work/good"
bash "$root/packaging/verify-hardening.sh" linux "$work/good"
"$cc" -O2 -fno-stack-protector -fno-pie -no-pie -Wl,-z,norelro,-z,lazy,-z,execstack "$work/probe.c" -o "$work/bad"
if bash "$root/packaging/verify-hardening.sh" linux "$work/bad"; then
    echo 'Unhardened fixture unexpectedly passed' >&2
    exit 1
fi
release_checksum "$work/good"
(cd "$work" && sha256sum -c good.sha256)
inventory_file bundled good "$work/good" fixture 1 > "$work/inventory"
grep -Fq "$(sha256sum < "$work/good" | cut -d' ' -f1)" "$work/inventory"

# Use deliberately fake tools to test exit handling only, not CVE detection.
cat > "$work/tools/syft" <<'MOCK'
#!/usr/bin/env bash
set -eu
[[ "$1" == scan && "$2" == dir:* && "$3" == -o ]]
printf '{"test":true}\n' > "${4#cyclonedx-json=}"
MOCK
cat > "$work/tools/grype" <<'MOCK'
#!/usr/bin/env bash
set -eu
[[ "$1" == sbom:* && "$2" == -o && "$3" == json && "$4" == --fail-on && "$5" == high ]]
printf '{"test":true}\n'
exit "${TEST_SCAN_STATUS:-0}"
MOCK
cat > "$work/tools/dpkg-query" <<'MOCK'
#!/usr/bin/env bash
case "$1" in
    -S) printf 'example:amd64: /usr/lib/example.so\n' ;;
    -W) printf 'example:amd64\t1.2-3\n' ;;
    *) exit 1 ;;
esac
MOCK
chmod +x "$work/tools/"*
export PATH="$work/tools:$PATH"
[[ "$(debian_owner "$work/good")" == $'example:amd64\t1.2-3' ]]
TARBOEDIT_SECURITY_SCAN=0 scan_staged_runtime "$work" "$work/disabled"
[[ ! -e "$work/disabled.sbom.cdx.json" ]]
TARBOEDIT_SECURITY_SCAN=1 scan_staged_runtime "$work" "$work/enabled"
[[ -s "$work/enabled.sbom.cdx.json" && -s "$work/enabled.vulnerabilities.json" ]]
if TARBOEDIT_SECURITY_SCAN=1 TEST_SCAN_STATUS=2 scan_staged_runtime "$work" "$work/failed"; then
    echo 'Nonzero scanner status unexpectedly passed' >&2
    exit 1
fi
[[ -s "$work/failed.vulnerabilities.json" ]]
echo 'Release verification, checksums, inventory and scanner control-flow tests passed.'
