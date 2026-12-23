# verify_wss.ps1 - manual check of `wss://` (TLS) WebSocket support (MKOD 1.0.3
# section 6.3). UNVERIFIED by the automated tests: it needs a real TLS endpoint
# and network access, which the test machine does not have.
#
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File scripts\verify_wss.ps1 `
#       -Markk build\bin\markk.exe -Url wss://echo.websocket.events
#
# The script builds a small MKOD client with `markk build --backend=native`,
# runs it against the given URL and reports whether the TLS handshake (WinHTTP)
# and the echo round trip worked.

[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$Markk,
    [string]$Url = 'wss://echo.websocket.events',
    [string]$WorkDir,
    [int]$TimeoutMs = 30000
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

. (Join-Path $PSScriptRoot 'mkod_invoke.ps1')

$Markk = (Resolve-Path -LiteralPath $Markk).Path
if (-not $WorkDir) {
    $WorkDir = Join-Path ([System.IO.Path]::GetTempPath()) ('mkod-wss-' + [Guid]::NewGuid().ToString('N').Substring(0, 8))
}
New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null

$source = Join-Path $WorkDir 'wss_probe.mkod'
$program = @"
import std.io
import std.websocket as ws

fn main() -> i32:
    let socket = ws.WebSocket.connect("$Url", "", $TimeoutMs)
    if !socket.is_open():
        print_line("wss_open=false")
        print_line("wss_error={ws.last_error()}")
        return 1
    print_line("wss_open=true")
    socket.send_text("mkod-wss-probe")
    let reply = socket.recv_text($TimeoutMs)
    print_line("wss_reply_len={reply.len()}")
    socket.close(1000, "")
    return 0
"@
[System.IO.File]::WriteAllText($source, $program)

$exe = Join-Path $WorkDir 'wss_probe.exe'
$build = Invoke-CapturedNative -Exe $Markk -Arguments @('build', $source, '-o', $exe, '--backend=native', '--force')
if ($build.ExitCode -ne 0) {
    Write-Host $build.Output
    throw "building the wss probe failed (exit $($build.ExitCode))"
}

$run = Invoke-CapturedNative -Exe $exe -Arguments @()
Write-Host $run.Output
if ($run.ExitCode -ne 0) {
    Write-Host "wss:// check FAILED against $Url (exit $($run.ExitCode))"
    exit 1
}
Write-Host "wss:// check OK against $Url"
exit 0
