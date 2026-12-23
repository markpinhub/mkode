param(
    [Parameter(Mandatory=$true)][string]$Markk,
    [Parameter(Mandatory=$true)][string]$Examples,
    [Parameter(Mandatory=$true)][string]$Tests,
    [Parameter(Mandatory=$true)][string]$WorkDir
)

# test_fmt_dir.ps1 - `markk fmt <folder>` and `--check` (MKOD 1.0.3 section 5.5).
#
# Copies examples/ and tests/ into a scratch folder (the repository itself is
# never modified) and verifies:
#   * the first pass formats files while leaving valid MKOD source
#   * the second pass changes nothing (idempotence)
#   * `--check` accepts the formatted tree and rejects an unformatted file

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

. (Join-Path $PSScriptRoot '..\..\scripts\mkod_invoke.ps1')

function Assert-True([string]$what, [bool]$condition, [string]$detail = '') {
    if (-not $condition) { throw "$what failed. $detail" }
}

if (Test-Path -LiteralPath $WorkDir) { Remove-Item -LiteralPath $WorkDir -Recurse -Force }
New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null

function Get-TreeHash([string]$dir) {
    $lines = New-Object System.Collections.Generic.List[string]
    Get-ChildItem -LiteralPath $dir -Recurse -File -Filter '*.mkod' | Sort-Object FullName | ForEach-Object {
        $hash = (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash
        $lines.Add($_.FullName.Substring($dir.Length) + '=' + $hash)
    }
    return ($lines -join "`n")
}

function Test-Folder([string]$label, [string]$source) {
    $copy = Join-Path $WorkDir $label
    Copy-Item -LiteralPath $source -Destination $copy -Recurse
    # Remove any cached artefacts that may have travelled with the tree.
    Get-ChildItem -LiteralPath $copy -Recurse -Directory -Filter '.mkod-cache' -ErrorAction SilentlyContinue |
        Remove-Item -Recurse -Force

    $first = Invoke-CapturedNative -Exe $Markk -Arguments @('fmt', $copy)
    Assert-True "fmt $label first pass exit code" ($first.ExitCode -eq 0) $first.Output
    $firstHash = Get-TreeHash $copy

    $second = Invoke-CapturedNative -Exe $Markk -Arguments @('fmt', $copy)
    Assert-True "fmt $label second pass exit code" ($second.ExitCode -eq 0) $second.Output
    if ($second.Output -notmatch '0 formatted') {
        throw "fmt $label second pass was not a no-op:`n$($second.Output)"
    }
    $secondHash = Get-TreeHash $copy
    if ($firstHash -ne $secondHash) { throw "fmt $label is not idempotent (hashes differ after the second pass)" }

    $check = Invoke-CapturedNative -Exe $Markk -Arguments @('fmt', '--check', $copy)
    Assert-True "fmt --check $label exit code" ($check.ExitCode -eq 0) $check.Output
}

Test-Folder 'examples' $Examples
Test-Folder 'tests' $Tests

# `--check` must reject an unformatted file and leave it untouched.
$lone = Join-Path $WorkDir 'lone'
New-Item -ItemType Directory -Force -Path $lone | Out-Null
$loneFile = Join-Path $lone 'messy.mkod'
[System.IO.File]::WriteAllText($loneFile, "fn main() -> i32:`r`n`tvar x = 1   `r`n`treturn x`r`n")
$before = (Get-FileHash -LiteralPath $loneFile -Algorithm SHA256).Hash
$check = Invoke-CapturedNative -Exe $Markk -Arguments @('fmt', '--check', $lone)
Assert-True 'fmt --check on an unformatted folder fails' ($check.ExitCode -ne 0) $check.Output
Assert-True '--check must not modify the file' ((Get-FileHash -LiteralPath $loneFile -Algorithm SHA256).Hash -eq $before)
$fix = Invoke-CapturedNative -Exe $Markk -Arguments @('fmt', $lone)
Assert-True 'fmt on an unformatted folder succeeds' ($fix.ExitCode -eq 0) $fix.Output
$after = Invoke-CapturedNative -Exe $Markk -Arguments @('fmt', '--check', $lone)
Assert-True 'fmt --check passes after formatting' ($after.ExitCode -eq 0) $after.Output
$text = [System.IO.File]::ReadAllText($loneFile)
Assert-True 'CRLF converted to LF' ($text -notmatch "`r") $text
Assert-True 'tab converted to spaces' ($text -match "`n    var x = 1`n") $text

Write-Output 'fmt dir OK: folder formatting, --check and idempotence on examples and tests'
