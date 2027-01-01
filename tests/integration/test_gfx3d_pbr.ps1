param(
    [Parameter(Mandatory=$true)][string]$Markk,
    [Parameter(Mandatory=$true)][string]$WorkDir
)

# test_gfx3d_pbr.ps1 - the lighting and batching additions of MKOD 1.0.7.
#
# Builds tests\graphics\gfx3d_pbr_test.mkod with the native backend and with the
# MSVC backend and runs both: the physically based path (GGX direct lighting,
# metallic-roughness material, emissive, directional and point lights), the
# classic lambert path with a point light, frustum culling, `gfx3d.Batch` and
# `gfx3d.Particles` on every backend that can start.

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null
$cache = Join-Path $WorkDir 'cache'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$source = Join-Path $root 'tests\graphics\gfx3d_pbr_test.mkod'
$env:MKOD_STD = Join-Path $root 'std'
if (-not (Test-Path -LiteralPath $source)) { throw "missing test program: $source" }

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

foreach ($mode in @('native', 'msvc')) {
    $exe = Join-Path $WorkDir ('gfx3d_pbr_' + $mode + '.exe')
    $backendArg = '--backend=' + $mode
    $buildArgs = @('build', $source, '-o', $exe, '--cache-dir', $cache, $backendArg, '--force')
    if ($mode -eq 'msvc') { $buildArgs += '--link=static' }
    $build = Invoke-Captured $Markk $buildArgs $WorkDir
    if ($build.Code -ne 0) {
        Write-Error ("gfx3d_pbr_test.mkod did not build (" + $mode + "):`n" + $build.Out + "`n" + $build.Err)
        exit 1
    }
    $run = Invoke-Captured $exe @() $WorkDir
    Write-Output ("--- " + $mode + " ---")
    Write-Output $run.Out
    if ($run.Err) { Write-Output $run.Err }
    if ($run.Code -ne 0) {
        Write-Error ("gfx3d_pbr_test (" + $mode + ") failed with exit code " + $run.Code)
        exit 1
    }
    if ($run.Out -notmatch 'pbr_ok=true') {
        Write-Error ("gfx3d_pbr_test (" + $mode + ") did not report pbr_ok=true")
        exit 1
    }
}
Write-Output 'gfx3d pbr OK: PBR lighting, point lights, frustum culling, batching and particles on every backend'
