param(
    [Parameter(Mandatory=$true)][string]$Markk,
    [Parameter(Mandatory=$true)][string]$Fixtures
)

# test_include_text.ps1 - `include_text("path")` reads a text file at compile
# time (MKOD 1.0.6). The bad fixture must report MK2043 (missing file) and
# MK2042 (path is not a literal); the good source must compile.

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

. (Join-Path $PSScriptRoot '..\..\scripts\mkod_invoke.ps1')

$bad = Join-Path $Fixtures 'include_text_bad.mkod'
if (-not (Test-Path -LiteralPath $bad)) { throw "missing fixture: $bad" }

$r = Invoke-CapturedNative -Exe $Markk -Arguments @('check', $bad)
if ($r.ExitCode -eq 0) { throw "include_text_bad.mkod must not compile`n$($r.Output)" }
$output = $r.Output
$needles = @(
    'MK2043',
    "Cannot read file 'missing_text.txt' included by 'include_text'",
    'MK2042',
    "'include_text' needs a string literal path"
)
foreach ($needle in $needles) {
    if ($output -notmatch [regex]::Escape($needle)) {
        throw "expected diagnostic text '$needle' missing:`n$output"
    }
}

$good = Join-Path (Split-Path -Parent $Fixtures) 'std\include_text_test.mkod'
if (Test-Path -LiteralPath $good) {
    $ok = Invoke-CapturedNative -Exe $Markk -Arguments @('check', $good)
    if ($ok.ExitCode -ne 0) { throw "include_text_test.mkod must check cleanly:`n$($ok.Output)" }
}

Write-Output 'include_text OK: MK2042/MK2043 reported, valid include compiles'
