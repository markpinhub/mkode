# parity.ps1 - builds every MKOD test program with the native and MSVC
# backends and compares stdout + exit code.
#
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File scripts\parity.ps1 `
#       -Markk build\bin\markk.exe [-TestsDir tests] [-WorkDir <temp>]
#
# Timing benchmarks (tests\perf) and deliberately invalid fixtures are skipped:
# their output is intentionally machine-dependent or they are not programs.
# Deliberately invalid fixtures are the `*_bad.mkod` files (for example
# tests\integration\suggest_bad.mkod); they are compiled by their own test
# (mkod_cli_suggestions) which asserts the diagnostics.

[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$Markk,
    [string]$TestsDir,
    [string]$WorkDir,
    [int]$TimeoutMs = 60000
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

. (Join-Path $PSScriptRoot 'mkod_invoke.ps1')

$repoRoot = Split-Path -Parent $PSScriptRoot
if (-not $TestsDir) { $TestsDir = Join-Path $repoRoot 'tests' }
$Markk = (Resolve-Path -LiteralPath $Markk).Path
$TestsDir = (Resolve-Path -LiteralPath $TestsDir).Path
if (-not $WorkDir) {
    $WorkDir = Join-Path $env:TEMP ('mkod-parity-' + [Guid]::NewGuid().ToString('N').Substring(0, 8))
}
New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null

$skipFolders = @('perf', 'fixtures')
$files = Get-ChildItem -LiteralPath $TestsDir -Recurse -Filter '*.mkod' -File | Where-Object {
    if ($_.Name -like '*_bad.mkod') { return $false }
    $relative = $_.FullName.Substring($TestsDir.Length).TrimStart('\', '/')
    $parts = @($relative -split '[\\/]')
    foreach ($part in $parts[0..([Math]::Max(0, $parts.Length - 2))]) {
        if ($skipFolders -contains $part) { return $false }
    }
    return $true
} | Sort-Object FullName

function Invoke-Captured {
    param([string]$Exe, [string]$Cwd)
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $Exe
    $psi.WorkingDirectory = $Cwd
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.CreateNoWindow = $true
    $process = New-Object System.Diagnostics.Process
    $process.StartInfo = $psi
    $null = $process.Start()
    $outTask = $process.StandardOutput.ReadToEndAsync()
    $errTask = $process.StandardError.ReadToEndAsync()
    if (-not $process.WaitForExit($TimeoutMs)) {
        try { $process.Kill() } catch { }
        return [pscustomobject]@{ Code = 124; Output = ''; Error = 'timeout' }
    }
    return [pscustomobject]@{
        Code = $process.ExitCode
        Output = $outTask.Result
        Error = $errTask.Result
    }
}

$checks = 0
$failures = New-Object System.Collections.Generic.List[string]
$skipped = 0
foreach ($file in $files) {
    $relative = $file.FullName.Substring($TestsDir.Length).TrimStart('\', '/')
    $safe = ($relative -replace '[^A-Za-z0-9]+', '_')
    $caseDir = Join-Path $WorkDir $safe
    if (Test-Path -LiteralPath $caseDir) { Remove-Item -LiteralPath $caseDir -Recurse -Force }
    $nativeDir = Join-Path $caseDir 'native'
    $msvcDir = Join-Path $caseDir 'msvc'
    $cache = Join-Path $caseDir 'cache'
    New-Item -ItemType Directory -Force -Path $nativeDir, $msvcDir | Out-Null
    $nativeExe = Join-Path $nativeDir 'program.exe'
    $msvcExe = Join-Path $msvcDir 'program.exe'

    # Compiler warnings go to stderr by design (MK7xxx); a build is judged only
    # by its exit code, never by whether stderr was empty.
    $nativeResult = Invoke-CapturedNative -Exe $Markk -Arguments @(
        'build', $file.FullName, '-o', $nativeExe, '--cache-dir', $cache,
        '--backend=native', '--force', '-q')
    $nativeBuild = $nativeResult.Output
    $nativeBuildCode = $nativeResult.ExitCode
    $msvcResult = Invoke-CapturedNative -Exe $Markk -Arguments @(
        'build', $file.FullName, '-o', $msvcExe, '--cache-dir', $cache,
        '--backend=msvc', '--link=static', '--force', '-q')
    $msvcBuild = $msvcResult.Output
    $msvcBuildCode = $msvcResult.ExitCode
    $checks++
    if ($nativeBuildCode -ne 0 -or $msvcBuildCode -ne 0) {
        $failures.Add("$relative`: build failed (native=$nativeBuildCode msvc=$msvcBuildCode)`n$nativeBuild`n$msvcBuild")
        continue
    }

    $nativeRun = Invoke-Captured -Exe $nativeExe -Cwd $nativeDir
    $msvcRun = Invoke-Captured -Exe $msvcExe -Cwd $msvcDir
    $checks++
    if ($nativeRun.Code -ne $msvcRun.Code -or $nativeRun.Output -cne $msvcRun.Output) {
        $failures.Add("$relative`: mismatch exit native=$($nativeRun.Code) msvc=$($msvcRun.Code)`n--- native output ---`n$($nativeRun.Output)`n--- msvc output ---`n$($msvcRun.Output)`n--- native stderr ---`n$($nativeRun.Error)`n--- msvc stderr ---`n$($msvcRun.Error)")
        continue
    }
    if ($nativeRun.Code -eq 77) { $skipped++ }
    Write-Host ("PASS {0} (exit {1})" -f $relative, $nativeRun.Code)
}

if ($failures.Count -gt 0) {
    Write-Host ''
    foreach ($failure in $failures) { Write-Host ("FAIL: " + $failure) }
    Write-Host ("parity: {0}/{1} checks passed, {2} mismatches" -f ($checks - $failures.Count), $checks, $failures.Count)
    exit 1
}
Write-Host ("parity: {0}/{1} checks passed across {2} programs ({3} skipped)" -f $checks, $checks, $files.Count, $skipped)
exit 0
