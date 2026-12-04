# Runs every fomod-abi-probe probe against a ModInstaller.Native library, each in its own
# process (a crash in one does not hide the rest), and compares the output with the .NET
# reference build's (tests/reference/abi-probes.txt). Where this build deliberately differs,
# tests/reference/abi-probes.deviations.txt gives the line expected instead, with the reason.
#
# Error texts are compared by their exception type chain (outer type, then each inner
# "---> " type): the .NET build reports resource keys and stack traces, which this build
# cannot reproduce. Everything else on the line is compared exactly.
#
#   pwsh scripts/run-abi-probes.ps1 [-Lib <library>] [-Record <out.txt>] [-NoCompare]
#
# -Record writes this run's lines (used with the .NET build to refresh the reference file).
# The reference is recorded on Windows: on Linux a path separator, which the output shows
# JSON-escaped as '\\', is compared as '/'.
param(
    [string]$Lib,
    [string]$Probe,
    [string]$Record,
    [switch]$NoCompare
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$isWin = [System.Runtime.InteropServices.RuntimeInformation]::IsOSPlatform([System.Runtime.InteropServices.OSPlatform]::Windows)
$build = if ($isWin) { Join-Path $root 'build/windows-release' } else { Join-Path $root 'build/linux-release' }
if (-not $Lib) { $Lib = Join-Path $build ($isWin ? 'ModInstaller.Native.dll' : 'ModInstaller.Native.so') }
if (-not $Probe) { $Probe = Join-Path $build ($isWin ? 'fomod-abi-probe.exe' : 'fomod-abi-probe') }
$Lib = (Resolve-Path $Lib).Path

function Read-Reference([string]$file) {
    $map = [ordered]@{}
    foreach ($line in Get-Content -Encoding utf8 $file) {
        if ($line -match '^\s*(#|$)') { continue }
        $name = $line.Substring(0, $line.IndexOf(':'))
        $map[$name] = ($line -replace '\s+#\s.*$', '')
    }
    return $map
}

$names = & $Probe $Lib list
if ($LASTEXITCODE -ne 0) { throw "fomod-abi-probe list failed ($LASTEXITCODE)" }
$lines = foreach ($n in $names) {
    $out = (& $Probe $Lib $n 2>&1 | Out-String).Trim()
    if ($LASTEXITCODE -ne 0) { $out = "${n}: CRASH" }
    $out
}
if ($Record) { [IO.File]::WriteAllText($Record, (($lines -join "`n") + "`n")) }
if ($NoCompare) { $lines; exit 0 }

$ref = Read-Reference (Join-Path $root 'tests/reference/abi-probes.txt')
$dev = Read-Reference (Join-Path $root 'tests/reference/abi-probes.deviations.txt')
function Get-TypeChain([string]$err) {
    $types = [regex]::Matches($err, '(?:^|---> )([A-Za-z_][\w.]*Exception)\b') | ForEach-Object { $_.Groups[1].Value }
    return 'ERR:' + ($types -join ' > ')
}
$norm = {
    param($s)
    $s = [regex]::Replace($s, 'ERR:(.*?)(?= / callback | alive=[+-]\d+$)', { param($m) Get-TypeChain $m.Groups[1].Value })
    if ($isWin) { $s } else { $s.Replace('\\', '/') }
}
$failed = 0
$i = 0
foreach ($n in $names) {
    $got = $lines[$i++]
    $want = if ($dev.Contains($n)) { $dev[$n] } elseif ($ref.Contains($n)) { $ref[$n] } else { $null }
    if ($null -eq $want) { Write-Host "  FAIL  $n (no reference line)"; $failed++; continue }
    if ((& $norm $got) -ceq (& $norm $want)) { Write-Host "  PASS  $n" }
    else {
        Write-Host "  FAIL  $n"
        Write-Host "      expected: $want"
        Write-Host "      actual:   $got"
        $failed++
    }
}
foreach ($n in $ref.Keys) { if ($n -notin $names) { Write-Host "  FAIL  $n (in the reference, not in the probe)"; $failed++ } }
Write-Host "$($names.Count - $failed) passed, $failed failed"
exit ($failed -eq 0 ? 0 : 1)
