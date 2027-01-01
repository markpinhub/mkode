param(
    [Parameter(Mandatory=$true)][string]$Markk,
    [Parameter(Mandatory=$true)][string]$WorkDir
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# The version the map header carries is the compiler's own, so a version bump
# needs no edit here.
$markkVersion = ''
if (((& $Markk --version 2>&1 | Out-String) -match 'MarkK ([0-9]+\.[0-9]+\.[0-9]+)')) {
    $markkVersion = $Matches[1]
}
if (-not $markkVersion) { throw "cannot read the version of $Markk" }

New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null
$cache = Join-Path $WorkDir 'cache'

$program = @(
    'fn boom(n: i32) -> i32:',
    '    let xs = [1, 2, 3]',
    '    return xs[n]',
    '',
    'fn main() -> i32:',
    '    return boom(7)'
)
$source = Join-Path $WorkDir 'debug.mkod'
Set-Content -Path $source -Encoding ASCII -Value $program

function Assert([bool]$cond, [string]$message) {
    if (-not $cond) { Write-Error $message; exit 1 }
}

function Invoke-Captured([string]$exe, [string]$cwd) {
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $exe
    $psi.WorkingDirectory = $cwd
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.CreateNoWindow = $true
    $p = New-Object System.Diagnostics.Process
    $p.StartInfo = $psi
    $null = $p.Start()
    $outTask = $p.StandardOutput.ReadToEndAsync()
    $errTask = $p.StandardError.ReadToEndAsync()
    $null = $p.WaitForExit(60000)
    return [pscustomobject]@{ Code = $p.ExitCode; Out = $outTask.Result; Err = $errTask.Result }
}

$exe = Join-Path $WorkDir 'debug.exe'
& $Markk build $source -o $exe --cache-dir $cache --backend=native --force -g -q
if ($LASTEXITCODE -ne 0) { throw "debug build failed with exit code $LASTEXITCODE" }

$mapPath = [IO.Path]::ChangeExtension($exe, '.mkodmap')
Assert (Test-Path -LiteralPath $mapPath) "the -g build did not write $mapPath"
$map = Get-Content -LiteralPath $mapPath
Assert ($map[0] -eq "MKODMAP $markkVersion") "unexpected map header '$($map[0])'"
Assert (@($map | Where-Object { $_ -like 'fn boom 0x*' }).Count -eq 1) "map has no function boundary for boom"
Assert (@($map | Where-Object { $_ -like 'fn main 0x*' }).Count -eq 1) "map has no function boundary for main"
Assert (@($map | Where-Object { $_ -like 'str 0x*' }).Count -ge 1) "map has no string table entries"
Assert ($map[-1] -eq 'end') "map is not terminated by 'end'"

$r = Invoke-Captured $exe $WorkDir
Assert ($r.Err.Contains('MKOD panic: array index out of range')) "panic first line missing: [$($r.Err)]"
Assert ($r.Err -match '  at .*debug\.mkod:3:\d+ in fn boom') "panic location line missing: [$($r.Err)]"
Assert ($r.Err.Contains('call stack:')) "-g panic has no call stack: [$($r.Err)]"
Assert ($r.Err -match 'at fn boom' -and $r.Err -match 'at fn main') "call stack misses frames: [$($r.Err)]"

Write-Output 'debug_map OK: .mkodmap with fn/str entries and a -g panic call stack'
exit 0
