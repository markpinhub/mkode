param(
    [Parameter(Mandatory=$true)][string]$Markk,
    [Parameter(Mandatory=$true)][string]$Fixtures
)

# test_suggestions.ps1 - checks the "Did you mean ...?" hints (MKOD 1.0.3 5.2).
# MK3003 (unknown identifier / function), MK3004 (unknown type), MK3008 (no
# such field) and MK3018 (no such method) must name the closest declaration.

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

. (Join-Path $PSScriptRoot '..\..\scripts\mkod_invoke.ps1')

$fixture = Join-Path $Fixtures 'suggest_bad.mkod'
if (-not (Test-Path -LiteralPath $fixture)) { throw "missing fixture: $fixture" }

$r = Invoke-CapturedNative -Exe $Markk -Arguments @('check', $fixture)
if ($r.ExitCode -eq 0) { throw "suggest_bad.mkod must not compile`n$($r.Output)" }
$output = $r.Output

$expect = @(
    @{ Code = 'MK3008'; Needle = "has no field 'xx'" },
    @{ Code = 'MK3008'; Needle = "has no field 'yy'" },
    @{ Code = 'MK3004'; Needle = "Unknown type 'Piont'" },
    @{ Code = 'MK3003'; Needle = "Unknown identifier 'totl'" },
    @{ Code = 'MK3003'; Needle = "Unknown function 'print_lin'" },
    @{ Code = 'MK3018'; Needle = "has no method 'pu'" },
    @{ Code = 'MK3018'; Needle = "has no method 'uppr'" }
)
foreach ($e in $expect) {
    if ($output -notmatch [regex]::Escape($e.Needle)) {
        throw "expected diagnostic $($e.Code) '$($e.Needle)' missing:`n$output"
    }
}

# Every diagnostic above must carry a "Did you mean '...'?" suggestion.
$pairs = @(
    @{ Needle = "has no field 'xx'"; Hit = "Did you mean 'x'?" },
    @{ Needle = "has no field 'yy'"; Hit = "Did you mean 'y'?" },
    @{ Needle = "Unknown type 'Piont'"; Hit = "Did you mean 'Point'?" },
    @{ Needle = "Unknown identifier 'totl'"; Hit = "Did you mean 'total'?" },
    @{ Needle = "Unknown function 'print_lin'"; Hit = "Did you mean 'print_line'?" },
    @{ Needle = "has no method 'pu'"; Hit = "Did you mean 'put'?" },
    @{ Needle = "has no method 'uppr'"; Hit = "Did you mean 'upper'?" }
)
foreach ($p in $pairs) {
    $index = $output.IndexOf($p.Needle)
    if ($index -lt 0) { throw "missing diagnostic '$($p.Needle)'" }
    $tail = $output.Substring($index)
    $nextError = $tail.IndexOf('error MK', 1)
    $block = if ($nextError -ge 0) { $tail.Substring(0, $nextError) } else { $tail }
    if ($block -notmatch [regex]::Escape($p.Hit)) {
        throw "diagnostic '$($p.Needle)' has no suggestion '$($p.Hit)':`n$block"
    }
}

Write-Output 'suggestions OK: MK3003/MK3004/MK3008/MK3018 report Did you mean ...'
