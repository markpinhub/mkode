param(
    [Parameter(Mandatory=$true)][string]$Markk,
    [Parameter(Mandatory=$true)][string]$WorkDir
)

# test_physics.ps1 - std.physics end to end (MKOD 1.0.7).
#
# Builds tests\std\physics_test.mkod with the native backend, the MSVC backend
# (static runtime) and the MSVC backend (runtime DLL) and runs all three: the
# rigid-body solver: a crate, a sphere and a stack settling on a floor, the
# raycasts, the trigger volume and the character move against a wall.

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null
$cache = Join-Path $WorkDir 'cache'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$source = Join-Path $root 'tests\std\physics_test.mkod'
$data = Join-Path $root 'tests\std\data'
$env:MKOD_STD = Join-Path $root 'std'
if (-not (Test-Path -LiteralPath $source)) { throw "missing test program: $source" }
if (-not (Test-Path -LiteralPath $data)) { throw "missing fixtures: $data" }
$runtimeDll = Join-Path (Split-Path -Parent $Markk) 'mkod_rt.dll'

function Invoke-Captured([string]$file, [string[]]$arguments, [string]$cwd) {
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $file
    $psi.WorkingDirectory = $cwd
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.CreateNoWindow = $true
    $quoted = @()
    foreach ($argument in $arguments) {
        if ($argument -match '\s') { $quoted += ('"' + $argument + '"') } else { $quoted += $argument }
    }
    $psi.Arguments = ($quoted -join ' ')
    $p = New-Object System.Diagnostics.Process
    $p.StartInfo = $psi
    $null = $p.Start()
    $outTask = $p.StandardOutput.ReadToEndAsync()
    $errTask = $p.StandardError.ReadToEndAsync()
    $null = $p.WaitForExit(300000)
    return [pscustomobject]@{ Code = $p.ExitCode; Out = $outTask.Result; Err = $errTask.Result }
}

function Test-Mode([string]$name, [string[]]$buildArgs) {
    $exe = Join-Path $WorkDir ("physics_test_" + $name + ".exe")
    $build = Invoke-Captured $Markk (@('build', $source, '-o', $exe, '--cache-dir', $cache) + $buildArgs) $WorkDir
    if ($build.Code -ne 0) {
        Write-Error ("physics_test.mkod did not build (" + $name + "):`n" + $build.Out + "`n" + $build.Err)
        exit 1
    }
    if (-not (Test-Path -LiteralPath $exe)) { Write-Error "the build did not produce $exe"; exit 1 }
    $work = Join-Path $WorkDir ('work_' + $name)
    New-Item -ItemType Directory -Force -Path $work | Out-Null
    if ($name -eq 'dll' -and (Test-Path -LiteralPath $runtimeDll)) {
        Copy-Item -LiteralPath $runtimeDll -Destination $WorkDir -Force
    }
    $run = Invoke-Captured $exe @('--data', $data, '--work', $work) $WorkDir
    Write-Output ("--- " + $name + " ---")
    Write-Output $run.Out
    if ($run.Err) { Write-Output $run.Err }
    if ($run.Code -ne 0) {
        Write-Error ("physics_test (" + $name + ") failed with exit code " + $run.Code)
        exit 1
    }
    if ($run.Out -notmatch 'physics_ok=true') {
        Write-Error ("physics_test (" + $name + ") did not report physics_ok=true")
        exit 1
    }
}

Test-Mode 'native' @('--backend=native', '--force')
Test-Mode 'msvc' @('--backend=msvc', '--link=static', '--force')
Test-Mode 'dll' @('--backend=msvc', '--link=dll', '--force')
Write-Output 'physics OK: bodies, contacts, raycasts, triggers and the character move passed on native, msvc static and msvc dll'
