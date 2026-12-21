# Checks project files (fomod.json) against tests/reference/projects.txt:
#
#   1. `fomod-tool build <dir> --dry-run --all` and `fomod-tool check <dir>` on every folder in
#      tests/projects (nothing is written):
#      tests/projects/example must build without errors or warnings, and the reports of all of
#      them (project errors included) must match the reference.
#   2. The example in `fomod-tool help` must be tests/projects/example/fomod/fomod.json, so the
#      help never shows a project that doesn't build.
#   3. `fomod-tool new --infer` on every mod in tests/infer, with the masters in its masters.json
#      and, when there is one, its answers.json, must give the project and questions in
#      tests/reference/infer.txt, and that project must build, with --strict unless some files
#      couldn't be placed. Answering the questions at the prompt must give the same project as
#      answering them on the command line.
#   4. `fomod-tool new` gives a project that builds, and `fomod-tool schema` is valid JSON.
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

# new --infer
$inferred = [System.Collections.Generic.List[string]]::new()
Push-Location $root
try {
    foreach ($dir in Get-ChildItem tests/infer -Directory | Sort-Object { $_.Name } -Culture ([cultureinfo]::InvariantCulture)) {
        $case = "tests/infer/$($dir.Name)"
        $common = @('new', "$case/mod", '--infer', '--dry-run', '--masters', "$case/masters.json")
        $runs = @(, @('guesses', @()))
        if (Test-Path "$case/answers.json") { $runs += , @('answers.json', @('--answers', "$case/answers.json")) }
        foreach ($run in $runs) {
            $inferred.Add("## $($dir.Name) ($($run[0]))")
            $more = $run[1]
            $output = & $Tool @common @more --json --all 2>&1
            if ($LASTEXITCODE -ne 0) { Write-Host "FAIL new --infer $case exits with $LASTEXITCODE"; $failures++; $output | ForEach-Object { Write-Host "  $_" }; continue }
            foreach ($l in $output) { $inferred.Add(([string]$l).Replace('\\', '/')) }
            $project = [IO.Path]::GetTempFileName()
            try {
                $result = ($output -join "`n") | ConvertFrom-Json -AsHashtable
                [IO.File]::WriteAllText($project, ($result.project | ConvertTo-Json -Depth 50))
                # files it says it couldn't place are a warning when the project is built (FOMOD101)
                $strict = @($result.notes) -match '^not installed' ? @() : @('--strict')
                $built = & $Tool build $project --mod "$case/mod" --dry-run @strict --no-lint 2>&1
                if ($LASTEXITCODE -ne 0) { Write-Host "FAIL the project inferred for $case doesn't build cleanly"; $failures++; $built | ForEach-Object { Write-Host "  $_" } }
            } finally { Remove-Item $project }
        }
        if (Test-Path "$case/prompt.txt") {
            # the same answers typed at the prompt; the project is the JSON before the summary
            $asked = Get-Content "$case/prompt.txt" | & $Tool @common --ask 2>$null
            $told = & $Tool @common --answers "$case/answers.json" 2>$null
            $start = [array]::IndexOf([string[]]$asked, '{')
            $typed = if ($start -ge 0) { $asked[$start..($asked.Count - 1)] -join "`n" } else { '' }
            if ($typed -cne ($told -join "`n")) { Write-Host "FAIL ${case}: answering at the prompt gives another project"; $failures++ }
        }
    }
} finally { Pop-Location }

foreach ($part in @(, @($reference, $lines)) + @(, @((Join-Path $root 'tests/reference/infer.txt'), $inferred))) {
    $file = $part[0]
    $text = ($part[1] -join "`n") + "`n"
    if ($Update) {
        [IO.File]::WriteAllText($file, $text)
        Write-Host "wrote $file"
    } elseif (-not (Test-Path $file)) {
        Write-Host "FAIL no reference ${file}: run with -Update"
        $failures++
    } elseif ([IO.File]::ReadAllText($file) -cne $text) {
        $actual = Join-Path ([IO.Path]::GetTempPath()) ([IO.Path]::GetFileNameWithoutExtension($file) + '.actual.txt')
        [IO.File]::WriteAllText($actual, $text)
        Write-Host "FAIL the results differ from $file (this run: $actual)"
        git --no-pager diff --no-index -- $file $actual | Select-Object -First 60 | ForEach-Object { Write-Host "  $_" }
        $failures++
    }
}
if ($failures) { exit 1 }
Write-Host 'projects: match'
