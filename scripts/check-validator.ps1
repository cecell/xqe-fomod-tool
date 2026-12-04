# Runs `fomod-tool validate` on every synthetic case archive (tests/cases/*/archive) and compares
# the reports with tests/reference/validator.txt. Path separators are normalised to '/', so one
# reference serves both platforms.
#
#   pwsh scripts/check-validator.ps1 [-Tool <fomod-tool>] [-Update]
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
$reference = Join-Path $root 'tests/reference/validator.txt'

$lines = [System.Collections.Generic.List[string]]::new()
Push-Location $root
try {
    foreach ($case in Get-ChildItem tests/cases -Directory | Sort-Object { $_.Name } -Culture ([cultureinfo]::InvariantCulture)) {
        $archive = "tests/cases/$($case.Name)/archive"
        if (-not (Test-Path $archive)) { continue }
        $lines.Add("## $($case.Name)")
        $output = & $Tool validate $archive 2>&1
        $lines.Add("exit $LASTEXITCODE")
        foreach ($l in $output) { $lines.Add(([string]$l).Replace('\', '/')) }
    }
} finally { Pop-Location }
$text = ($lines -join "`n") + "`n"

if ($Update) {
    [IO.File]::WriteAllText($reference, $text)
    Write-Host "wrote $reference"
    exit 0
}
$expected = [IO.File]::ReadAllText($reference).Replace("`r`n", "`n")
if ($expected -ceq $text) { Write-Host 'validator reports match the reference'; exit 0 }
$want = $expected.TrimEnd("`n").Split("`n")
$got = $text.TrimEnd("`n").Split("`n")
for ($i = 0; $i -lt [Math]::Max($want.Count, $got.Count); $i++) {
    $w = $i -lt $want.Count ? $want[$i] : '<none>'
    $g = $i -lt $got.Count ? $got[$i] : '<none>'
    if ($w -cne $g) {
        Write-Host "validator reports differ from the reference at line $($i + 1):"
        Write-Host "  expected: $w"
        Write-Host "  actual:   $g"
        break
    }
}
exit 1
