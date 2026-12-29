param(
    [Parameter(Mandatory=$true)][string]$Markk,
    [Parameter(Mandatory=$true)][string]$WorkDir
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# MKOD 1.0.6: `ref T` parameters. A `ref T` parameter borrows the caller's
# variable: the argument has to be a place (a variable, a field or an element),
# reading the parameter yields the `T` and assigning to it writes through. Only
# the front end runs here; tests/std/ref_test.mkod runs the same semantics on
# both backends.

New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null

function Assert([bool]$cond, [string]$message) {
    if (-not $cond) { Write-Error $message; exit 1 }
}

function Invoke-Check([string]$path, [string[]]$extra = @()) {
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $Markk
    $psi.WorkingDirectory = $WorkDir
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.CreateNoWindow = $true
    $psi.Arguments = (@('check', $path) + $extra) -join ' '
    $p = New-Object System.Diagnostics.Process
    $p.StartInfo = $psi
    $null = $p.Start()
    $outTask = $p.StandardOutput.ReadToEndAsync()
    $errTask = $p.StandardError.ReadToEndAsync()
    $null = $p.WaitForExit(60000)
    return [pscustomobject]@{ Code = $p.ExitCode; Text = ($outTask.Result + $errTask.Result) }
}

function Write-Source([string]$name, [string[]]$lines) {
    $path = Join-Path $WorkDir ($name + '.mkod')
    Set-Content -Path $path -Encoding ASCII -Value $lines
    return $path
}

# 1. A temporary cannot be passed to a `ref T` parameter (MK3012).
$temporary = Write-Source 'ref_temporary' @(
    'fn bump(n: ref i32) -> void:',
    '    n = n + 1',
    '',
    'fn main() -> i32:',
    '    bump(41)',
    '    return 0')
$result = Invoke-Check $temporary
Assert ($result.Code -ne 0) 'bump(41) must be rejected'
Assert ($result.Text -match 'MK3012') "bump(41) should report MK3012, got: $($result.Text)"
Assert ($result.Text -match 'ref i32') "the message should name the 'ref i32' parameter: $($result.Text)"

# 2. A computed value cannot be passed either.
$expression = Write-Source 'ref_expression' @(
    'fn bump(n: ref i32) -> void:',
    '    n = n + 1',
    '',
    'fn main() -> i32:',
    '    var x = 1',
    '    bump(x + 1)',
    '    return x')
$result = Invoke-Check $expression
Assert ($result.Code -ne 0) 'bump(x + 1) must be rejected'
Assert ($result.Text -match 'MK3012') "bump(x + 1) should report MK3012, got: $($result.Text)"

# 3. A variable of type `ref T` is not a binding (MK3017).
$binding = Write-Source 'ref_binding' @(
    'fn main() -> i32:',
    '    var x = 1',
    '    var r: ref i32 = x',
    '    return x')
$result = Invoke-Check $binding
Assert ($result.Code -ne 0) 'a `ref i32` variable must be rejected'
Assert ($result.Text -match 'MK3017') "a `ref i32` binding should report MK3017, got: $($result.Text)"

# 4. Reading and writing through a reference is accepted without --strict and
#    the variable, a field and an array element are all valid arguments.
$valid = Write-Source 'ref_valid' @(
    'struct Counter:',
    '    value: i32',
    '',
    'fn bump(n: ref i32) -> void:',
    '    n = n + 1',
    '',
    'fn grow(xs: ref [i32]) -> void:',
    '    xs.push(xs.len())',
    '',
    'fn main() -> i32:',
    '    var x = 1',
    '    bump(x)',
    '    var counter = Counter{value = 2}',
    '    bump(counter.value)',
    '    var xs: [i32]',
    '    grow(xs)',
    '    var i = 0',
    '    bump(i)',
    '    return x + counter.value + xs.len() + i')
$result = Invoke-Check $valid
Assert ($result.Code -eq 0) "a valid use of ref parameters must be accepted, got: $($result.Text)"
Assert ($result.Text -notmatch 'MK30') "no type diagnostic expected, got: $($result.Text)"

# 5. Passing a variable twice to two `ref` parameters of the same call stays a
#    strict-mode diagnostic (MK3062) and is accepted without --strict.
$twice = Write-Source 'ref_twice' @(
    'fn merge(a: ref i32, b: ref i32) -> i32:',
    '    return a + b',
    '',
    'fn main() -> i32:',
    '    var x = 1',
    '    return merge(x, x)')
$strict = Invoke-Check $twice @('--strict')
Assert ($strict.Code -ne 0) 'merge(x, x) must be rejected in strict mode'
Assert ($strict.Text -match 'MK3062') "merge(x, x) should report MK3062, got: $($strict.Text)"
$lax = Invoke-Check $twice
Assert ($lax.Code -eq 0) "merge(x, x) is accepted without --strict, got: $($lax.Text)"

Write-Output 'ref_params OK'
