param(
    [Parameter(Mandatory=$true)][string]$Markk,
    [Parameter(Mandatory=$true)][string]$WorkDir
)

# test_gfx3d.ps1 - std.gfx3d end to end (MKOD 1.0.7).
#
# Builds tests\graphics\gfx3d_test.mkod, which renders the same scene with every
# backend that can start on this machine (Direct3D 11, Direct3D 12, Vulkan,
# OpenGL) and compares the pixels read back from the target, and runs it with the
# OBJ fixture and the shader pack fixture. A backend that cannot start is skipped
# by the program itself; a wrong pixel is a failure.

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null
$cache = Join-Path $WorkDir 'cache'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$source = Join-Path $root 'tests\graphics\gfx3d_test.mkod'
$obj = Join-Path $root 'tests\graphics\data\quad.obj'
$pack = Join-Path $root 'tests\graphics\data\solid.g3dpack'
if (-not (Test-Path -LiteralPath $source)) { throw "missing test program: $source" }
if (-not (Test-Path -LiteralPath $obj)) { throw "missing OBJ fixture: $obj" }
if (-not (Test-Path -LiteralPath $pack)) { throw "missing shader pack fixture: $pack" }

$exe = Join-Path $WorkDir 'gfx3d_test.exe'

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
    $null = $p.WaitForExit(180000)
    return [pscustomobject]@{ Code = $p.ExitCode; Out = $outTask.Result; Err = $errTask.Result }
}

$build = Invoke-Captured $Markk @('build', $source, '-o', $exe, '--cache-dir', $cache) $WorkDir
if ($build.Code -ne 0) {
    Write-Error ("gfx3d_test.mkod did not build:`n" + $build.Out + "`n" + $build.Err)
    exit 1
}
if (-not (Test-Path -LiteralPath $exe)) { Write-Error "the build did not produce $exe"; exit 1 }

$run = Invoke-Captured $exe @('--obj', $obj, '--pack', $pack) $WorkDir
Write-Output $run.Out
if ($run.Err) { Write-Output $run.Err }
if ($run.Code -ne 0) {
    Write-Error ("gfx3d_test.exe failed with exit code " + $run.Code)
    exit 1
}
if ($run.Out -notmatch 'gfx3d_ok=true') {
    Write-Error "the program did not report gfx3d_ok=true"
    exit 1
}
Write-Output 'gfx3d OK: every available backend drew the expected pixels'
