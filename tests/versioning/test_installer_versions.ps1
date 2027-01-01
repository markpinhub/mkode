# Verifies that the installer handles several installed versions side by side:
#   1. the first installation creates <root>\<version> and <root>\bin and adds
#      only <root>\bin to the user PATH (a direct version folder on PATH is
#      migrated away);
#   2. installing a second version places it next to the first one, keeps the
#      only PATH entry as <root>\bin and leaves the first version runnable;
#   3. --list shows both versions and --uninstall <version> removes one while
#      the other still works through the dispatcher;
#   4. removing the last version removes bin\, config.json and the PATH entry.
#
# The PATH assertions read HKCU\Environment\Path; the test restores the
# original value in a finally block.
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$Setup,
    [Parameter(Mandatory = $true)][string]$Shim,
    [Parameter(Mandatory = $true)][string]$Probe
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8

if (-not (Test-Path -LiteralPath $Setup)) {
    Write-Host "SKIP: installer not found: $Setup"
    exit 77
}
$Setup = (Resolve-Path -LiteralPath $Setup).Path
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
        $script:failures += "$Name`: expected '$Needle' in:`n$Text"
    }
}

function Read-UserPath {
    $value = [Environment]::GetEnvironmentVariable('Path', 'User')
    if ($null -eq $value) { return '' }
    return $value
}

function Write-UserPath {
    param([string]$Value)
    if ([string]::IsNullOrEmpty($Value)) {
        [Environment]::SetEnvironmentVariable('Path', $null, 'User')
    } else {
        [Environment]::SetEnvironmentVariable('Path', $Value, 'User')
    }
}

function Get-PathEntries {
    param([string]$Value)
    return @($Value -split ';' | Where-Object { $_.Trim().Length -gt 0 })
}

$base = Join-Path $env:TEMP ("mkod installer test " + [Guid]::NewGuid().ToString('N').Substring(0, 8))
$root = Join-Path $base 'mkod root'
New-Item -ItemType Directory -Force -Path $root | Out-Null
$originalPath = Read-UserPath
$savedHome = [Environment]::GetEnvironmentVariable('MKOD_HOME', 'Process')
$savedVersion = [Environment]::GetEnvironmentVariable('MKOD_VERSION', 'Process')

try {
    # The version under test follows the installer itself (MKOD 1.0.6).
    $versionText = (& $Setup --version 2>&1 | Out-String)
    $versionMatch = [regex]::Match($versionText, 'MKOD ([0-9]+\.[0-9]+\.[0-9]+) Setup')
    if (-not $versionMatch.Success) { throw "cannot read the installer version: $versionText" }
    $version = $versionMatch.Groups[1].Value
    # --- 0. the installer names its own version ------------------------------
    $out = & $Setup --version 2>&1 | Out-String
    Assert-Equal '--version exit code' $LASTEXITCODE 0
    Assert-Contains 'installer --version prints the setup name and the version' $out ("MKOD $version Setup $version")
    $out = & $Setup --help 2>&1 | Out-String
    Assert-Contains 'installer help shows the version in the banner' $out "MKOD $version Setup"
    Assert-Contains 'installer help shows the version in the usage line' $out "MKOD-$version-Setup.exe"

    # --- 1. first install of 1.0.5 ------------------------------------------
    # Put an old-style direct version folder on PATH to exercise migration.
    $legacy = Join-Path $root '1.0'
    $migratedPath = (@(Get-PathEntries $originalPath) + $legacy) -join ';'
    Write-UserPath $migratedPath
    $out = & $Setup --yes --no-extensions --root $root 2>&1 | Out-String
    Assert-Equal 'first install exit code' $LASTEXITCODE 0
    Assert-Contains 'installer reported the dispatcher' $out 'dispatcher installed'
    Assert-Equal 'version folder 1.0.5 exists' (Test-Path -LiteralPath (Join-Path $root "$version\markk.exe")) 'True'
    Assert-Equal 'dispatcher exists' (Test-Path -LiteralPath (Join-Path $root 'bin\mkod.exe')) 'True'
    Assert-Equal 'dispatcher copy markk.exe exists' (Test-Path -LiteralPath (Join-Path $root 'bin\markk.exe')) 'True'
    Assert-Equal 'no bin folder inside the version folder' (Test-Path -LiteralPath (Join-Path $root "$version\bin")) 'False'
    $entries = Get-PathEntries (Read-UserPath)
    Assert-Equal 'PATH contains <root>\bin exactly once' @($entries | Where-Object { $_.TrimEnd('\') -ieq (Join-Path $root 'bin') }).Count 1
    Assert-Equal 'old direct version folder was migrated away' @($entries | Where-Object { $_.TrimEnd('\') -ieq $legacy }).Count 0
    Assert-Contains 'installer banner shows the installed version' $out "MKOD $version Setup"
    Assert-Contains 'installer confirmed the installed version' $out "MKOD $version installed successfully"
    $configText = ''
    if (Test-Path -LiteralPath (Join-Path $root 'config.json')) {
        $configText = Get-Content -LiteralPath (Join-Path $root 'config.json') -Raw
    }
    Assert-Contains 'config.json default version is the installed version' $configText "`"defaultVersion`": `"$version`""

    # --- 2. second version 1.0 (fake compiler = probe) ----------------------
    # A real installer for an older version is not available here, so the fake
    # 1.0 folder is assembled the same way an installation would look.
    $v10 = Join-Path $root '1.0'
    New-Item -ItemType Directory -Force -Path (Join-Path $v10 'std') | Out-Null
    New-Item -ItemType Directory -Force -Path (Join-Path $v10 'runtime\lib') | Out-Null
    Copy-Item -LiteralPath $Probe -Destination (Join-Path $v10 'markk.exe') -Force
    Set-Content -LiteralPath (Join-Path $v10 'VERSION.txt') -Value 'MKOD 1.0 - fake build' -Encoding ASCII

    $out = & $Setup --list --root $root 2>&1 | Out-String
    Assert-Contains "--list shows $version" $out $version
    Assert-Contains '--list shows 1.0' $out '1.0'

    # The dispatcher reaches both versions.
    $env:MKOD_HOME = $root
    [Environment]::SetEnvironmentVariable('MKOD_VERSION', $null, 'Process')
    $mkod = Join-Path $root 'bin\mkod.exe'
    $out = & $mkod --use 1.0 --version 2>&1 | Out-String
    Assert-Contains '--use 1.0 reaches the fake 1.0 compiler' $out 'Compiler: 1.0'
    $out = & $mkod --use $version --version 2>&1 | Out-String
    Assert-Contains '--use 1.0.5 reaches the installed compiler' $out "Compiler: $version"


    # --- 3. remove one version ------------------------------------------------
    $out = & $Setup --root $root --uninstall $version --yes --no-extensions 2>&1 | Out-String
    Assert-Equal 'uninstall of one version exits 0' $LASTEXITCODE 0
    Assert-Equal '1.0.5 folder removed' (Test-Path -LiteralPath (Join-Path $root $version)) 'False'
    Assert-Equal '1.0 folder kept' (Test-Path -LiteralPath (Join-Path $root '1.0\markk.exe')) 'True'
    Assert-Equal 'dispatcher still installed' (Test-Path -LiteralPath (Join-Path $root 'bin\mkod.exe')) 'True'
    Assert-Equal 'PATH still has <root>\bin' @((Get-PathEntries (Read-UserPath)) | Where-Object { $_.TrimEnd('\') -ieq (Join-Path $root 'bin') }).Count 1
    $out = & $mkod --use 1.0 --version 2>&1 | Out-String
    Assert-Contains 'remaining version still runs through the dispatcher' $out 'Compiler: 1.0'

    # --- 4. remove the last version ------------------------------------------
    $out = & $Setup --root $root --uninstall-all --yes --no-extensions 2>&1 | Out-String
    Assert-Equal 'uninstall-all exits 0' $LASTEXITCODE 0
    Assert-Equal 'root removed after the last version' (Test-Path -LiteralPath $root) 'False'
    Assert-Equal 'PATH entry removed' @((Get-PathEntries (Read-UserPath)) | Where-Object { $_.TrimEnd('\') -ieq (Join-Path $root 'bin') }).Count 0
} finally {
    Write-UserPath $originalPath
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
    if (Test-Path -LiteralPath $base) {
        Remove-Item -LiteralPath $base -Recurse -Force -ErrorAction SilentlyContinue
    }
}

if ($script:failures.Count -gt 0) {
    $script:failures | ForEach-Object { Write-Host "FAIL: $_" }
    Write-Host "installer tests: $($script:checks - $script:failures.Count)/$($script:checks) checks passed"
    exit 1
}
Write-Host "installer tests: $script:checks/$script:checks checks passed"
exit 0

