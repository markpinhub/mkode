param(
    [Parameter(Mandatory=$true)][string]$Markk,
    [Parameter(Mandatory=$true)][string]$WorkDir
)

# test_templates.ps1 - mkod.json project file and `markk new --template` (MKOD
# 1.0.3 sections 5.3 and 5.4).
#
#   * every template scaffolds a project with mkod.json
#   * `markk build` / `markk run` without arguments use mkod.json
#   * explicit command line options win over the project file
#   * a broken mkod.json fails with MK6009 and a readable message

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

. (Join-Path $PSScriptRoot '..\..\scripts\mkod_invoke.ps1')

function Assert-True([string]$what, [bool]$condition, [string]$detail = '') {
    if (-not $condition) { throw "$what failed. $detail" }
}

if (Test-Path -LiteralPath $WorkDir) { Remove-Item -LiteralPath $WorkDir -Recurse -Force }
New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null

function New-Project([string]$name, [string]$template) {
    $newArgs = @('new', $name)
    if ($template) { $newArgs += @('--template', $template) }
    Push-Location -LiteralPath $WorkDir
    try {
        $r = Invoke-CapturedNative -Exe $Markk -Arguments $newArgs
    } finally {
        Pop-Location
    }
    if ($r.ExitCode -ne 0) { throw "markk new $name failed (exit $($r.ExitCode)):`n$($r.Output)" }
    $dir = Join-Path $WorkDir $name
    Assert-True "mkod.json for $name" (Test-Path -LiteralPath (Join-Path $dir 'mkod.json'))
    Assert-True "src/main.mkod for $name" (Test-Path -LiteralPath (Join-Path $dir 'src/main.mkod'))
    return $dir
}

# --- 1. the four templates build and run through mkod.json -----------------
$cases = @(
    @{ Template = 'console'; Name = 'app_console'; Expect = 'Hello from app_console!' },
    @{ Template = 'gui';     Name = 'app_gui';     Expect = 'window=true' },
    @{ Template = 'http';    Name = 'app_http';    Expect = 'status=200' },
    @{ Template = 'lib';     Name = 'app_lib';     Expect = 'Hello, app_lib!' }
)
foreach ($case in $cases) {
    $dir = New-Project $case.Name $case.Template
    Push-Location -LiteralPath $dir
    try {
        $build = Invoke-CapturedNative -Exe $Markk -Arguments @('build')
        if ($build.ExitCode -ne 0) {
            throw "markk build (no args) for $($case.Template) failed:`n$($build.Output)"
        }
        $exe = Join-Path $dir ($case.Name + '.exe')
        Assert-True "exe for $($case.Template)" (Test-Path -LiteralPath $exe) $build.Output
        $run = Invoke-CapturedNative -Exe $exe -Arguments @()
        if ($run.ExitCode -ne 0) {
            throw "$($case.Template) program exited $($run.ExitCode):`n$($run.Output)"
        }
        if ($run.Output -notmatch [regex]::Escape($case.Expect)) {
            throw "$($case.Template) output misses '$($case.Expect)':`n$($run.Output)"
        }
    } finally {
        Pop-Location
    }
}

# --- 2. explicit command line options win over mkod.json -------------------
$consoleDir = Join-Path $WorkDir 'app_console'
Push-Location -LiteralPath $consoleDir
try {
    $override = Invoke-CapturedNative -Exe $Markk -Arguments @('build', '-o', 'custom.exe', '--force')
    if ($override.ExitCode -ne 0) { throw "markk build -o custom.exe failed:`n$($override.Output)" }
    Assert-True 'CLI -o override' (Test-Path -LiteralPath (Join-Path $consoleDir 'custom.exe'))
} finally {
    Pop-Location
}

# --- 3. a broken mkod.json fails with MK6009 --------------------------------
function Assert-BadProject([string]$label, [string]$json, [string]$needle) {
    $proj = Join-Path $WorkDir ("bad_" + $label)
    New-Item -ItemType Directory -Force -Path (Join-Path $proj 'src') | Out-Null
    [System.IO.File]::WriteAllText((Join-Path $proj 'src\main.mkod'),
        "import std.io`n`nfn main() -> i32:`n    print_line(`"hi`")`n    return 0`n")
    [System.IO.File]::WriteAllText((Join-Path $proj 'mkod.json'), $json)
    Push-Location -LiteralPath $proj
    try {
        $r = Invoke-CapturedNative -Exe $Markk -Arguments @('build')
        if ($r.ExitCode -eq 0) { throw "mkod.json ($label) must fail:`n$($r.Output)" }
        if ($r.Output -notmatch 'MK6009') { throw "mkod.json ($label) misses MK6009:`n$($r.Output)" }
        if ($r.Output -notmatch [regex]::Escape($needle)) {
            throw "mkod.json ($label) message misses '$needle':`n$($r.Output)"
        }
    } finally {
        Pop-Location
    }
}

Assert-BadProject 'unknown_key' '{ "entry": "src/main.mkod", "outpt": "x.exe" }' "unknown key 'outpt'"
Assert-BadProject 'no_entry' '{ "output": "x.exe" }' "'entry' is required"
Assert-BadProject 'bad_backend' '{ "entry": "src/main.mkod", "backend": "llvm" }' "unknown backend 'llvm'"
Assert-BadProject 'missing_entry_file' '{ "entry": "src/nope.mkod" }' "does not exist"
Assert-BadProject 'bad_json' '{ "entry": ' 'expected a value'
Assert-BadProject 'bad_strict' '{ "entry": "src/main.mkod", "strict": "yes" }' "'strict' must be true or false"

Write-Output 'templates OK: mkod.json drives build/run, CLI wins, MK6009 on bad projects'
