# Locate or install the Windows build tools, stage a UCRT64 build, and compile it with Inno Setup.

param(
    [switch]$InstallDependencies, # Retained for existing invocations. Dependencies are now automatic.
    [string]$MsysRoot = 'C:\msys64',
    [string]$InnoCompiler = $env:INNO_SETUP_COMPILER
)

$ErrorActionPreference = 'Stop'
# Install one exact package from WinGet and surface installer failures.
function Install-WindowsDependency([string]$Id, [string[]]$Extra = @()) {
    $WinGet = Get-Command winget.exe -ErrorAction SilentlyContinue
    if (-not $WinGet) {
        throw "Windows Package Manager (winget) is required to install $Id automatically."
    }
    & $WinGet.Source install --id $Id --exact --source winget --silent --disable-interactivity `
        --accept-source-agreements --accept-package-agreements @Extra
    if ($LASTEXITCODE -ne 0) {
        throw "Could not install $Id with winget (exit $LASTEXITCODE)."
    }
}

# Resolve the Inno compiler from PATH or its standard installation locations.
function Find-InnoCompiler {
    $Command = Get-Command ISCC.exe -ErrorAction SilentlyContinue
    if ($Command) { return $Command.Source }
    $Candidates = @(
        "${env:LOCALAPPDATA}\Programs\Inno Setup 6\ISCC.exe"
        "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe"
        "$env:ProgramFiles\Inno Setup 6\ISCC.exe"
    )
    return $Candidates | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
}

$Bash = Join-Path $MsysRoot 'usr\bin\bash.exe'
if (-not (Test-Path -LiteralPath $Bash -PathType Leaf)) {
    Install-WindowsDependency 'MSYS2.MSYS2' @('--location', $MsysRoot)
    if (-not (Test-Path -LiteralPath $Bash -PathType Leaf)) {
        throw "MSYS2 bash.exe was not found at $Bash after installation. Pass -MsysRoot if MSYS2 is installed elsewhere."
    }
}

if (-not $InnoCompiler) {
    $InnoCompiler = Find-InnoCompiler
    if (-not $InnoCompiler) {
        Install-WindowsDependency 'JRSoftware.InnoSetup'
        $InnoCompiler = Find-InnoCompiler
    }
}
if (-not $InnoCompiler -or -not (Test-Path -LiteralPath $InnoCompiler -PathType Leaf)) {
    throw 'Cannot locate ISCC.exe. Pass -InnoCompiler with its full path.'
}

# Quote one argument for the Bash command passed through PowerShell.
function Quote-Bash([string]$Value) {
    return "'" + $Value.Replace("'", "'\''") + "'"
}

# Give the login shell the UCRT64 compiler and package environment.
$OldMSystem = $env:MSYSTEM
try {
    $env:MSYSTEM = 'UCRT64'
    $UnixRoot = & $Bash -lc ('cygpath -u -- ' + (Quote-Bash $PSScriptRoot))
    if ($LASTEXITCODE -ne 0 -or -not $UnixRoot) { throw 'Could not resolve the project path in MSYS2.' }
    $BuildCommand = 'bash ' + (Quote-Bash "$UnixRoot/packaging/build-windows.sh") + ' ' + (Quote-Bash "$UnixRoot")
    & $Bash -lc $BuildCommand
    if ($LASTEXITCODE -ne 0) { throw 'Windows build or runtime staging failed.' }
} finally {
    $env:MSYSTEM = $OldMSystem
}

$Stage = Join-Path $PSScriptRoot 'out\windows-stage'
$Version = (Get-Content -LiteralPath (Join-Path $PSScriptRoot 'out\build\windows-package\package-version.txt') -Raw).Trim()
if ($Version -notmatch '^[0-9][0-9A-Za-z]*(\.[0-9A-Za-z]+)*$') { throw 'Unexpected project version.' }
$Output = Join-Path $PSScriptRoot 'installers'
New-Item -ItemType Directory -Force -Path $Output | Out-Null
$Installer = Join-Path $Output "TarboEdit-$Version-Windows-x86_64-Setup.exe"
& $InnoCompiler "/DTarboVersion=$Version" "/DTarboSource=$Stage" "/DTarboOutput=$Output" (Join-Path $PSScriptRoot 'packaging\TarboEdit.iss')
if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $Installer -PathType Leaf)) {
    throw 'Inno Setup did not produce the installer.'
}
Write-Host "Created $Installer"
