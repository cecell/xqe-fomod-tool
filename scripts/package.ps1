# Packages one platform's build into dist/:
#   dist/xqe-fomod-tool-<version>-<platform>-x64.zip   library, fomod-tool, headers, README,
#                                                       LICENSE, THIRD_PARTY_NOTICES.md, LICENSES/
#   plus the library and fomod-tool on their own (for hashing, attestation and scanning).
#
#   pwsh scripts/package.ps1 -Platform windows|linux -Version x.y.z [-BuildDir dir] [-OutDir dist]
#
# THIRD_PARTY_NOTICES.md is written by this script. LICENSES/ holds the copyright file vcpkg
# installs for each statically linked dependency, except PCRE2: vcpkg's port installs only a
# stub pointing at PCRE2's LICENCE.md, so that file is downloaded for the installed version and
# checked against the hash below. A new PCRE2 version in the vcpkg baseline needs its hash added.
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
    $triplet = 'x64-windows-static-v143'
} else {
    $binaries = 'ModInstaller.Native.so', 'fomod-tool'
    $loose = $binaries
    $triplet = 'x64-linux'
}
# Every port linked into a shipped binary (listed in the notices below).
$ports = 'libxml2', 'pcre2', 'nlohmann-json', 'libarchive', 'zlib', 'bzip2', 'liblzma', 'zstd'
$share = Join-Path $BuildDir "vcpkg_installed/$triplet/share"

# SHA-256 of PCRE2's LICENCE.md, per PCRE2 version.
$pcre2LicenceSha256 = @{
    '10.47' = '197d8a73ffee0d6b09adba2f9c677b5f5aede24edf89258a68e48248d010d811'
}

$notices = @'
# Third-party notices

xqe-fomod-tool is licensed under the GNU General Public License v3.0 (`LICENSE`).

## Derived work

| | |
|---|---|
| [fomod-installer](https://github.com/Nexus-Mods/fomod-installer) by Nexus Mods | GPL-3.0. The installer engine is a C++ port of its C# code; the XmlScript schemas and `ModInstaller.Native.h` are taken from it unchanged. |

## Statically linked libraries

Each library's own license text is in `LICENSES/<name>.txt`.

| library | used by | license |
|---|---|---|
| [libxml2](https://gitlab.gnome.org/GNOME/libxml2) | library, fomod-tool | MIT |
| [PCRE2](https://github.com/PCRE2Project/pcre2) | library, fomod-tool | BSD-3-Clause with the PCRE2 exception |
| [nlohmann/json](https://github.com/nlohmann/json) | library, fomod-tool | MIT |
| [libarchive](https://github.com/libarchive/libarchive) | fomod-tool | BSD-2-Clause (and others, see its file) |
| [zlib](https://zlib.net) | fomod-tool | zlib |
| [bzip2](https://sourceware.org/bzip2/) | fomod-tool | bzip2 license (BSD-style) |
| [liblzma / XZ Utils](https://tukaani.org/xz/) | fomod-tool | 0BSD |
| [Zstandard](https://github.com/facebook/zstd) | fomod-tool | BSD-3-Clause |

On Linux, the GCC runtime (libstdc++, libgcc) is linked statically under the GCC Runtime
Library Exception.
'@

function Get-PortVersion([string]$port) {
    $spdx = Get-Content -Raw (Join-Path $share "$port/vcpkg.spdx.json") | ConvertFrom-Json
    $pkg = $spdx.packages | Where-Object { $_.name -eq $port } | Select-Object -First 1
    if (-not $pkg) { throw "no $port package in its vcpkg.spdx.json" }
    return ($pkg.versionInfo -replace '#.*$', '')
}

function Save-Pcre2Licence([string]$dest) {
    $ver = Get-PortVersion 'pcre2'
    $want = $pcre2LicenceSha256[$ver]
    if (-not $want) { throw "no LICENCE.md hash for PCRE2 ${ver}: add it to `$pcre2LicenceSha256 in package.ps1" }
    $url = "https://raw.githubusercontent.com/PCRE2Project/pcre2/pcre2-$ver/LICENCE.md"
    Invoke-WebRequest -Uri $url -OutFile $dest -UseBasicParsing
    $got = (Get-FileHash -Algorithm SHA256 $dest).Hash.ToLowerInvariant()
    if ($got -ne $want) { throw "PCRE2 $ver LICENCE.md hash mismatch: got $got, expected $want" }
}

$name = "xqe-fomod-tool-$Version-$Platform-x64"
$stageRoot = Join-Path $OutDir '.stage'
$stage = Join-Path $stageRoot $name
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Force $stage, (Join-Path $stage 'LICENSES') | Out-Null

foreach ($b in $binaries) { Copy-Item (Join-Path $BuildDir $b) $stage }
Copy-Item (Join-Path $root 'include/ModInstaller.Native.h'), (Join-Path $root 'include/FomodValidator.h') $stage
Copy-Item (Join-Path $root 'README.md'), (Join-Path $root 'LICENSE') $stage
[IO.File]::WriteAllText((Join-Path $stage 'THIRD_PARTY_NOTICES.md'), $notices.Replace("`r`n", "`n") + "`n")
foreach ($p in $ports) {
    $dest = Join-Path $stage "LICENSES/$p.txt"
    if ($p -eq 'pcre2') { Save-Pcre2Licence $dest; continue }
    $src = Join-Path $share "$p/copyright"
    if (-not (Test-Path $src)) { throw "no license for $p at $src" }
    Copy-Item $src $dest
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
