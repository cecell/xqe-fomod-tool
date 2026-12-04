# Re-records tests/reference from the .NET reference build of ModInstaller.Native
# (fomod-installer's src/ModInstaller.Native, built for win-x64 with NativeAOT). Run it on
# Windows after adding or changing test cases or probes, then review the diff:
#
#   pwsh scripts/record-references.ps1 -Reference <path to the .NET ModInstaller.Native.dll>
#
# Writes records.jsonl (fomod-test) and abi-probes.txt (fomod-abi-probe). The validator
# reference is this build's own output: scripts/check-validator.ps1 -Update.
param(
    [Parameter(Mandatory)][string]$Reference
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$build = Join-Path $root 'build/windows-release'
$Reference = (Resolve-Path $Reference).Path

& (Join-Path $build 'fomod-test.exe') --lib $Reference --data (Join-Path $root 'tests/data') --cases (Join-Path $root 'tests/cases') `
    --record (Join-Path $root 'tests/reference/records.jsonl') | Select-Object -Last 1
# (cases with a "deviation" fail against the .NET build by design: their expectations are this build's)
& (Join-Path $PSScriptRoot 'run-abi-probes.ps1') -Lib $Reference -Record (Join-Path $root 'tests/reference/abi-probes.txt') -NoCompare | Out-Null
Write-Host 'recorded tests/reference/records.jsonl and tests/reference/abi-probes.txt'
