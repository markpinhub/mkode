param(
    [Parameter(Mandatory=$true)][string]$Markk,
    [Parameter(Mandatory=$true)][string]$Source,
    [Parameter(Mandatory=$true)][string]$WorkDir
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# Compiler warnings (MK7xxx) go to stderr by design; capture them instead of
# letting PowerShell treat them as a terminating NativeCommandError.
. (Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) 'scripts\mkod_invoke.ps1')

New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null
$cache = Join-Path $WorkDir 'cache'
$exe = Join-Path $WorkDir 'incr.exe'
$localSrc = Join-Path $WorkDir 'incr.mkod'
Copy-Item -LiteralPath $Source -Destination $localSrc -Force

function Assert([bool]$cond, [string]$message) {
    if (-not $cond) { Write-Error $message; exit 1 }
}

# 1. First build succeeds and prints "built".
$result1 = Invoke-CapturedNative -Exe $Markk -Arguments @(
    'build', $localSrc, '-o', $exe, '--cache-dir', $cache, '--backend=native')
$out1 = $result1.Output
Assert ($result1.ExitCode -eq 0) "first build failed: $out1"
Assert ($out1 -match 'built ') "first build should print 'built': $out1"

# 2. Immediate rebuild with identical inputs reports up to date.
$result2 = Invoke-CapturedNative -Exe $Markk -Arguments @(
    'build', $localSrc, '-o', $exe, '--cache-dir', $cache, '--backend=native')
$out2 = $result2.Output
Assert ($result2.ExitCode -eq 0) "second build failed: $out2"
Assert ($out2 -match 'up to date') "second build should report 'up to date': $out2"

# 3. --force bypasses the cache.
$result3 = Invoke-CapturedNative -Exe $Markk -Arguments @(
    'build', $localSrc, '-o', $exe, '--cache-dir', $cache, '--backend=native', '--force')
$out3 = $result3.Output
Assert ($result3.ExitCode -eq 0) "force build failed: $out3"
Assert ($out3 -match 'built ') "--force should rebuild: $out3"

# 4. Changing an option invalidates the cache.
$result4 = Invoke-CapturedNative -Exe $Markk -Arguments @(
    'build', $localSrc, '-o', $exe, '--cache-dir', $cache, '--backend=native',
    '--product-name', 'Changed')
$out4 = $result4.Output
Assert ($result4.ExitCode -eq 0) "option build failed: $out4"
Assert ($out4 -match 'built ') "changing --product-name should rebuild: $out4"
$result5 = Invoke-CapturedNative -Exe $Markk -Arguments @(
    'build', $localSrc, '-o', $exe, '--cache-dir', $cache, '--backend=native',
    '--product-name', 'Changed')
$out5 = $result5.Output
Assert ($out5 -match 'up to date') "same options should be up to date again: $out5"

# 5. Editing the source invalidates the cache.
Add-Content -LiteralPath $localSrc -Value "`n// edited" -Encoding ASCII
$result6 = Invoke-CapturedNative -Exe $Markk -Arguments @(
    'build', $localSrc, '-o', $exe, '--cache-dir', $cache, '--backend=native',
    '--product-name', 'Changed')
$out6 = $result6.Output
Assert ($result6.ExitCode -eq 0) "source edit build failed: $out6"
Assert ($out6 -match 'built ') "editing the source should rebuild: $out6"

Write-Output 'native_cache OK: up to date, --force, option and source invalidation'
exit 0
