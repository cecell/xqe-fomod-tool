# Checks project files (fomod.json) against tests/reference/projects.txt:
#
#   1. `fomod-tool build <dir> --dry-run --all` and `fomod-tool check <dir>` on every folder in
#      tests/projects (nothing is written):
#      tests/projects/example must build without errors or warnings, and the reports of all of
#      them (project errors included) must match the reference.
#   2. The example in `fomod-tool help` must be tests/projects/example/fomod/fomod.json, so the
#      help never shows a project that doesn't build.
#   3. `fomod-tool new` gives a project that builds, and `fomod-tool schema` is valid JSON.
#
#   pwsh scripts/check-projects.ps1 [-Tool <fomod-tool>] [-Update]
#
# -Update rewrites the reference from this run (review the diff before committing it).
param(
    [string]$Tool,
    [switch]$Update
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$isWin = [System.Runtime.InteropServices.RuntimeInformation]::IsOSPlatform([System.Runtime.InteropServices.OSPlatform]::Windows)
if (-not $Tool) { $Tool = Join-Path $root ($isWin ? 'build/windows-release/fomod-tool.exe' : 'build/linux-release/fomod-tool') }
$reference = Join-Path $root 'tests/reference/projects.txt'
$failures = 0

$lines = [System.Collections.Generic.List[string]]::new()
Push-Location $root
try {
    foreach ($dir in Get-ChildItem tests/projects -Directory | Sort-Object { $_.Name } -Culture ([cultureinfo]::InvariantCulture)) {
        $lines.Add("## $($dir.Name)")
        $output = & $Tool build "tests/projects/$($dir.Name)" --dry-run --strict --all 2>&1
        $code = $LASTEXITCODE
        $lines.Add("exit $code")
        foreach ($l in $output) { $lines.Add(([string]$l).Replace('\', '/')) }
        $lines.Add("## $($dir.Name) (check)")
        $output = & $Tool check "tests/projects/$($dir.Name)" 2>&1
        $lines.Add("exit $LASTEXITCODE")
        foreach ($l in $output) { $lines.Add(([string]$l).Replace('\', '/')) }
        if ($dir.Name -eq 'example' -and $code -ne 0) {
            Write-Host "FAIL tests/projects/example doesn't build cleanly (exit $code)"
            $failures++
        }
    }

    # the help's example is the example project
    $help = (& $Tool help) -join "`n"
    $match = [regex]::Match($help, '(?ms)^  fomod/fomod\.json:\n(.*?)\n\n  Then:')
    $fromHelp = if ($match.Success) { ($match.Groups[1].Value -split "`n" | ForEach-Object { $_ -replace '^  ', '' }) -join "`n" } else { '' }
    $example = (Get-Content tests/projects/example/fomod/fomod.json -Raw).Replace("`r`n", "`n").TrimEnd()
    if ($fromHelp.TrimEnd() -cne $example) {
        Write-Host "FAIL the example in fomod-tool help differs from tests/projects/example/fomod/fomod.json"
        $failures++
    }

    # new + build, and the schema
    $scratch = Join-Path ([IO.Path]::GetTempPath()) ("fomod-new-" + [guid]::NewGuid().ToString('N').Substring(0, 8))
    New-Item -ItemType Directory -Path (Join-Path $scratch 'Some Mod') | Out-Null
    try {
        & $Tool new (Join-Path $scratch 'Some Mod') | Out-Null
        if ($LASTEXITCODE -ne 0) { Write-Host 'FAIL fomod-tool new'; $failures++ }
        & $Tool build (Join-Path $scratch 'Some Mod') --strict | Out-Null
        if ($LASTEXITCODE -ne 0) { Write-Host "FAIL a new project doesn't build (exit $LASTEXITCODE)"; $failures++ }
    } finally { Remove-Item $scratch -Recurse -Force }
    try { (& $Tool schema) -join "`n" | ConvertFrom-Json | Out-Null }
    catch { Write-Host "FAIL fomod-tool schema isn't valid JSON: $_"; $failures++ }
} finally { Pop-Location }

$text = ($lines -join "`n") + "`n"
if ($Update) {
    [IO.File]::WriteAllText($reference, $text)
    Write-Host "wrote $reference"
} elseif (-not (Test-Path $reference)) {
    Write-Host "FAIL no reference: run with -Update"
    $failures++
} elseif ([IO.File]::ReadAllText($reference) -cne $text) {
    $actual = Join-Path ([IO.Path]::GetTempPath()) 'projects.actual.txt'
    [IO.File]::WriteAllText($actual, $text)
    Write-Host "FAIL the build reports differ from tests/reference/projects.txt (this run: $actual)"
    git --no-pager diff --no-index -- $reference $actual | Select-Object -First 60 | ForEach-Object { Write-Host "  $_" }
    $failures++
}
if ($failures) { exit 1 }
Write-Host 'projects: match'
