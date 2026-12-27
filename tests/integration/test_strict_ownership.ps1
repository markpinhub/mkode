param(
    [Parameter(Mandatory=$true)][string]$Markk,
    [Parameter(Mandatory=$true)][string]$WorkDir
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# MKOD 1.0.5 stage 6: `markk check --strict` reports MK3060 / MK3061 / MK3062 and
# the same sources stay valid without the option. Only the front end runs, so no
# backend or linker is needed.

New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null

function Assert([bool]$cond, [string]$message) {
    if (-not $cond) { Write-Error $message; exit 1 }
}

function Invoke-Check([string]$path, [string[]]$extra, [string]$inDir = $WorkDir) {
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $Markk
    $psi.WorkingDirectory = $inDir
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

$cases = @(
    @{ Name = 'escape_return'; Code = 'MK3060'; Lines = @(
        'fn bad() -> ptr i32:',
        '    let x = 1',
        '    return &x',
        '',
        'fn main() -> i32:',
        '    return 0') },
    @{ Name = 'escape_closure'; Code = 'MK3060'; Lines = @(
        'fn bad() -> i32:',
        '    let x = 1',
        '    let p = &x',
        '    let f = fn() -> ptr i32: p',
        '    let q = f()',
        '    if q == null:',
        '        return 1',
        '    return 0',
        '',
        'fn main() -> i32:',
        '    return 0') },
    @{ Name = 'use_after_delete'; Code = 'MK3061'; Lines = @(
        'struct Node:',
        '    v: i32',
        '',
        'fn bad() -> i32:',
        '    let n = new Node{ v = 1 }',
        '    if n == null:',
        '        return 1',
        '    delete n',
        '    return n.v',
        '',
        'fn main() -> i32:',
        '    return 0') },
    @{ Name = 'borrow_twice'; Code = 'MK3062'; Lines = @(
        'fn merge(a: ref i32, b: ref i32) -> i32:',
        '    let t: i32 = a',
        '    let u: i32 = b',
        '    return t + u',
        '',
        'fn bad(x: ref i32) -> i32:',
        '    return merge(x, x)',
        '',
        'fn main() -> i32:',
        '    return 0') }
)

foreach ($case in $cases) {
    $source = Join-Path $WorkDir ($case.Name + '.mkod')
    Set-Content -Path $source -Encoding ASCII -Value $case.Lines

    $strict = Invoke-Check $source @('--strict')
    Assert ($strict.Code -ne 0) "$($case.Name): --strict should have failed"
    Assert ($strict.Text -match $case.Code) "$($case.Name): expected $($case.Code) in the strict output"
    Assert ($strict.Text -notmatch 'MK30(?!6[012])') "$($case.Name): unexpected diagnostic in the strict output"

    $lax = Invoke-Check $source @()
    Assert ($lax.Code -eq 0) "$($case.Name): without --strict the program must be accepted"
    Assert ($lax.Text -notmatch $case.Code) "$($case.Name): $($case.Code) must only be reported in strict mode"
}

# A program that keeps every pointer inside its frame stays clean in strict mode.
$clean = Join-Path $WorkDir 'clean.mkod'
Set-Content -Path $clean -Encoding ASCII -Value @(
    'struct Node:',
    '    v: i32',
    '',
    'fn peek(t: ptr i32) -> i32:',
    '    if t == null:',
    '        return 0',
    '    return *t',
    '',
    'fn read_with_defer() -> i32:',
    '    let n = new Node{ v = 5 }',
    '    if n == null:',
    '        return 0',
    '    defer delete n',
    '    return n.v',
    '',
    'fn main() -> i32:',
    '    let x = 1',
    '    let a = peek(&x)',
    '    let n = new Node{ v = a }',
    '    if n == null:',
    '        return 1',
    '    let v = n.v + read_with_defer()',
    '    delete n',
    '    return v')
$ok = Invoke-Check $clean @('--strict')
Assert ($ok.Code -eq 0) "clean.mkod should pass --strict, got: $($ok.Text)"

# MKOD 1.0.5 stage 6: mkod.json can turn the checks on for the whole project
# (`"strict": true`). `markk check` without a file uses the project file.
$proj = Join-Path $WorkDir 'strictproj'
New-Item -ItemType Directory -Force -Path $proj | Out-Null
Copy-Item -Path (Join-Path $WorkDir 'escape_return.mkod') -Destination (Join-Path $proj 'main.mkod') -Force
Set-Content -Path (Join-Path $proj 'mkod.json') -Encoding ASCII -Value @(
    '{',
    '  "name": "strictproj",',
    '  "entry": "main.mkod",',
    '  "strict": true',
    '}')

$inProject = Invoke-Check '' @() $proj
Assert ($inProject.Code -ne 0) 'mkod.json strict=true should reject the escape'
Assert ($inProject.Text -match 'MK3060') "mkod.json strict=true should report MK3060, got: $($inProject.Text)"

Set-Content -Path (Join-Path $proj 'mkod.json') -Encoding ASCII -Value @(
    '{',
    '  "name": "strictproj",',
    '  "entry": "main.mkod",',
    '  "strict": false',
    '}')
$looseProject = Invoke-Check '' @() $proj
Assert ($looseProject.Code -eq 0) "mkod.json strict=false must accept the program, got: $($looseProject.Text)"

Set-Content -Path (Join-Path $proj 'mkod.json') -Encoding ASCII -Value @(
    '{',
    '  "name": "strictproj",',
    '  "entry": "main.mkod",',
    '  "strict": "yes"',
    '}')
$badProject = Invoke-Check '' @() $proj
Assert ($badProject.Code -ne 0) 'a non-boolean strict must be rejected'
Assert ($badProject.Text -match 'MK6009') "a non-boolean strict should be MK6009, got: $($badProject.Text)"

# The command line flag still works next to the project file.
Set-Content -Path (Join-Path $proj 'mkod.json') -Encoding ASCII -Value @(
    '{',
    '  "name": "strictproj",',
    '  "entry": "main.mkod"',
    '}')
$flagInProject = Invoke-Check '' @('--strict') $proj
Assert ($flagInProject.Code -ne 0) '--strict in a project directory should reject the escape'
Assert ($flagInProject.Text -match 'MK3060') "--strict in a project directory should report MK3060: $($flagInProject.Text)"

Write-Output 'strict_ownership OK'
