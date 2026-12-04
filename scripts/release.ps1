# Builds and tests xqe-fomod-tool for win-x64 (MSVC 14.44) and linux-x64 (Ubuntu under
# WSL), then packages both into dist/<version>/.
#
#   pwsh scripts/release.ps1 [-Version 0.13.4] [-SkipTests]
#
# The version defaults to project(... VERSION x.y.z) in CMakeLists.txt.
param(
    [string]$Version,
    [switch]$SkipTests
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot

if (-not $Version) {
    $cmake = Get-Content (Join-Path $root 'CMakeLists.txt') -Raw
    if ($cmake -notmatch 'project\(\w+\s+VERSION\s+([0-9.]+)') { throw 'no VERSION in CMakeLists.txt project()' }
    $Version = $Matches[1]
}
Write-Host "xqe-fomod-tool release $Version"

# --- Windows ------------------------------------------------------------------------------
$winArgs = @()
if ($SkipTests) { $winArgs += '--no-test' }
& cmd /c "`"$root\scripts\build-windows.cmd`" $winArgs"
if ($LASTEXITCODE -ne 0) { throw "Windows build/test failed ($LASTEXITCODE)" }

# --- Linux (WSL) --------------------------------------------------------------------------
$wslRoot = (& wsl.exe wslpath -a ($root -replace '\\', '/')).Trim()
$linuxArgs = ''
if ($SkipTests) { $linuxArgs = '--no-test' }
& wsl.exe -e bash -lc "cd '$wslRoot' && scripts/build-linux.sh $linuxArgs"
if ($LASTEXITCODE -ne 0) { throw "Linux build/test failed ($LASTEXITCODE)" }

# --- package --------------------------------------------------------------------------------
$dist = Join-Path $root "dist/$Version"
if (Test-Path $dist) { Remove-Item -Recurse -Force $dist }
$win = New-Item -ItemType Directory -Force (Join-Path $dist 'win-x64')
$lin = New-Item -ItemType Directory -Force (Join-Path $dist 'linux-x64')
$wb = Join-Path $root 'build/windows-release'
$lb = Join-Path $root 'build/linux-release'
Copy-Item "$wb/ModInstaller.Native.dll", "$wb/ModInstaller.Native.lib", "$wb/fomod-tool.exe" $win
Copy-Item "$lb/ModInstaller.Native.so", "$lb/fomod-tool" $lin
foreach ($d in @($win, $lin)) {
    Copy-Item (Join-Path $root 'include/ModInstaller.Native.h'), (Join-Path $root 'include/FomodValidator.h') $d
    Copy-Item (Join-Path $root 'LICENSE') $d
}
Compress-Archive -Path "$win/*" -DestinationPath (Join-Path $dist "xqe-fomod-tool-$Version-win-x64.zip") -Force
# tar keeps the executable bit for the Linux package
& wsl.exe -e bash -lc "cd '$wslRoot/dist/$Version/linux-x64' && chmod +x fomod-tool && tar -czf ../xqe-fomod-tool-$Version-linux-x64.tar.gz *"
if ($LASTEXITCODE -ne 0) { throw 'packaging the Linux tarball failed' }

Get-ChildItem $dist -File | ForEach-Object {
    $hash = (Get-FileHash $_.FullName -Algorithm SHA256).Hash.ToLower()
    "$hash  $($_.Name)"
} | Set-Content (Join-Path $dist 'SHA256SUMS') -Encoding ascii
Write-Host "Release artifacts in $dist"
