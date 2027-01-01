param(
    [Parameter(Mandatory=$true)][string]$Markk,
    [Parameter(Mandatory=$true)][string]$Fixtures
)

# test_warnings.ps1 - checks the MK7xxx diagnostics (MKOD 1.0.3 section 5.1).
#
#   warn_clean.mkod  must produce no diagnostic at all (false positives would
#                    break existing programs and std, so they are regressions)
#   warn_fire.mkod   must report MK7002, MK7003 and MK7004 and still exit 0
#                    unless --warnings-as-errors is passed
#
# Compiler warnings go to stderr by design, so every run goes through
# Invoke-CapturedNative instead of merging stderr under ErrorActionPreference.

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

. (Join-Path $PSScriptRoot '..\..\scripts\mkod_invoke.ps1')

$clean = Join-Path $Fixtures 'warn_clean.mkod'
$fire = Join-Path $Fixtures 'warn_fire.mkod'
foreach ($f in @($clean, $fire)) {
    if (-not (Test-Path -LiteralPath $f)) { throw "missing fixture: $f" }
}

function Assert-Equal([string]$what, $expected, $actual) {
    if ($expected -ne $actual) {
        throw "$what expected '$expected' but was '$actual'"
    }
}

# 1. No false positives.
$r = Invoke-CapturedNative -Exe $Markk -Arguments @('check', $clean)
Assert-Equal 'warn_clean exit code' 0 $r.ExitCode
if ($r.Output -match 'MK7\d\d\d') {
    throw "warn_clean.mkod produced a warning:`n$($r.Output)"
}

# 2. Warnings fire, but they do not fail the build.
$r = Invoke-CapturedNative -Exe $Markk -Arguments @('check', $fire)
Assert-Equal 'warn_fire exit code' 0 $r.ExitCode
foreach ($code in @('MK7002', 'MK7003', 'MK7004')) {
    if ($r.Output -notmatch $code) {
        throw "warn_fire.mkod did not report $code`n$($r.Output)"
    }
}

# 3. --warnings-as-errors escalates them to errors (exit 1), clean stays 0.
$r = Invoke-CapturedNative -Exe $Markk -Arguments @('check', '--warnings-as-errors', $fire)
if ($r.ExitCode -eq 0) {
    throw "warn_fire.mkod with --warnings-as-errors must fail`n$($r.Output)"
}
if ($r.Output -notmatch 'error MK7002') {
    throw "warn_fire.mkod with --warnings-as-errors did not escalate to an error`n$($r.Output)"
}
$r = Invoke-CapturedNative -Exe $Markk -Arguments @('check', '--warnings-as-errors', $clean)
Assert-Equal 'warn_clean --warnings-as-errors exit code' 0 $r.ExitCode

# 4. Building a program with warnings succeeds and the program still runs.
$work = Join-Path ([System.IO.Path]::GetTempPath()) ('mkod-warn-' + [Guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Force -Path $work | Out-Null
try {
    $exe = Join-Path $work 'warn_clean.exe'
    $cache = Join-Path $work 'cache'
    $r = Invoke-CapturedNative -Exe $Markk -Arguments @(
        'build', $clean, '-o', $exe, '--cache-dir', $cache, '--backend=native', '--force')
    Assert-Equal 'build warn_clean exit code' 0 $r.ExitCode
    $run = Invoke-CapturedNative -Exe $exe -Arguments @()
    Assert-Equal 'warn_clean program exit code' 0 $run.ExitCode
} finally {
    Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
}

Write-Output 'warnings OK: MK7002-MK7004 fire, no false positives, --warnings-as-errors works'
