param(
    [Parameter(Mandatory=$true)][string]$Markk,
    [Parameter(Mandatory=$true)][string]$WorkDir
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# MKOD 1.0.5 stage 7: separate compilation with a cache. `markk build --backend msvc`
# compiles every module of the dependency graph into its own object file and
# reuses the cached object of every module that did not change (its fingerprint
# is the hash of the module source plus the dependency closure).
#
#   * the first build compiles every module unit
#   * a rebuild without changes does nothing ("up to date")
#   * touching one module recompiles exactly that module and relinks
#   * --force recompiles everything
#   * the module cache keeps one .cpp/.obj pair per module

if (Test-Path -LiteralPath $WorkDir) { Remove-Item -LiteralPath $WorkDir -Recurse -Force }
New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null

function Assert([bool]$condition, [string]$message) {
    if (-not $condition) { Write-Error $message; exit 1 }
}

function Invoke-Markk([string[]]$arguments) {
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $Markk
    $psi.WorkingDirectory = $WorkDir
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.CreateNoWindow = $true
    $psi.Arguments = $arguments -join ' '
    $p = New-Object System.Diagnostics.Process
    $p.StartInfo = $psi
    $null = $p.Start()
    $outTask = $p.StandardOutput.ReadToEndAsync()
    $errTask = $p.StandardError.ReadToEndAsync()
    $null = $p.WaitForExit(300000)
    return [pscustomobject]@{ Code = $p.ExitCode; Text = ($outTask.Result + $errTask.Result) }
}

function Write-Project([int]$factor, [int]$seed) {
    Set-Content -Path (Join-Path $WorkDir 'util.mkod') -Encoding ASCII -Value @(
        'pub fn scale(v: i32) -> i32:',
        "    return v * $factor")
    Set-Content -Path (Join-Path $WorkDir 'main.mkod') -Encoding ASCII -Value @(
        'import util',
        '',
        'fn main() -> i32:',
        "    let value = util.scale($seed)",
        '    if value < 0:',
        '        return 1',
        '    return 0')
}

Write-Project 2 21
$exeRelative = 'minc.exe'

$first = Invoke-Markk @('build', 'main.mkod', '--backend', 'msvc', '-o', $exeRelative, '-v')
Assert ($first.Code -eq 0) "first build failed: $($first.Text)"
Assert ($first.Text -match 'compiled 2 of 2 module unit') "first build should compile both modules: $($first.Text)"
Assert ($first.Text -match 'reused 0 cached object') "first build must not reuse objects: $($first.Text)"
$exe = Join-Path $WorkDir $exeRelative
Assert (Test-Path -LiteralPath $exe) 'the executable was not produced'
& $exe
Assert ($LASTEXITCODE -eq 0) "minc.exe exit code $LASTEXITCODE"

# A rebuild without changes is a no-op.
$second = Invoke-Markk @('build', 'main.mkod', '--backend', 'msvc', '-o', $exeRelative, '-v')
Assert ($second.Code -eq 0) "second build failed: $($second.Text)"
Assert ($second.Text -match 'up to date') "an unchanged program must be up to date: $($second.Text)"

# Changing only the imported module recompiles one unit and reuses the other.
Write-Project 3 21
$third = Invoke-Markk @('build', 'main.mkod', '--backend', 'msvc', '-o', $exeRelative, '-v')
Assert ($third.Code -eq 0) "third build failed: $($third.Text)"
Assert ($third.Text -match 'compiled 1 of 2 module unit') "only the changed module should recompile: $($third.Text)"
Assert ($third.Text -match 'reused 1 cached object') "the unchanged module object should be reused: $($third.Text)"

# Changing the root module recompiles only the root.
Set-Content -Path (Join-Path $WorkDir 'main.mkod') -Encoding ASCII -Value @(
    'import util',
    '',
    'fn main() -> i32:',
    '    let value = util.scale(10)',
    '    if value < 0:',
    '        return 1',
    '    return 0')
$fourth = Invoke-Markk @('build', 'main.mkod', '--backend', 'msvc', '-o', $exeRelative, '-v')
Assert ($fourth.Code -eq 0) "fourth build failed: $($fourth.Text)"
Assert ($fourth.Text -match 'compiled 1 of 2 module unit') "only the root should recompile: $($fourth.Text)"
Assert ($fourth.Text -match 'reused 1 cached object') "the dependency object should be reused: $($fourth.Text)"

# --force compiles every unit again.
$forced = Invoke-Markk @('build', 'main.mkod', '--backend', 'msvc', '-o', $exeRelative, '-v', '--force')
Assert ($forced.Code -eq 0) "forced build failed: $($forced.Text)"
Assert ($forced.Text -match 'compiled 2 of 2 module unit') "--force must recompile every module: $($forced.Text)"

# The cache holds one object file per module, the stale fingerprints are pruned.
$objects = @(Get-ChildItem -Path (Join-Path $WorkDir '.mkod-cache\mods') -Filter '*.obj')
Assert ($objects.Count -eq 2) "expected 2 cached objects (one per module), found $($objects.Count)"
$cppUnits = @(Get-ChildItem -Path (Join-Path $WorkDir '.mkod-cache\mods') -Filter '*.cpp')
Assert ($cppUnits.Count -eq 2) "expected 2 generated units, found $($cppUnits.Count)"

# `--emit-cpp` still writes the whole-program translation unit.
$emitted = Invoke-Markk @('build', 'main.mkod', '--backend', 'msvc', '--emit-cpp', '-o', $exeRelative)
Assert ($emitted.Code -eq 0) "--emit-cpp build failed: $($emitted.Text)"
Assert (Test-Path -LiteralPath (Join-Path $WorkDir '.mkod-cache\main.gen.cpp')) '--emit-cpp did not write the whole-program unit'

Write-Output 'incremental OK: per-module objects, cache reuse, --force, pruned cache, --emit-cpp'
