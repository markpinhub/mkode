# sign.ps1 - optional Authenticode signing for MKOD release binaries.
# Signs every .exe/.dll under -Path when MKOD_SIGN_CERT and MKOD_SIGN_PASSWORD
# are set; otherwise exits 0 with a SKIP message (never fails a normal build).
[CmdletBinding()]
param(
    [string]$Path,
    [string]$TimestampUrl = 'http://timestamp.digicert.com'
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$cert = $env:MKOD_SIGN_CERT
$password = $env:MKOD_SIGN_PASSWORD
if (-not $cert -or -not $password) {
    Write-Host 'SKIP: MKOD_SIGN_CERT / MKOD_SIGN_PASSWORD are not set; signing skipped.'
    exit 0
}

if (-not $Path) {
    $repoRoot = Split-Path -Parent $PSScriptRoot
    $Path = Join-Path $repoRoot 'dist'
}
if (-not (Test-Path -LiteralPath $Path)) {
    Write-Host "SKIP: signing path does not exist: $Path"
    exit 0
}

$signtool = $null
$command = Get-Command signtool.exe -ErrorAction SilentlyContinue
if ($command) { $signtool = $command.Source }
if (-not $signtool) {
    $roots = @(
        'C:\Program Files (x86)\Windows Kits\10\bin',
        'C:\Program Files\Windows Kits\10\bin'
    )
    foreach ($root in $roots) {
        if (-not (Test-Path -LiteralPath $root)) { continue }
        $candidate = Get-ChildItem -LiteralPath $root -Recurse -Filter 'signtool.exe' -File -ErrorAction SilentlyContinue |
            Where-Object { $_.FullName -match '\\x64\\signtool\.exe$' } |
            Sort-Object FullName -Descending | Select-Object -First 1
        if ($candidate) { $signtool = $candidate.FullName; break }
    }
}
if (-not $signtool) {
    throw 'signtool.exe was not found; install the Windows SDK or add signtool.exe to PATH.'
}

$files = @()
if (Test-Path -LiteralPath $Path -PathType Leaf) {
    $files = @(Get-Item -LiteralPath $Path)
} else {
    $files = @(Get-ChildItem -LiteralPath $Path -Recurse -File | Where-Object {
        $_.Extension -ieq '.exe' -or $_.Extension -ieq '.dll'
    })
}
foreach ($file in $files) {
    & $signtool sign /fd SHA256 /f $cert /p $password /tr $TimestampUrl /td SHA256 $file.FullName
    if ($LASTEXITCODE -ne 0) { throw "signtool failed for $($file.FullName)" }
    Write-Host ("signed: " + $file.FullName)
}
exit 0
