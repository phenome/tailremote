# Builds TailRemote-Assist.exe. Build the helper first, with GOOS=windows tailcat/build.sh.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Helper,
    [string]$Version='2.0.0',
    [string]$Cache=(Join-Path $env:LOCALAPPDATA 'TailRemoteBuild'),
    [switch]$Tests
)
$ErrorActionPreference='Stop'
$root=Split-Path $PSScriptRoot -Parent
& "$root/tailrtc/scripts/build_mbedtls_min.ps1" -Architecture x64 | Out-Host
$build="$Cache/build-assist-x64"
$targets=if($Tests){'TailRemote.Assist','test_assist_host','test_assist_policy'}else{'TailRemote.Assist'}
& cmake -S $PSScriptRoot -B $build -A x64 "-DTAILCAT_HELPER=$((Resolve-Path $Helper).Path.Replace('\','/'))" `
    "-DTAILREMOTE_BUILD_TESTS=$(if($Tests){'ON'}else{'OFF'})" "-DTAILREMOTE_VERSION=$Version" | Out-Host
if($LASTEXITCODE -ne 0){throw 'CMake configure failed'}
& cmake --build $build --config Release --parallel --target $targets | Out-Host
if($LASTEXITCODE -ne 0){throw 'Windows build failed'}
Write-Output "$build/Release/TailRemote-Assist.exe"
