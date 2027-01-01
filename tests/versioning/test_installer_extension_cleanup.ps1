# Verifies that an in-place setup removes old mkod.mkod-* extension folders and
# invokes VS Code with --install-extension ... --force. A fake code.cmd is used
# so the test never touches the developer's real VS Code installation.
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$Setup
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$Setup = (Resolve-Path -LiteralPath $Setup).Path
$checks = 0
$failures = @()

function Assert-True {
    param([string]$Name, [bool]$Condition)
    $script:checks += 1
    if (-not $Condition) { $script:failures += $Name }
}

$base = Join-Path $env:TEMP ("mkod extension cleanup test " + [Guid]::NewGuid().ToString('N').Substring(0, 8))
$root = Join-Path $base 'mkod-root'
$localAppData = Join-Path $base 'localappdata'
$appData = Join-Path $base 'appdata'
$codeBin = Join-Path $localAppData 'Programs\Microsoft VS Code\bin'
$extensions = Join-Path $base 'extensions'
$log = Join-Path $base 'code.log'
$savedLocalAppData = $env:LOCALAPPDATA
$savedAppData = $env:APPDATA
$savedUserProfile = $env:USERPROFILE
$savedExtensions = $env:VSCODE_EXTENSIONS

try {
    New-Item -ItemType Directory -Force -Path $root, $codeBin, $extensions, $appData | Out-Null
    New-Item -ItemType Directory -Force -Path (Join-Path $extensions 'mkod.mkod-1.0.1') | Out-Null
    New-Item -ItemType Directory -Force -Path (Join-Path $extensions 'mkod.mkod-1.0.2') | Out-Null
    New-Item -ItemType Directory -Force -Path (Join-Path $extensions 'other.extension-1.0.0') | Out-Null

    $fakeCode = @"
@echo off
if /I "%~1"=="--version" (
  echo 1.99.0
  exit /b 0
)
echo %*>>"$log"
exit /b 0
"@
    Set-Content -LiteralPath (Join-Path $codeBin 'code.cmd') -Value $fakeCode -Encoding ASCII

    $env:LOCALAPPDATA = $localAppData
    # MKOD 1.0.6: APPDATA and USERPROFILE point at the fake tree too, so the
    # installer's editor step never touches a drop-in editor of the real user.
    $env:APPDATA = $appData
    $env:USERPROFILE = (Join-Path $base 'profile')
    $env:VSCODE_EXTENSIONS = $extensions

    $output = & $Setup --yes --no-path --root $root 2>&1 | Out-String
    $exitCode = $LASTEXITCODE
    Assert-True 'setup exits successfully' ($exitCode -eq 0)
    Assert-True 'old 1.0.1 extension folder removed' (-not (Test-Path -LiteralPath (Join-Path $extensions 'mkod.mkod-1.0.1')))
    Assert-True 'current 1.0.2 extension folder replaced' (-not (Test-Path -LiteralPath (Join-Path $extensions 'mkod.mkod-1.0.2')))
    Assert-True 'unrelated extension folder kept' (Test-Path -LiteralPath (Join-Path $extensions 'other.extension-1.0.0'))
    $logText = if (Test-Path -LiteralPath $log) { Get-Content -LiteralPath $log -Raw } else { '' }
    Assert-True 'VS Code install command was called' ($logText -match '--install-extension')
    Assert-True 'VS Code install command used --force' ($logText -match '--force')
    Assert-True 'setup reports the extension installation' ($output -match 'installed the MKOD extension for Visual Studio Code')
} finally {
    if ($null -eq $savedLocalAppData) { Remove-Item Env:LOCALAPPDATA -ErrorAction SilentlyContinue } else { $env:LOCALAPPDATA = $savedLocalAppData }
    if ($null -eq $savedAppData) { Remove-Item Env:APPDATA -ErrorAction SilentlyContinue } else { $env:APPDATA = $savedAppData }
    if ($null -eq $savedUserProfile) { Remove-Item Env:USERPROFILE -ErrorAction SilentlyContinue } else { $env:USERPROFILE = $savedUserProfile }
    if ($null -eq $savedExtensions) { Remove-Item Env:VSCODE_EXTENSIONS -ErrorAction SilentlyContinue } else { $env:VSCODE_EXTENSIONS = $savedExtensions }
    Remove-Item -LiteralPath $base -Recurse -Force -ErrorAction SilentlyContinue
}

if ($failures.Count -gt 0) {
    foreach ($failure in $failures) { Write-Host ('FAIL: ' + $failure) }
    Write-Host ("extension cleanup tests: {0}/{1} checks passed" -f ($checks - $failures.Count), $checks)
    exit 1
}
Write-Host ("extension cleanup tests: {0}/{0} checks passed" -f $checks)