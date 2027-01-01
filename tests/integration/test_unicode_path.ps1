param(
    [Parameter(Mandatory=$true)][string]$Markk,
    [Parameter(Mandatory=$true)][string]$Source,
    [Parameter(Mandatory=$true)][string]$WorkDir,
    [string]$Std
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# Compiler warnings (MK7xxx) go to stderr by design; capture them through the
# helper so PowerShell never treats them as a NativeCommandError.
. (Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) 'scripts\mkod_invoke.ps1')

# Build the Cyrillic folder name from code points so this script stays ASCII
# and works with Windows PowerShell 5.1 regardless of the file encoding.
$unicodeName = -join ([char[]](0x041F, 0x0440, 0x0438, 0x0432, 0x0435, 0x0442,
                               0x0020, 0x043C, 0x0438, 0x0440))
$work = Join-Path $WorkDir $unicodeName
if (Test-Path -LiteralPath $work) {
    Remove-Item -LiteralPath $work -Recurse -Force
}
New-Item -ItemType Directory -Force -Path $work | Out-Null

$src = Join-Path $work 'hello.mkod'
Copy-Item -LiteralPath $Source -Destination $src
$exe = Join-Path $work 'hello.exe'
$cache = Join-Path $work 'cache'
$common = @('--cache-dir', $cache, '--backend=native', '--force')
if ($Std) { $common += @('--std', $Std) }

$runResult = Invoke-CapturedNative -Exe $Markk -Arguments (@('run', $src, '-o', $exe) + $common)
$runOutput = $runResult.Output
$runCode = $runResult.ExitCode
if ($runCode -ne 0) {
    throw "markk run failed with exit code $runCode for a Cyrillic path:`n$runOutput"
}
if ($runOutput -notmatch 'Hello, MKOD!') {
    throw "markk run output did not contain the program output:`n$runOutput"
}
if (-not (Test-Path -LiteralPath $exe)) {
    throw "markk run did not produce '$exe'"
}
if (-not (Test-Path -LiteralPath (Join-Path $work 'mkod_rt.dll'))) {
    throw "mkod_rt.dll was not copied next to the executable in the Cyrillic path"
}

$directResult = Invoke-CapturedNative -Exe $exe -Arguments @()
$directOutput = $directResult.Output
$directCode = $directResult.ExitCode
if ($directCode -ne 0 -or $directOutput -notmatch 'Hello, MKOD!') {
    throw "the executable from the Cyrillic path failed (exit $directCode):`n$directOutput"
}

# `markk test` uses the timeout-aware runner and must handle the same path
# encoding (its cache directory is also under the Cyrillic folder).
$testRoot = Join-Path $work 'tests'
$testDir = Join-Path $testRoot 'unicode'
New-Item -ItemType Directory -Force -Path $testDir | Out-Null
Copy-Item -LiteralPath $Source -Destination (Join-Path $testDir 'hello.mkod')
$testCache = Join-Path $work 'test-cache'
$testArgs = @('test', $testRoot, '--suite', 'unicode', '--cache-dir', $testCache,
              '--backend=native')
if ($Std) { $testArgs += @('--std', $Std) }
$testResult = Invoke-CapturedNative -Exe $Markk -Arguments $testArgs
$testOutput = $testResult.Output
$testCode = $testResult.ExitCode
if ($testCode -ne 0 -or $testOutput -notmatch '1 passed, 0 failed') {
    throw "markk test failed for a Cyrillic path (exit $testCode):`n$testOutput"
}

Write-Output 'unicode-path OK: markk run and markk test work from a Cyrillic path'
