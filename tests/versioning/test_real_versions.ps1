# Integration check against real installed compiler versions.
#
# Requires <root>\1.0 and <root>\1.0.1 (with markk.exe and std\) plus the
# dispatcher. Exits 77 (CTest SKIP) when the versions are not installed, so the
# test is honest on machines without a real 1.0 installation.
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$Shim,
    [string]$Root = (Join-Path $env:LOCALAPPDATA 'mkod'),
    [string]$Source
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8

$Shim = (Resolve-Path -LiteralPath $Shim).Path
if (-not $Source) {
    $Source = Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) 'examples\hello.mkod'
}
$Source = (Resolve-Path -LiteralPath $Source).Path

foreach ($required in @(
    (Join-Path $Root '1.0\markk.exe'),
    (Join-Path $Root '1.0.1\markk.exe'),
    (Join-Path $Root 'bin\mkod.exe')
)) {
    if (-not (Test-Path -LiteralPath $required)) {
        Write-Host "SKIP: required installed version is missing: $required"
        exit 77
    }
}

$base = Join-Path $env:TEMP ("mkod-real-versions-" + [Guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Force -Path $base | Out-Null
$savedHome = [Environment]::GetEnvironmentVariable('MKOD_HOME', 'Process')
$savedVersion = [Environment]::GetEnvironmentVariable('MKOD_VERSION', 'Process')
$failures = @()
$checks = 0
function Assert-Contains {
    param([string]$Name, [string]$Text, [string]$Needle)
    $script:checks++
    if ($Text -notlike "*$Needle*") {
        $script:failures += "$Name`: expected '$Needle' in:`n$Text"
    }
}
function Assert-Equal {
    param([string]$Name, $Actual, $Expected)
    $script:checks++
    if ("$Actual" -ne "$Expected") {
        $script:failures += "$Name`: expected '$Expected', got '$Actual'"
    }
}

try {
    $env:MKOD_HOME = $Root
    [Environment]::SetEnvironmentVariable('MKOD_VERSION', $null, 'Process')

    $out10 = & $Shim --use 1.0 --version 2>&1 | Out-String
    $out101 = & $Shim --use 1.0.1 --version 2>&1 | Out-String
    Assert-Contains '1.0 dispatches to the 1.0 compiler' $out10 'Compiler: 1.0'
    Assert-Contains '1.0.1 dispatches to the 1.0.1 compiler' $out101 'Compiler: 1.0.1'
    Assert-Equal 'the two version lines differ' ($out10 -ne $out101) 'True'

    foreach ($item in @(
        @{ Version = '1.0'; Folder = 'hello-10.exe' },
        @{ Version = '1.0.1'; Folder = 'hello-101.exe' }
    )) {
        $exe = Join-Path $base $item.Folder
        $build = & $Shim --use $item.Version build $Source -o $exe --force 2>&1 | Out-String
        Assert-Equal "build with $($item.Version) exits 0" $LASTEXITCODE 0
        if (Test-Path -LiteralPath $exe) {
            $run = & $exe 2>&1 | Out-String
            Assert-Contains "hello built by $($item.Version) runs" $run 'Hello, MKOD!'
        } else {
            $script:failures += "build with $($item.Version) did not produce $exe`n$build"
            $script:checks++
        }
    }
} finally {
    if ($null -eq $savedHome) {
        [Environment]::SetEnvironmentVariable('MKOD_HOME', $null, 'Process')
    } else {
        [Environment]::SetEnvironmentVariable('MKOD_HOME', $savedHome, 'Process')
    }
    if ($null -eq $savedVersion) {
        [Environment]::SetEnvironmentVariable('MKOD_VERSION', $null, 'Process')
    } else {
        [Environment]::SetEnvironmentVariable('MKOD_VERSION', $savedVersion, 'Process')
    }
    Remove-Item -LiteralPath $base -Recurse -Force -ErrorAction SilentlyContinue
}

if ($script:failures.Count -gt 0) {
    $script:failures | ForEach-Object { Write-Host "FAIL: $_" }
    exit 1
}
Write-Host "real version tests: $script:checks/$script:checks checks passed"
exit 0
