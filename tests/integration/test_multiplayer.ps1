param(
    [Parameter(Mandatory=$true)][string]$Markk,
    [Parameter(Mandatory=$true)][string]$WorkDir
)

# test_multiplayer.ps1 - std.multiplayer end to end (MKOD 1.0.7).
#
# 1. tests\std\multiplayer_test.mkod in its loopback role, built with the native
#    backend, the MSVC backend (static runtime) and the MSVC backend (runtime
#    DLL): the wire format and its validation, a server and a client in one
#    process, replication, prediction, interpolation, RPCs and a forged state
#    packet that has to be refused.
# 2. A real session with separate processes (native build): a headless dedicated
#    server, a UDP relay that drops 15 % of the datagrams and delays the rest by
#    40 ms, two clients behind the relay and a garbage sender firing nonsense at
#    the server port. The server and both clients have to come through it.

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null
$cache = Join-Path $WorkDir 'cache'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$source = Join-Path $root 'tests\std\multiplayer_test.mkod'
$env:MKOD_STD = Join-Path $root 'std'
if (-not (Test-Path -LiteralPath $source)) { throw "missing test program: $source" }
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
    $exe = Join-Path $WorkDir ("multiplayer_test_" + $name + ".exe")
    $build = Invoke-Captured $Markk (@('build', $source, '-o', $exe, '--cache-dir', $cache) + $buildArgs) $WorkDir
    if ($build.Code -ne 0) {
        Write-Error ("multiplayer_test.mkod did not build (" + $name + "):`n" + $build.Out + "`n" + $build.Err)
        exit 1
    }
    if (-not (Test-Path -LiteralPath $exe)) { Write-Error "the build did not produce $exe"; exit 1 }
    if ($name -eq 'dll' -and (Test-Path -LiteralPath $runtimeDll)) {
        Copy-Item -LiteralPath $runtimeDll -Destination $WorkDir -Force
    }
    $run = Invoke-Captured $exe @('--role', 'loopback') $WorkDir
    Write-Host ("--- loopback " + $name + " ---")
    Write-Host $run.Out
    if ($run.Err) { Write-Host $run.Err }
    if ($run.Code -ne 0) {
        Write-Error ("multiplayer_test loopback (" + $name + ") failed with exit code " + $run.Code)
        exit 1
    }
    if ($run.Out -notmatch 'multiplayer_ok=true') {
        Write-Error ("multiplayer_test loopback (" + $name + ") did not report multiplayer_ok=true")
        exit 1
    }
    return $exe
}

$native = Test-Mode 'native' @('--backend=native', '--force')
$null = Test-Mode 'msvc' @('--backend=msvc', '--link=static', '--force')
$null = Test-Mode 'dll' @('--backend=msvc', '--link=dll', '--force')

# --- a real session: server + relay (15 % loss, 40 ms) + two clients + garbage -
$serverPort = 36101
$relayPort = 36102
$logs = Join-Path $WorkDir 'session'
New-Item -ItemType Directory -Force -Path $logs | Out-Null

function Start-Role([string]$name, [string[]]$arguments) {
    $log = Join-Path $logs ($name + '.log')
    if (Test-Path -LiteralPath $log) { Remove-Item -LiteralPath $log -Force }
    return Start-Process -FilePath $native -ArgumentList $arguments -WorkingDirectory $WorkDir `
        -RedirectStandardOutput $log -PassThru -WindowStyle Hidden
}

$server = Start-Role 'server' @('--role', 'server', '--port', "$serverPort", '--seconds', '9')
Start-Sleep -Milliseconds 400
$relay = Start-Role 'relay' @('--role', 'relay', '--listen', "$relayPort", '--target', "$serverPort",
                              '--loss', '15', '--delay', '40', '--seconds', '9')
Start-Sleep -Milliseconds 400
$clientA = Start-Role 'client_a' @('--role', 'client', '--port', "$relayPort", '--name', 'A', '--seconds', '7')
$clientB = Start-Role 'client_b' @('--role', 'client', '--port', "$relayPort", '--name', 'B', '--seconds', '7')
$garbage = Start-Role 'garbage' @('--role', 'garbage', '--port', "$serverPort", '--seconds', '6')
foreach ($p in @($server, $relay, $clientA, $clientB, $garbage)) { $null = $p.WaitForExit(60000) }

function Read-Log([string]$name) {
    $path = Join-Path $logs ($name + '.log')
    if (-not (Test-Path -LiteralPath $path)) { return '' }
    return (Get-Content -LiteralPath $path -Raw)
}

$serverText = Read-Log 'server'
$relayText = Read-Log 'relay'
$clientAText = Read-Log 'client_a'
$clientBText = Read-Log 'client_b'
$garbageText = Read-Log 'garbage'
Write-Output '--- session ---'
Write-Output $serverText.Trim()
Write-Output $relayText.Trim()
Write-Output $clientAText.Trim()
Write-Output $clientBText.Trim()
Write-Output $garbageText.Trim()

if ($serverText -notmatch 'server_ok=true') { Write-Error "the dedicated server did not report server_ok=true:`n$serverText"; exit 1 }
if ($relayText -notmatch 'relay_ok=true') { Write-Error "the relay did not report relay_ok=true:`n$relayText"; exit 1 }
if ($relayText -notmatch 'dropped=[1-9]') { Write-Error "the relay dropped no packets, so the loss was not exercised:`n$relayText"; exit 1 }
if ($clientAText -notmatch 'client_ok=true') { Write-Error "client A did not report client_ok=true:`n$clientAText"; exit 1 }
if ($clientBText -notmatch 'client_ok=true') { Write-Error "client B did not report client_ok=true:`n$clientBText"; exit 1 }
if ($garbageText -notmatch 'garbage_ok=true') { Write-Error "the garbage sender did not report garbage_ok=true:`n$garbageText"; exit 1 }
if (($clientAText + $clientBText) -notmatch "lobby='MKOD Test Server'") {
    Write-Error "neither client found the game in the LAN lobby:`n$clientAText`n$clientBText"
    exit 1
}
Write-Output 'multiplayer OK: the wire format and the validation on native, msvc static and msvc dll; a dedicated server, a relay with 15 % loss and 40 ms delay, two clients behind it and garbage at the port'
