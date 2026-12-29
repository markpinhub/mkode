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
        '    return 0') },
    # MKOD 1.0.6 stage 2: the shapes that keep a heap object alive.
    @{ Name = 'leak_address'; Code = 'MK3063'; Lines = @(
        'fn take(p: ptr str) -> i32:',
        '    if p == null:',
        '        return 0',
        '    return 1',
        '',
        'fn bad() -> i32:',
        '    let s = "a" + "b"',
        '    return take(&s)',
        '',
        'fn main() -> i32:',
        '    return 0') },
    @{ Name = 'leak_raw_arg'; Code = 'MK3063'; Lines = @(
        'fn raw(p: ptr u8) -> i32:',
        '    if p == null:',
        '        return 0',
        '    return 1',
        '',
        'fn bad() -> i32:',
        '    let s = "c" + "d"',
        '    return raw(s)',
        '',
        'fn main() -> i32:',
        '    return 0') },
    @{ Name = 'leak_closure_result'; Code = 'MK3064'; Lines = @(
        'fn bad() -> i32:',
        '    let f = fn() -> str: "x" + "y"',
        '    let s = f()',
        '    return s.len()',
        '',
        'fn main() -> i32:',
        '    return 0') },
    @{ Name = 'leak_global'; Code = 'MK3065'; Lines = @(
        'var names: [str]',
        '',
        'fn main() -> i32:',
        '    names.push("a")',
        '    return names.len()') },
    # MKOD 1.0.6 stage 2: a binding handed over with move() is empty afterwards.
    @{ Name = 'use_after_move'; Code = 'MK3066'; Lines = @(
        'fn main() -> i32:',
        '    let a = "x" + "y"',
        '    let b = move(a)',
        '    return a.len() + b.len()') },
    @{ Name = 'double_move'; Code = 'MK3066'; Lines = @(
        'fn main() -> i32:',
        '    let a = "x" + "y"',
        '    let b = move(a)',
        '    let c = move(a)',
        '    return b.len() + c.len()') }
)

foreach ($case in $cases) {
    $source = Join-Path $WorkDir ($case.Name + '.mkod')
    Set-Content -Path $source -Encoding ASCII -Value $case.Lines

    $strict = Invoke-Check $source @('--strict')
    Assert ($strict.Code -ne 0) "$($case.Name): --strict should have failed"
    Assert ($strict.Text -match $case.Code) "$($case.Name): expected $($case.Code) in the strict output"
    Assert ($strict.Text -notmatch 'MK30(?!6[0-6])') "$($case.Name): unexpected diagnostic in the strict output"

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

# MKOD 1.0.6 stage 2: a program that builds and drops heap objects the way the
# ownership model releases them stays clean - a string binding, a string builtin,
# a struct with an owning field, an array of strings, a closure that returns a
# number and a `new` object that `delete` releases.
$cleanOwned = Join-Path $WorkDir 'clean_owned.mkod'
Set-Content -Path $cleanOwned -Encoding ASCII -Value @(
    'struct Item:',
    '    name: str',
    '    count: i32',
    '',
    'fn describe(i: i32) -> str:',
    '    let text = "item " + i as str',
    '    return text',
    '',
    'fn main() -> i32:',
    '    var total = 0',
    '    for i in 1..10:',
    '        let s = describe(i)',
    '        total = total + s.len()',
    '        let trimmed = "  padded  ".trim()',
    '        total = total + trimmed.len()',
    '        let item = Item{name = "n" + i as str, count = i}',
    '        total = total + item.name.len()',
    '        var xs: [str]',
    '        xs.push(s)',
    '        total = total + xs.len()',
    '        let double = fn() -> i32: i * 2',
    '        total = total + double()',
    '    let node = new Item{name = "x" + "y", count = 1}',
    '    if node == null:',
    '        return 1',
    '    node.count = 2',
    '    delete node',
    '    return total')
$okOwned = Invoke-Check $cleanOwned @('--strict')
Assert ($okOwned.Code -eq 0) "clean_owned.mkod should pass --strict, got: $($okOwned.Text)"

# MKOD 1.0.6 stage 2: handing a binding over with move() once and then using
# only the destination is clean in strict mode.
$cleanMove = Join-Path $WorkDir 'clean_move.mkod'
Set-Content -Path $cleanMove -Encoding ASCII -Value @(
    'struct Item:',
    '    name: str',
    '    qty: i32',
    '',
    'fn build(tag: str) -> str:',
    '    let text = "tag " + tag',
    '    return move(text)',
    '',
    'fn main() -> i32:',
    '    let a = "x" + "y"',
    '    let b = move(a)',
    '    let item = Item{name = "n" + "1", qty = 2}',
    '    let name = move(item.name)',
    '    let made = build("t")',
    '    return b.len() + name.len() + made.len() + item.qty')
$okMove = Invoke-Check $cleanMove @('--strict')
Assert ($okMove.Code -eq 0) "clean_move.mkod should pass --strict, got: $($okMove.Text)"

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
