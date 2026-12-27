param(
    [Parameter(Mandatory=$true)][string]$Markk,
    [Parameter(Mandatory=$true)][string]$WorkDir
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null
$cache = Join-Path $WorkDir 'cache'

$program = @(
    'fn boom(n: i32) -> i32:',
    '    let xs = [1, 2, 3]',
    '    return xs[n]',
    '',
    'fn main() -> i32:',
    '    let x = 10',
    '    let y = 0',
    '    if x > 5:',
    '        let z = x / y',
    '        return z',
    '    return boom(7)'
)
$source = Join-Path $WorkDir 'panic.mkod'
Set-Content -Path $source -Encoding ASCII -Value $program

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

function Assert([bool]$cond, [string]$message) {
    if (-not $cond) { Write-Error $message; exit 1 }
}

$backends = @('native', 'msvc')
$results = @{}
foreach ($backend in $backends) {
    $exe = Join-Path $WorkDir ("panic_" + $backend + ".exe")
    & $Markk build $source -o $exe --cache-dir $cache --backend=$backend --link=static --force -q
    if ($LASTEXITCODE -ne 0) {
        if ($backend -eq 'msvc' -and -not (Test-Path $exe)) {
            Write-Output "panic_location SKIP: msvc backend unavailable"
            exit 0
        }
        throw "$backend build failed with exit code $LASTEXITCODE"
    }
    $r = Invoke-Captured $exe $WorkDir
    $results[$backend] = $r
    $err = $r.Err
    Assert ($err.Contains('MKOD panic: integer division by zero')) `
        "${backend}: first line missing 'MKOD panic: ...': [$err]"
    Assert ($err -match '  at .*panic\.mkod:9:17 in fn main') `
        "${backend}: second line missing '  at <file>:9:17 in fn main': [$err]"
    $lines = @($err -split "`r?`n" | Where-Object { $_ -ne '' })
    Assert ($lines.Count -ge 2) "${backend}: expected at least two diagnostic lines: [$err]"
    Assert ($lines[0] -eq 'MKOD panic: integer division by zero') `
        "${backend}: unexpected first line '$($lines[0])'"
    Assert ($lines[1].EndsWith('panic.mkod:9:17 in fn main')) `
        "${backend}: unexpected second line '$($lines[1])'"
}

Assert ($results['native'].Code -eq $results['msvc'].Code) `
    "exit codes differ: native=$($results['native'].Code) msvc=$($results['msvc'].Code)"
Assert ($results['native'].Err -eq $results['msvc'].Err) `
    "diagnostics differ:`n--- native ---`n$($results['native'].Err)`n--- msvc ---`n$($results['msvc'].Err)"

# MKOD 1.0.5 stage 5: calling an uninitialised `fn` variable panics with the
# call site instead of jumping to address 0. Both backends print the same
# message and the same location line.
$nullProgram = @(
    'fn main() -> i32:',
    '    var f: fn(i32) -> i32',
    '    return f(1)'
)
$nullSource = Join-Path $WorkDir 'nullfn.mkod'
Set-Content -Path $nullSource -Encoding ASCII -Value $nullProgram

$nullResults = @{}
foreach ($backend in $backends) {
    $exe = Join-Path $WorkDir ("nullfn_" + $backend + ".exe")
    & $Markk build $nullSource -o $exe --cache-dir $cache --backend=$backend --link=static --force -q
    if ($LASTEXITCODE -ne 0) {
        if ($backend -eq 'msvc' -and -not (Test-Path $exe)) {
            Write-Output "panic_location SKIP: msvc backend unavailable"
            exit 0
        }
        throw "$backend nullfn build failed with exit code $LASTEXITCODE"
    }
    $r = Invoke-Captured $exe $WorkDir
    $nullResults[$backend] = $r
    $err = $r.Err
    Assert ($err.Contains('MKOD panic: call of a null function value')) `
        "${backend}: null call missing 'MKOD panic: call of a null function value': [$err]"
    Assert ($err -match '  at .*nullfn\.mkod:3:12 in fn main') `
        "${backend}: null call missing '  at <file>:3:12 in fn main': [$err]"
}

Assert ($nullResults['native'].Code -eq $nullResults['msvc'].Code) `
    "null call exit codes differ: native=$($nullResults['native'].Code) msvc=$($nullResults['msvc'].Code)"
Assert ($nullResults['native'].Err -eq $nullResults['msvc'].Err) `
    "null call diagnostics differ:`n--- native ---`n$($nullResults['native'].Err)`n--- msvc ---`n$($nullResults['msvc'].Err)"

Write-Output "panic_location OK: both backends print the location line and match"
exit 0
