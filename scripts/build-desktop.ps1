# Builds the sherpa bridge DLL and the Tauri desktop shell into one target
# directory, then stages the DLL where the shell looks for it: next to the
# executable and in resources/ (the layout a Tauri bundle installs).
#
# Requires SHERPA_ONNX_LIB_DIR (see the repository AGENTS.md).
param([switch]$Release)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$target = if ($env:CARGO_TARGET_DIR) { $env:CARGO_TARGET_DIR } else { Join-Path $root 'target' }
$profile = if ($Release) { 'release' } else { 'debug' }
$profileArguments = if ($Release) { @('--release') } else { @() }

if (-not $env:SHERPA_ONNX_LIB_DIR) {
    throw 'SHERPA_ONNX_LIB_DIR must point to the sherpa-onnx lib directory'
}
$env:CARGO_TARGET_DIR = $target

Push-Location $root
try {
    cargo build -p zenny-sherpa @profileArguments
    if ($LASTEXITCODE -ne 0) { throw 'zenny-sherpa build failed' }
    cargo build --manifest-path apps/zenny-desktop/src-tauri/Cargo.toml @profileArguments
    if ($LASTEXITCODE -ne 0) { throw 'desktop build failed' }

    $binaryDirectory = Join-Path $target $profile
    $dll = Join-Path $binaryDirectory 'zenny_sherpa.dll'
    if (-not (Test-Path $dll)) { throw "missing bridge DLL: $dll" }
    $resources = Join-Path $binaryDirectory 'resources'
    New-Item -ItemType Directory -Force $resources | Out-Null
    Copy-Item $dll (Join-Path $resources 'zenny_sherpa.dll') -Force
    Write-Output "staged $dll"
    Write-Output "staged $(Join-Path $resources 'zenny_sherpa.dll')"
}
finally {
    Pop-Location
}
