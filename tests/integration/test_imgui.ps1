param(
    [Parameter(Mandatory=$true)][string]$Markk,
    [Parameter(Mandatory=$true)][string]$WorkDir
)

# test_imgui.ps1 - std.imgui end to end (MKOD 1.0.7).
#
# Builds tests\graphics\imgui_test.mkod, which attaches Dear ImGui to an
# invisible std.gfx3d device on every backend that can start (Direct3D 11,
# Direct3D 12, Vulkan, OpenGL), draws a frame with every kind of widget and
# compares the pixels read back from the target and the values passed by
# reference. Then it runs tests\graphics\imgui_stress.mkod through
# `markk run --memory-report`: a thousand frames of a panel must leave the
# allocation counters flat.

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null
$cache = Join-Path $WorkDir 'cache'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$source = Join-Path $root 'tests\graphics\imgui_test.mkod'
$stress = Join-Path $root 'tests\graphics\imgui_stress.mkod'
if (-not (Test-Path -LiteralPath $source)) { throw "missing test program: $source" }
if (-not (Test-Path -LiteralPath $stress)) { throw "missing stress program: $stress" }
$env:MKOD_STD = Join-Path $root 'std'

$exe = Join-Path $WorkDir 'imgui_test.exe'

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
    $null = $p.WaitForExit(600000)
    return [pscustomobject]@{ Code = $p.ExitCode; Out = $outTask.Result; Err = $errTask.Result }
}

$build = Invoke-Captured $Markk @('build', $source, '-o', $exe, '--cache-dir', $cache) $WorkDir
if ($build.Code -ne 0) {
    Write-Error ("imgui_test.mkod did not build:`n" + $build.Out + "`n" + $build.Err)
    exit 1
}
if (-not (Test-Path -LiteralPath $exe)) { Write-Error "the build did not produce $exe"; exit 1 }

$run = Invoke-Captured $exe @() $WorkDir
Write-Output $run.Out
if ($run.Code -ne 0) {
    Write-Output $run.Err
    Write-Error ("imgui_test.exe failed with exit code " + $run.Code)
    exit 1
}
if ($run.Out -notmatch 'imgui_ok=true') {
    Write-Error "the program did not report imgui_ok=true"
    exit 1
}

# A thousand frames of a panel: the allocation counters of the native runtime
# have to stay flat, and the working set must not grow with the frame count.
$report = Invoke-Captured $Markk @('run', $stress, '--force', '--memory-report') $WorkDir
$text = $report.Out + "`n" + $report.Err
if ($report.Code -ne 0) {
    Write-Output $text
    Write-Error ("imgui_stress.mkod failed with exit code " + $report.Code)
    exit 1
}
if ($text -notmatch 'imgui_stress_ok=true') {
    Write-Output $text
    Write-Error "the stress program did not report imgui_stress_ok=true"
    exit 1
}
if ($text -notmatch 'MKOD memory report:') {
    Write-Output $text
    Write-Error 'no memory report was printed'
    exit 1
}

function Field([string]$name) {
    $m = [regex]::Match($text, $name + ':\s+(\d+)')
    if (-not $m.Success) { Write-Output $text; Write-Error "the memory report has no '$name' line"; exit 1 }
    return [int64]$m.Groups[1].Value
}
$allocations = Field 'allocations'
$releases = Field 'releases'
$unfreed = Field 'unfreed'
$peakLive = Field 'peak live'
$peakBytes = Field 'peak working set'

# 1000 frames, each with a string built from the frame number: the objects are
# released as the loop goes, so only a handful stay alive at the end.
if ($allocations -lt 1000) { Write-Output $text; Write-Error "too few allocations: $allocations"; exit 1 }
if ($releases -lt ($allocations - 128)) {
    Write-Output $text
    Write-Error "objects were not released: $allocations allocated, $releases released"
    exit 1
}
if ($unfreed -gt 64) { Write-Output $text; Write-Error "leaked $unfreed objects over 1000 frames"; exit 1 }
if ($peakLive -gt 128) { Write-Output $text; Write-Error "peak live objects grew to $peakLive"; exit 1 }
if ($peakBytes -gt 512MB) { Write-Output $text; Write-Error "peak working set grew to $peakBytes bytes"; exit 1 }

Write-Output ("imgui OK: every available backend drew the interface; 1000 frames allocations={0} releases={1} unfreed={2} peak-live={3} peak-bytes={4}" -f `
    $allocations, $releases, $unfreed, $peakLive, $peakBytes)
