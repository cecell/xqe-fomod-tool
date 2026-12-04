# Packages one platform's build into dist/:
#   dist/xqe-fomod-tool-<version>-<platform>-x64.zip   library, fomod-tool, headers, README,
#                                                       LICENSE, THIRD_PARTY_NOTICES.md, LICENSES/
#   plus the library and fomod-tool on their own (for hashing, attestation and scanning).
#
#   pwsh scripts/package.ps1 -Platform windows|linux -Version x.y.z [-BuildDir dir] [-OutDir dist]
#
# LICENSES/ holds the copyright file vcpkg installs for each statically linked dependency.
# On Linux the zip is made with Info-ZIP's zip, which keeps the executable bit.
param(
    [Parameter(Mandatory)][ValidateSet('windows', 'linux')][string]$Platform,
    [Parameter(Mandatory)][string]$Version,
    [string]$BuildDir,
    [string]$OutDir
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not $BuildDir) { $BuildDir = Join-Path $root "build/$Platform-release" }
if (-not $OutDir) { $OutDir = Join-Path $root 'dist' }

if ($Platform -eq 'windows') {
    $binaries = 'ModInstaller.Native.dll', 'ModInstaller.Native.lib', 'fomod-tool.exe'
    $loose = 'ModInstaller.Native.dll', 'fomod-tool.exe'
    $triplet = 'x64-windows-static'
} else {
    $binaries = 'ModInstaller.Native.so', 'fomod-tool'
    $loose = $binaries
    $triplet = 'x64-linux'
}
# Every port linked into a shipped binary (see THIRD_PARTY_NOTICES.md).
$ports = 'libxml2', 'pcre2', 'nlohmann-json', 'libarchive', 'zlib', 'bzip2', 'liblzma', 'zstd'
$share = Join-Path $BuildDir "vcpkg_installed/$triplet/share"

$name = "xqe-fomod-tool-$Version-$Platform-x64"
$stageRoot = Join-Path $OutDir '.stage'
$stage = Join-Path $stageRoot $name
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Force $stage, (Join-Path $stage 'LICENSES') | Out-Null

foreach ($b in $binaries) { Copy-Item (Join-Path $BuildDir $b) $stage }
Copy-Item (Join-Path $root 'include/ModInstaller.Native.h'), (Join-Path $root 'include/FomodValidator.h') $stage
Copy-Item (Join-Path $root 'README.md'), (Join-Path $root 'LICENSE'), (Join-Path $root 'THIRD_PARTY_NOTICES.md') $stage
foreach ($p in $ports) {
    # A license kept in the repository wins: vcpkg's pcre2 port installs a stub that only says
    # "see the file LICENCE", so LICENSES/pcre2.txt holds PCRE2's actual LICENCE.md.
    $src = Join-Path $root "LICENSES/$p.txt"
    if (-not (Test-Path $src)) { $src = Join-Path $share "$p/copyright" }
    if (-not (Test-Path $src)) { throw "no license for $p at $src" }
    Copy-Item $src (Join-Path $stage "LICENSES/$p.txt")
}

New-Item -ItemType Directory -Force $OutDir | Out-Null
$zip = Join-Path $OutDir "$name.zip"
if (Test-Path $zip) { Remove-Item -Force $zip }
if ($Platform -eq 'windows') {
    Compress-Archive -Path "$stage/*" -DestinationPath $zip
} else {
    Push-Location $stage
    try {
        & chmod +x fomod-tool
        & zip -q -X -r $zip .
        if ($LASTEXITCODE -ne 0) { throw "zip failed ($LASTEXITCODE)" }
    } finally { Pop-Location }
}
foreach ($b in $loose) { Copy-Item (Join-Path $BuildDir $b) $OutDir }
Remove-Item -Recurse -Force $stageRoot
Write-Host "packaged $zip"
