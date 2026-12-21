# Tests for the MKOD version dispatcher (bin\mkod.exe / bin\markk.exe).
#
# Builds a temporary installation root with fake compiler versions (the
# mkod_probe.exe test double copied as markk.exe) and checks the selection
# rules, version management commands and argument forwarding.
#
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File tests\versioning\test_versioning.ps1 `
#       -Shim build\bin\mkod.exe -Probe build\bin\mkod_probe.exe

[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$Shim,
    [Parameter(Mandatory = $true)][string]$Probe
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8

$Shim = (Resolve-Path -LiteralPath $Shim).Path
$Probe = (Resolve-Path -LiteralPath $Probe).Path

$script:checks = 0
$script:failures = @()

function Assert-Equal {
    param([string]$Name, $Actual, $Expected)
    $script:checks++
    if ("$Actual" -ne "$Expected") {
        $script:failures += "$Name`: expected '$Expected', got '$Actual'"
    }
}

function Assert-Contains {
    param([string]$Name, [string]$Text, [string]$Needle)
    $script:checks++
    if ($Text -notlike "*$Needle*") {
        $script:failures += "$Name`: expected output to contain '$Needle', got:`n$Text"
    }
}

function New-FakeVersion {
    param([string]$Root, [string]$Folder, [string]$Version)
    $dir = Join-Path $Root $Folder
    New-Item -ItemType Directory -Force -Path (Join-Path $dir 'std') | Out-Null
    New-Item -ItemType Directory -Force -Path (Join-Path $dir 'runtime\lib') | Out-Null
    Copy-Item -LiteralPath $Probe -Destination (Join-Path $dir 'markk.exe') -Force
    if ($Version) {
        Set-Content -LiteralPath (Join-Path $dir 'VERSION.txt') -Value "MKOD $Version - fake build" -Encoding ASCII
    }
}

function Invoke-Mkod {
    param([string]$Root, [string[]]$Arguments, [hashtable]$Environment = @{}, [string]$WorkingDirectory)
    $saved = @{}
    foreach ($key in $Environment.Keys) {
        $saved[$key] = [Environment]::GetEnvironmentVariable($key, 'Process')
        [Environment]::SetEnvironmentVariable($key, $Environment[$key], 'Process')
    }
    $savedHome = [Environment]::GetEnvironmentVariable('MKOD_HOME', 'Process')
    [Environment]::SetEnvironmentVariable('MKOD_HOME', $Root, 'Process')
    $savedVersion = [Environment]::GetEnvironmentVariable('MKOD_VERSION', 'Process')
    if (-not $Environment.ContainsKey('MKOD_VERSION')) {
        [Environment]::SetEnvironmentVariable('MKOD_VERSION', $null, 'Process')
    }
    $savedLocation = Get-Location
    if ($WorkingDirectory) { Set-Location -LiteralPath $WorkingDirectory }
    try {
        $previousPreference = $ErrorActionPreference
        $ErrorActionPreference = 'Continue'
        $output = & $Shim @Arguments 2>&1 | Out-String
        $code = $LASTEXITCODE
        $ErrorActionPreference = $previousPreference
    } finally {
        Set-Location $savedLocation
        [Environment]::SetEnvironmentVariable('MKOD_HOME', $savedHome, 'Process')
        [Environment]::SetEnvironmentVariable('MKOD_VERSION', $savedVersion, 'Process')
        foreach ($key in $Environment.Keys) {
            [Environment]::SetEnvironmentVariable($key, $saved[$key], 'Process')
        }
    }
    return [pscustomobject]@{ Output = $output; Code = $code }
}

function Get-Field {
    param([string]$Text, [string]$Name)
    foreach ($line in ($Text -split "`r?`n")) {
        if ($line.StartsWith("$Name=")) { return $line.Substring($Name.Length + 1) }
    }
    return ''
}

$base = Join-Path $env:TEMP ("mkod-versioning-" + [Guid]::NewGuid().ToString('N').Substring(0, 8))
$root = Join-Path $base 'mkod тест с пробелом'
$work = Join-Path $base 'work'
New-Item -ItemType Directory -Force -Path $root, (Join-Path $root 'bin'), $work | Out-Null
Copy-Item -LiteralPath $Shim -Destination (Join-Path $root 'bin\mkod.exe') -Force
Copy-Item -LiteralPath $Shim -Destination (Join-Path $root 'bin\markk.exe') -Force
$mkod = Join-Path $root 'bin\mkod.exe'
$savedHome = [Environment]::GetEnvironmentVariable('MKOD_HOME', 'Process')
$savedVersionEnv = [Environment]::GetEnvironmentVariable('MKOD_VERSION', 'Process')
[Environment]::SetEnvironmentVariable('MKOD_HOME', $root, 'Process')
[Environment]::SetEnvironmentVariable('MKOD_VERSION', $null, 'Process')

try {
    New-FakeVersion $root '1.0' '1.0'
    New-FakeVersion $root '1.0.1' '1.0.1'
    New-FakeVersion $root '1.0.2' '1.0.2'
    New-FakeVersion $root '1.1.0-beta1' '1.1.0-beta1'

    # --- priority: flag > env > file > global > latest ---------------------
    $r = Invoke-Mkod $root @('--version')
    Assert-Contains 'latest selects the highest semver' $r.Output 'Compiler: 1.1.0-beta1'
    Assert-Contains 'source is latest' $r.Output 'Selected by: latest'

    $r = Invoke-Mkod $root @('--use', '1.0.1', '--version')
    Assert-Contains '--use selects an exact version' $r.Output 'Compiler: 1.0.1'
    Assert-Contains 'source is flag' $r.Output 'Selected by: flag (--use)'

    $r = Invoke-Mkod $root @('--mkod-version', '1.0.2', '--version')
    Assert-Contains '--mkod-version alias' $r.Output 'Compiler: 1.0.2'
    $r = Invoke-Mkod $root @('-U', '1.0', '--version')
    Assert-Contains '-U alias' $r.Output 'Compiler: 1.0'
    $r = Invoke-Mkod $root @('--use=1.0.2', '--version')
    Assert-Contains '--use=VALUE form' $r.Output 'Compiler: 1.0.2'

    $r = Invoke-Mkod $root @('--version') @{ MKOD_VERSION = '1.0' }
    Assert-Contains 'MKOD_VERSION is used' $r.Output 'Compiler: 1.0 ('
    Assert-Contains 'source is env' $r.Output 'Selected by: env (MKOD_VERSION)'

    $r = Invoke-Mkod $root @('--use', '1.0.2', '--version') @{ MKOD_VERSION = '1.0' }
    Assert-Contains 'flag beats env' $r.Output 'Compiler: 1.0.2'

    # .mkod-version in a parent folder (the working directory is a child)
    $child = Join-Path $work 'project\src'
    New-Item -ItemType Directory -Force -Path $child | Out-Null
    Set-Content -LiteralPath (Join-Path $work 'project\.mkod-version') -Value "# comment`n`n1.0.1" -Encoding ASCII
    $r = Invoke-Mkod $root @('--version') @{} $child
    Assert-Contains '.mkod-version is found in a parent folder' $r.Output 'Compiler: 1.0.1'
    Assert-Contains 'source is file' $r.Output 'Selected by: file (.mkod-version)'

    $r = Invoke-Mkod $root @('--version') @{ MKOD_VERSION = '1.0.2' } $child
    Assert-Contains 'env beats .mkod-version' $r.Output 'Compiler: 1.0.2'

    & $mkod use 1.0.2 | Out-Null
    Assert-Equal 'mkod use writes config.json' (Test-Path -LiteralPath (Join-Path $root 'config.json')) 'True'
    $other = Join-Path $base 'other'
    New-Item -ItemType Directory -Force -Path $other | Out-Null
    $r = Invoke-Mkod $root @('--version') @{} $other
    Assert-Contains 'global default is config.json' $r.Output 'Selected by: global (config.json)'
    Assert-Contains 'global default version' $r.Output 'Compiler: 1.0.2'


    # --- semver sorting, prefix, latest, stable ----------------------------
    $r = Invoke-Mkod $root @('versions')
    $lines = ($r.Output -split "`r?`n") | Where-Object { $_ -match '^\s+[\*\s]\s*[0-9]' }
    Assert-Equal 'versions lists four entries' $lines.Count 4
    Assert-Contains 'first listed version is the prerelease' $lines[0] '1.1.0-beta1'
    Assert-Contains 'last listed version is 1.0' $lines[3] '1.0'

    $r = Invoke-Mkod $root @('--use', 'latest', '--version')
    Assert-Contains 'latest request' $r.Output 'Compiler: 1.1.0-beta1'
    $r = Invoke-Mkod $root @('--use', 'stable', '--version')
    Assert-Contains 'stable request' $r.Output 'Compiler: 1.0.2'
    $r = Invoke-Mkod $root @('--use', '1.0', '--version')
    Assert-Contains 'exact folder 1.0 wins over 1.0.x' $r.Output 'Compiler: 1.0 ('
    $r = Invoke-Mkod $root @('--use', '1.1', '--version')
    Assert-Contains 'prefix 1.1 finds 1.1.0-beta1' $r.Output 'Compiler: 1.1.0-beta1'

    # --- missing version: MK6008 and exit code 2 ---------------------------
    $r = Invoke-Mkod $root @('--use', '9.9', '--version')
    Assert-Equal 'missing version exits with 2' $r.Code 2
    Assert-Contains 'missing version uses MK6008' $r.Output 'MK6008'
    Assert-Contains 'missing version lists installed versions' $r.Output '1.0.1'

    # --- versions --json ---------------------------------------------------
    $r = Invoke-Mkod $root @('versions', '--json')
    $json = $r.Output | ConvertFrom-Json
    Assert-Equal 'json root' $json.root $root
    Assert-Equal 'json selected version' $json.selected '1.0.2'
    Assert-Equal 'json selected source' $json.selectedSource 'global'
    Assert-Equal 'json has four versions' $json.versions.Count 4
    Assert-Equal 'json version order' $json.versions[0].version '1.1.0-beta1'
    Assert-Equal 'json default version' $json.default '1.0.2'

    # --- use --local, which ------------------------------------------------
    $localDir = Join-Path $base 'local project'
    New-Item -ItemType Directory -Force -Path $localDir | Out-Null
    Push-Location $localDir
    try {
        & $mkod use 1.0.1 --local | Out-Null
    } finally {
        Pop-Location
    }
    Assert-Equal 'use --local writes .mkod-version' (Get-Content -LiteralPath (Join-Path $localDir '.mkod-version') -Raw).Trim() '1.0.1'

    $r = Invoke-Mkod $root @('which') @{} $localDir
    Assert-Equal 'which returns the selected markk.exe' $r.Output.Trim() (Join-Path $root '1.0.1\markk.exe')

    # --- argument forwarding: --use is removed, everything else is intact --
    $r = Invoke-Mkod $root @('--use', '1.0.2', 'run', 'file with space.mkod', '--', '--flag', 'значение')
    Assert-Contains 'forwarded command' $r.Output 'arg1=run'
    Assert-Contains 'forwarded file with spaces' $r.Output 'arg2=file with space.mkod'
    Assert-Contains 'forwarded -- separator' $r.Output 'arg3=--'
    Assert-Contains 'forwarded --flag' $r.Output 'arg4=--flag'
    Assert-Contains 'forwarded Cyrillic value' $r.Output 'arg5=значение'
    Assert-Equal 'forwarded argc' (Get-Field $r.Output 'argc') '5'
    Assert-Equal 'dispatcher did not forward --use' (Get-Field $r.Output 'arg1') 'run'

    # --use after the run target belongs to the program
    $r = Invoke-Mkod $root @('--use', '1.0.2', 'run', 'file.mkod', '--use', '1.0')
    Assert-Contains 'program --use is preserved' $r.Output 'arg3=--use'
    Assert-Contains 'program --use value is preserved' $r.Output 'arg4=1.0'

    # --- environment variables passed to the selected compiler ------------
    Assert-Contains 'MKOD_STD points at the version folder' $r.Output ('fake-std=' + (Join-Path $root '1.0.2\std'))
    Assert-Contains 'active source is provided' $r.Output 'fake-source=flag'

    # --- uninstall-version -------------------------------------------------
    $r = Invoke-Mkod $root @('uninstall-version', '1.0.2', '--yes')
    Assert-Equal 'uninstall-version exits 0' $r.Code 0
    Assert-Equal 'uninstall-version removes the folder' (Test-Path -LiteralPath (Join-Path $root '1.0.2')) 'False'
    $r = Invoke-Mkod $root @('versions', '--json')
    $json = $r.Output | ConvertFrom-Json
    Assert-Equal 'remaining versions after uninstall' $json.versions.Count 3
    Assert-Equal 'default moves to the newest remaining version' $json.default '1.1.0-beta1'

    # --- version folder name and VERSION.txt mismatch ---------------------
    New-FakeVersion $root '9.0' '9.0.1'
    $r = Invoke-Mkod $root @('versions')
    Assert-Contains 'mismatch is reported' $r.Output 'folder name differs'
    $r = Invoke-Mkod $root @('--use', '9.0.1', '--version')
    Assert-Contains 'VERSION.txt wins over folder name' $r.Output 'Compiler: 9.0.1'
    $r = Invoke-Mkod $root @('--use', '9.0.1', 'run', 'x.mkod')
    Assert-Contains 'mismatch warning on launch' $r.Output 'using VERSION.txt'
    Remove-Item -LiteralPath (Join-Path $root '9.0') -Recurse -Force

    # --- no versions / bad request ----------------------------------------
    $emptyRoot = Join-Path $base 'empty root'
    New-Item -ItemType Directory -Force -Path $emptyRoot | Out-Null
    $r = Invoke-Mkod $emptyRoot @('versions')
    Assert-Contains 'empty installation message' $r.Output 'No compiler versions are installed'
    $r = Invoke-Mkod $emptyRoot @('--version')
    Assert-Equal 'no versions exits with 2' $r.Code 2
    Assert-Contains 'no versions uses MK6008' $r.Output 'MK6008'
} finally {
    [Environment]::SetEnvironmentVariable('MKOD_HOME', $savedHome, 'Process')
    [Environment]::SetEnvironmentVariable('MKOD_VERSION', $savedVersionEnv, 'Process')
    if (Test-Path -LiteralPath $base) {
        Remove-Item -LiteralPath $base -Recurse -Force -ErrorAction SilentlyContinue
    }
}

if ($script:failures.Count -gt 0) {
    Write-Host ''
    $script:failures | ForEach-Object { Write-Host "FAIL: $_" }
    Write-Host "versioning tests: $($script:checks - $script:failures.Count)/$($script:checks) checks passed"
    exit 1
}
Write-Host "versioning tests: $script:checks/$script:checks checks passed"
exit 0

