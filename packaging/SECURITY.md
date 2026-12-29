# Release security checks (maintainer reference)

## Normal builds

Executable hardening is enabled by default for the supported GCC/Clang Linux
and UCRT64 Windows builds. Linux release builds use strong stack protection,
PIE, full RELRO, a non-executable stack and fortified libc calls (level 2
unless a stronger setting was supplied). Windows uses strong stack protection,
ASLR, DEP/NX and high-entropy ASLR on 64-bit builds.

The installer scripts inspect TarboEdit's executable before packaging it.
They verify the ELF or PE properties; they do not certify third-party
libraries or the Inno Setup/AppImage container stub. Linux additionally checks
for the stack-protector runtime reference. Fortify is enabled at compile time;
an optimised binary need not contain a particular fortified symbol.

A developer-only opt-out is available with `-DTARBOEDIT_HARDENING=OFF`.
Official packaging should leave it enabled.

Each installer in `installers/` gets:
* `<installer>.sha256`: SHA-256 digest of the completed installer.
* `<installer>.dependencies.tsv`: binary runtime inventory, including the
  exact hashes of bundled binaries, originating package versions when available,
  and a distinct scope for build-host or Windows-provided dependencies.
* Debian additionally gets `<installer>.depends.txt`: declared package
  dependencies. The exact host-linked versions are observations on the build
  machine, not requirements installed on every end user's system.

Unknown package metadata is explicitly labelled, not guessed. The inventory
is for binary runtime dependencies, not every resource or build-time tool.
The Windows and AppImage binary inventories are also included in their payloads.
The AppImage sidecar additionally records the original runtime input.

Verify a Linux checksum from the installer directory with
`sha256sum -c <installer>.sha256`. On Windows compare the digest shown by
`Get-FileHash -Algorithm SHA256 -LiteralPath <installer>` with its sidecar.
Publish checksums via a trusted release channel. If you sign or otherwise modify an installer after building it,
regenerate its checksum. Checksums are not signatures;
code signing and private signing keys are not configured by these scripts.

If overriding the default pinned AppImage tools with `APPIMAGETOOL` or
`APPIMAGE_RUNTIME`, also supply the trusted SHA-256 values using
`APPIMAGETOOL_SHA256` and `APPIMAGE_RUNTIME_SHA256`, respectively.

## Optional dependency scan

Install Syft and Grype independently and put them on PATH. They are **not**
automatically installed by TarboEdit. Execute on Linux:

```bash
TARBOEDIT_SECURITY_SCAN=1 ./build_Installers.sh
```

On Windows:

```powershell
.\build_Windows.ps1 -ScanDependencies
```

The tools generate a CycloneDX JSON SBOM from the unpacked Debian payload or
staged AppImage/Windows payload, and a Grype JSON vulnerability report beside
the installer. A scanner error or high/critical finding causes a nonzero build
exit. Review the report before publishing: the local installer can still exist
when scanning fails. The inventory is independent of automated component
detection; compare it against the SBOM to identify missing components.

A clean scanner report is **not** a security guarantee. Scanners can miss
stripped binaries or components without metadata, embedded code, and operating
system packages not shipped in the payload. Compare the recorded versions
against the relevant distribution's security advisories, including backports.
The scan may need network access to refresh Grype's vulnerability database.
Normal builds neither run the scanners nor require their databases.

Normal builds remove stale scan sidecars for the newly rebuilt installer so
they cannot be mistaken for fresh results.
