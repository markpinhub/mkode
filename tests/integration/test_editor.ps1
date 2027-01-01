param(
    [Parameter(Mandatory=$true)][string]$Markk,
    [Parameter(Mandatory=$true)][string]$WorkDir
)

# test_editor.ps1 - the editor of MKOD 1.0.7 end to end.
#
# 1. tests\std\editor_test.mkod on native, MSVC static and MSVC DLL: the
#    document behind the editor (selection, transforms, components, parenting,
#    deleting, model import, play mode, save/load, prefab export) without a
#    window.
# 2. examples\editor.mkod --frames 12 with the native backend: the Dear ImGui
#    editor really opens a window, draws its panels and closes again.

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null
$cache = Join-Path $WorkDir 'cache'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$source = Join-Path $root 'tests\std\editor_test.mkod'
$app = Join-Path $root 'examples\editor.mkod'
$data = Join-Path $root 'tests\std\data'
$env:MKOD_STD = Join-Path $root 'std'
if (-not (Test-Path -LiteralPath $source)) { throw "missing test program: $source" }
if (-not (Test-Path -LiteralPath $app)) { throw "missing editor program: $app" }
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
    $exe = Join-Path $WorkDir ("editor_test_" + $name + ".exe")
    $build = Invoke-Captured $Markk (@('build', $source, '-o', $exe, '--cache-dir', $cache) + $buildArgs) $WorkDir
    if ($build.Code -ne 0) {
        Write-Error ("editor_test.mkod did not build (" + $name + "):`n" + $build.Out + "`n" + $build.Err)
        exit 1
    }
    if (-not (Test-Path -LiteralPath $exe)) { Write-Error "the build did not produce $exe"; exit 1 }
    $work = Join-Path $WorkDir ('work_' + $name)
    New-Item -ItemType Directory -Force -Path $work | Out-Null
    if ($name -eq 'dll' -and (Test-Path -LiteralPath $runtimeDll)) {
        Copy-Item -LiteralPath $runtimeDll -Destination $WorkDir -Force
    }
    $run = Invoke-Captured $exe @('--data', $data, '--work', $work) $WorkDir
    Write-Output ("--- editor document " + $name + " ---")
    Write-Output $run.Out
    if ($run.Err) { Write-Output $run.Err }
    if ($run.Code -ne 0) {
        Write-Error ("editor_test (" + $name + ") failed with exit code " + $run.Code)
        exit 1
    }
    if ($run.Out -notmatch 'editor_ok=true') {
        Write-Error ("editor_test (" + $name + ") did not report editor_ok=true")
        exit 1
    }
}

Test-Mode 'native' @('--backend=native', '--force')
Test-Mode 'msvc' @('--backend=msvc', '--link=static', '--force')
Test-Mode 'dll' @('--backend=msvc', '--link=dll', '--force')

# --- the editor itself: a window, the panels and a clean exit ----------------
$editor = Join-Path $WorkDir 'editor.exe'
$build = Invoke-Captured $Markk @('build', $app, '-o', $editor, '--cache-dir', $cache,
                                  '--backend=native', '--force') $WorkDir
if ($build.Code -ne 0) {
    Write-Error ("examples\editor.mkod did not build:`n" + $build.Out + "`n" + $build.Err)
    exit 1
}
$run = Invoke-Captured $editor @('--frames', '12') $WorkDir
Write-Output '--- editor window ---'
Write-Output $run.Out
if ($run.Err) { Write-Output $run.Err }
if ($run.Code -ne 0) {
    Write-Error ("the editor exited with code " + $run.Code)
    exit 1
}
if ($run.Out -notmatch 'editor: 12 frames') {
    Write-Error ("the editor did not report its frames:`n" + $run.Out)
    exit 1
}
Write-Output 'editor OK: the document on native, msvc static and msvc dll, and the Dear ImGui editor opening its window and drawing 12 frames'
