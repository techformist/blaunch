[CmdletBinding()]
param(
    [string]$Blood = 'blood.exe',
    [string]$LlvmBin,
    [switch]$Verify,
    [switch]$Release
)

$ErrorActionPreference = 'Stop'
$onWindows = if ($null -ne $IsWindows) { $IsWindows } else { $env:OS -eq 'Windows_NT' }
if (-not $onWindows) { throw 'BLaunch builds on Windows only.' }

$repoRoot = Split-Path -Parent $PSScriptRoot
$buildDir = Join-Path $repoRoot 'build'
$outputExe = Join-Path $buildDir 'BLaunch.exe'
New-Item -ItemType Directory -Path $buildDir -Force | Out-Null

if (-not $LlvmBin) {
    $LlvmBin = Split-Path (Get-Command clang.exe -CommandType Application).Source
}
$LlvmBin = (Resolve-Path -LiteralPath $LlvmBin).Path
$compiler = Join-Path $LlvmBin 'clang.exe'
& $compiler --version
if ($LASTEXITCODE -ne 0) { throw "Clang failed to run: $compiler" }

$oldPath = $env:PATH
$oldCC = $env:BLOOD_CC
Push-Location $repoRoot
try {
    $env:PATH = "$LlvmBin;$env:PATH"
    $env:BLOOD_CC = $compiler
    if (-not (Get-Command lld-link.exe -ErrorAction SilentlyContinue)) {
        throw 'Blood needs lld-link.exe for the Windows/MSVC target. See README.md.'
    }

    if ($Verify) {
        & $Blood check
        if ($LASTEXITCODE -ne 0) { throw 'blood check failed.' }
        & $Blood lint
        if ($LASTEXITCODE -ne 0) { throw 'blood lint failed.' }
        & $Blood test
        if ($LASTEXITCODE -ne 0) { throw 'blood test failed.' }
    }
    # SUBSYSTEM:WINDOWS, icon, and VERSIONINFO are declared natively in package.blood.
    if ($Release) {
        & $Blood build --release -o $outputExe
    } else {
        & $Blood build -o $outputExe
    }
    if ($LASTEXITCODE -ne 0) { throw 'blood build failed.' }
    Write-Host "Built $outputExe"
} finally {
    Pop-Location
    $env:PATH = $oldPath
    $env:BLOOD_CC = $oldCC
}
