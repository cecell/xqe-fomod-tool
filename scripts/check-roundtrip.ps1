# Round-trips every synthetic case's installer through a project file and checks that nothing
# the installer does changes:
#
#   1. fomod-tool export-json  (fomod/ModuleConfig.xml -> project)
#   2. fomod-tool build        (project -> new ModuleConfig.xml / info.xml, in a copy of the case)
#   3. fomod-tool export-json again: the project must come back identical
#   4. fomod-test on the rebuilt cases, compared with the .NET reference records
#      (tests/reference/records.jsonl), exactly as the normal test run compares them
#
# The same is done for the real mod archives in tests/data/Data (fomod-installer's own install
# tests): their rebuilt scripts replace the original inside each archive (fomod-test
# --script-overrides), so file order and everything else stay as they are.
#
# Only scripts the installer loads as they are can be compared: cases whose original it rejects
# (not well-formed, schema errors, a DOCTYPE, encoding problems, over the limits) keep their
# original script, so they still run and still have to match. XmlScript 1.0 to 3.0 scripts have
# one unnamed step, which 5.0 can't express (the rebuilt step is named ""): they are rebuilt and
# re-exported in a separate copy, and keep their original for the install comparison.
#
#   pwsh scripts/check-roundtrip.ps1 [-Tool <fomod-tool>] [-Lib <library>] [-Test <fomod-test>] [-Keep]
param(
    [string]$Tool,
    [string]$Lib,
    [string]$Test,
    [switch]$Keep
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$isWin = [System.Runtime.InteropServices.RuntimeInformation]::IsOSPlatform([System.Runtime.InteropServices.OSPlatform]::Windows)
$build = Join-Path $root ($isWin ? 'build/windows-release' : 'build/linux-release')
if (-not $Tool) { $Tool = Join-Path $build ($isWin ? 'fomod-tool.exe' : 'fomod-tool') }
if (-not $Lib) { $Lib = Join-Path $build ($isWin ? 'ModInstaller.Native.dll' : 'ModInstaller.Native.so') }
if (-not $Test) { $Test = Join-Path $build ($isWin ? 'fomod-test.exe' : 'fomod-test') }

$work = Join-Path ([IO.Path]::GetTempPath()) ("fomod-roundtrip-" + [guid]::NewGuid().ToString('N').Substring(0, 8))
$cases = Join-Path $work 'cases'
New-Item -ItemType Directory -Path $cases | Out-Null
$rebuilt = [System.Collections.Generic.List[string]]::new()
$kept = [System.Collections.Generic.List[string]]::new()
$failures = 0
try {
    foreach ($case in Get-ChildItem (Join-Path $root 'tests/cases') -Directory | Sort-Object { $_.Name } -Culture ([cultureinfo]::InvariantCulture)) {
        $name = $case.Name
        Copy-Item $case.FullName (Join-Path $cases $name) -Recurse
        $archive = Join-Path $cases "$name/archive"
        if (-not (Test-Path $archive)) { continue }
        $script = Get-ChildItem $archive -Recurse -File |
            Where-Object { $_.Name -ieq 'ModuleConfig.xml' -and $_.Directory.Name -ieq 'fomod' } | Select-Object -First 1
        if (-not $script) { $kept.Add("$name (no fomod/ModuleConfig.xml)"); continue }
        $archive = $script.Directory.Parent.FullName
        $report = (& $Tool validate $archive --json --no-lint) | ConvertFrom-Json
        $codes = @($report.diagnostics | ForEach-Object { $_.code })
        $reason = if (-not $report.loadable) { 'the installer rejects the original' }
                  elseif ($codes -contains 'FOMOD011') { 'DOCTYPE' }
                  elseif ($codes -contains 'FOMOD016' -or $codes -contains 'FOMOD017') { 'encoding' }
                  else { $null }
        if ($reason) { $kept.Add("$name ($reason)"); continue }
        $converted = [version]$report.scriptVersion -lt [version]'4.0'
        if ($converted) {
            # rebuild a copy; the case itself keeps its original script
            $copy = Join-Path $work "converted/$name"
            Copy-Item $archive $copy -Recurse
            $script = Get-ChildItem $copy -Recurse -File |
                Where-Object { $_.Name -ieq 'ModuleConfig.xml' -and $_.Directory.Name -ieq 'fomod' } | Select-Object -First 1
        }
        $mod = $script.Directory.Parent.FullName
        $first = Join-Path $work "$name.json"
        $out = & $Tool export-json $script.FullName --out $first 2>&1
        if ($LASTEXITCODE -ne 0) {
            Write-Host "FAIL $name`: export-json failed on a script the installer loads: $out"
            $failures++
            continue
        }
        $result = (& $Tool build $first --mod $mod --force --json) | ConvertFrom-Json
        if (-not $result.written) {
            Write-Host "FAIL $name`: the exported project doesn't build: $($result.projectErrors | ConvertTo-Json -Compress)"
            $failures++
            continue
        }
        $second = Join-Path $work "$name.again.json"
        & $Tool export-json $script.FullName --out $second | Out-Null
        if ((Get-Content $first -Raw) -cne (Get-Content $second -Raw)) {
            Write-Host "FAIL $name`: exporting the rebuilt script gives a different project"
            git --no-pager diff --no-index -- $first $second | Select-Object -First 40 | ForEach-Object { Write-Host "  $_" }
            $failures++
            continue
        }
        if ($converted) { $kept.Add("$name (XmlScript $($report.scriptVersion): converted and rebuilt, compared only as a project)"); continue }
        $rebuilt.Add($name)
    }
    # the real archives
    $overrides = Join-Path $work 'overrides'
    New-Item -ItemType Directory -Path $overrides | Out-Null
    foreach ($archiveFile in Get-ChildItem (Join-Path $root 'tests/data/Data') -Recurse -File | Sort-Object FullName) {
        $name = $archiveFile.Name
        $report = (& $Tool validate $archiveFile.FullName --json --no-lint) | ConvertFrom-Json
        if (-not $report.scriptPath -or -not $report.loadable -or [version]$report.scriptVersion -lt [version]'4.0') {
            $kept.Add("$name (real archive: no 4.0/5.0 script the installer loads)")
            continue
        }
        $first = Join-Path $work "$name.json"
        $out = & $Tool export-json $archiveFile.FullName --out $first 2>&1
        if ($LASTEXITCODE -ne 0) {
            Write-Host "FAIL $name`: export-json failed: $out"
            $failures++
            continue
        }
        $mod = Join-Path $work "real/$name"
        New-Item -ItemType Directory -Path $mod | Out-Null
        $result = (& $Tool build $first --mod $mod --json --no-lint) | ConvertFrom-Json
        if (-not $result.written) {
            Write-Host "FAIL $name`: the exported project doesn't build: $($result.projectErrors | ConvertTo-Json -Compress)"
            $failures++
            continue
        }
        $built = Join-Path $mod 'fomod/ModuleConfig.xml'
        $second = Join-Path $work "$name.again.json"
        & $Tool export-json $built --out $second | Out-Null
        if ((Get-Content $first -Raw) -cne (Get-Content $second -Raw)) {
            Write-Host "FAIL $name`: exporting the rebuilt script gives a different project"
            git --no-pager diff --no-index -- $first $second | Select-Object -First 40 | ForEach-Object { Write-Host "  $_" }
            $failures++
            continue
        }
        Copy-Item $built (Join-Path $overrides "$name.xml")
        $rebuilt.Add($name)
    }

    Write-Host "rebuilt from a project: $($rebuilt.Count) case(s) and archive(s); kept as they are: $($kept.Count)"
    foreach ($k in $kept) { Write-Host "  kept: $k" }

    & $Test --lib $Lib --data (Join-Path $root 'tests/data') --cases $cases --expect (Join-Path $root 'tests/reference/records.jsonl') --ignore-read-sizes --script-overrides $overrides
    if ($LASTEXITCODE -ne 0) { $failures++ }
} finally {
    if ($Keep) { Write-Host "kept $work" } else { Remove-Item $work -Recurse -Force }
}
if ($failures) {
    Write-Host "round trip: FAILED"
    exit 1
}
Write-Host 'round trip: every rebuilt case installs exactly as the original'
