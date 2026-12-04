# Checks the Windows build: ModInstaller.Native.dll exports exactly src/exports.txt, and the
# DLL and fomod-tool.exe import nothing but Windows system DLLs (static CRT, static deps).
#   pwsh scripts/check-binaries.ps1 [-BuildDir build/windows-release]
param([string]$BuildDir)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not $BuildDir) { $BuildDir = Join-Path $root 'build/windows-release' }

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$dumpbin = & $vswhere -latest -products * -find 'VC\Tools\MSVC\**\bin\Hostx64\x64\dumpbin.exe' | Select-Object -First 1
if (-not $dumpbin) { throw 'dumpbin.exe not found' }

$dll = Join-Path $BuildDir 'ModInstaller.Native.dll'
$tool = Join-Path $BuildDir 'fomod-tool.exe'
$failed = $false

$want = Get-Content (Join-Path $root 'src/exports.txt') | Where-Object { $_.Trim() } | Sort-Object
$got = & $dumpbin /nologo /exports $dll | ForEach-Object {
    if ($_ -match '^\s+\d+\s+[0-9A-F]+\s+[0-9A-F]+\s+(\S+)') { $Matches[1] }
} | Sort-Object
$diff = Compare-Object $want $got
if ($diff) {
    Write-Host "exports differ from src/exports.txt:"
    $diff | ForEach-Object { Write-Host ("  {0} {1}" -f $(if ($_.SideIndicator -eq '<=') { 'missing' } else { 'extra  ' }), $_.InputObject) }
    $failed = $true
} else {
    Write-Host "exports: $($got.Count), as listed in src/exports.txt"
}

# System DLLs only: no MSVC runtime (vcruntime/msvcp/ucrtbase), no third-party DLLs.
$allowed = '^(kernel32|advapi32|bcrypt|user32|shell32|ole32|oleaut32|ws2_32|crypt32|shlwapi|ntdll)\.dll$'
foreach ($bin in @($dll, $tool)) {
    $deps = & $dumpbin /nologo /dependents $bin | ForEach-Object { $_.Trim() } | Where-Object { $_ -match '^[^\s]+\.dll$' } | Where-Object { $_ -ne (Split-Path $bin -Leaf) }
    $bad = $deps | Where-Object { $_.ToLower() -notmatch $allowed }
    Write-Host "$(Split-Path $bin -Leaf) imports: $($deps -join ', ')"
    if ($bad) {
        Write-Host "  not allowed: $($bad -join ', ')"
        $failed = $true
    }
}
if ($failed) { exit 1 }
