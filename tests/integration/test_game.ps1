param(
    [Parameter(Mandatory=$true)][string]$Markk,
    [Parameter(Mandatory=$true)][string]$WorkDir
)

# test_game.ps1 - the two-player 3D game of MKOD 1.0.7 end to end.
#
# Builds examples\game_two_players.mkod with the native backend and runs it
# twice: a host (the server and player 1 in one window) and a join (player 2,
# connected over ENet, walking with --auto). The host has to see the inputs of
# the join and stamp snapshots, and the join has to receive snapshots and stay
# in sync.

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null
$cache = Join-Path $WorkDir 'cache'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$source = Join-Path $root 'examples\game_two_players.mkod'
$env:MKOD_STD = Join-Path $root 'std'
if (-not (Test-Path -LiteralPath $source)) { throw "missing game: $source" }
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

$exe = Join-Path $WorkDir 'game_two_players.exe'
$build = Invoke-Captured $Markk (@('build', $source, '-o', $exe, '--cache-dir', $cache,
                                   '--backend=native', '--force')) $WorkDir
if ($build.Code -ne 0) {
    Write-Error ("game_two_players.mkod did not build:`n" + $build.Out + "`n" + $build.Err)
    exit 1
}
if (Test-Path -LiteralPath $runtimeDll) {
    Copy-Item -LiteralPath $runtimeDll -Destination $WorkDir -Force
}

$port = 36701
$hostLog = Join-Path $WorkDir 'game_host.log'
$joinLog = Join-Path $WorkDir 'game_join.log'
foreach ($log in @($hostLog, $joinLog)) { if (Test-Path -LiteralPath $log) { Remove-Item -LiteralPath $log -Force } }
$hostProcess = Start-Process -FilePath $exe -ArgumentList @('--role', 'host', '--port', "$port", '--frames', '420') `
    -WorkingDirectory $WorkDir -RedirectStandardOutput $hostLog -PassThru -WindowStyle Hidden
Start-Sleep -Milliseconds 1200
$joinProcess = Start-Process -FilePath $exe -ArgumentList @('--role', 'join', '--port', "$port", '--frames', '260',
                                                          '--auto', '1') `
    -WorkingDirectory $WorkDir -RedirectStandardOutput $joinLog -PassThru -WindowStyle Hidden
$null = $joinProcess.WaitForExit(90000)
$null = $hostProcess.WaitForExit(90000)

$hostText = if (Test-Path -LiteralPath $hostLog) { Get-Content -LiteralPath $hostLog -Raw } else { '' }
$joinText = if (Test-Path -LiteralPath $joinLog) { Get-Content -LiteralPath $joinLog -Raw } else { '' }
Write-Output '--- host ---'
Write-Output $hostText.Trim()
Write-Output '--- join ---'
Write-Output $joinText.Trim()

if ($hostText -notmatch 'host: \d+ frames, 7 drawn') { Write-Error "the host did not draw the scene:`n$hostText"; exit 1 }
if ($hostText -notmatch '(\d+) snapshots' -or [int]$Matches[1] -le 0) {
    Write-Error "the host stamped no snapshots:`n$hostText"; exit 1
}
if ($hostText -notmatch '(\d+) inputs' -or [int]$Matches[1] -le 0) {
    Write-Error "the host never got an input from the join:`n$hostText"; exit 1
}
if ($joinText -notmatch 'join: welcomed as player') { Write-Error "the join was not welcomed:`n$joinText"; exit 1 }
if ($joinText -notmatch '(\d+) snapshots' -or [int]$Matches[1] -le 0) {
    Write-Error "the join received no snapshots:`n$joinText"; exit 1
}
Write-Output 'game OK: a host (server + player 1) and a join (player 2) played the arena, the inputs of the join reached the host and the snapshots came back'
