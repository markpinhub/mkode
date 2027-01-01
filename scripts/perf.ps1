# perf.ps1 - builds every tests\perf benchmark with the native and MSVC
# backends, runs it several times and writes a results table.
#
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File scripts\perf.ps1 `
#       -Markk build\bin\markk.exe [-PerfDir tests\perf] [-WorkDir <temp>] `
#       [-Runs 5] [-Warmups 1] [-OutFile results.md] [-Backends native,msvc]
#
# Every benchmark prints one or more "name=value" fields; values ending in _us
# are microseconds measured inside the program with std.time.ticks_us, the
# process wall time is measured here around the whole run. bench_print is
# executed twice: with stdout inherited by the console and redirected to a
# file, so the "print_line to file" budget can be checked from the internal
# timing of the file run.

[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$Markk,
    [string]$PerfDir,
    [string]$WorkDir,
    [int]$Runs = 5,
    [int]$Warmups = 1,
    [string]$OutFile,
    [string[]]$Backends = @('native', 'msvc'),
    [int]$TimeoutMs = 120000
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

. (Join-Path $PSScriptRoot 'mkod_invoke.ps1')

$repoRoot = Split-Path -Parent $PSScriptRoot
if (-not $PerfDir) { $PerfDir = Join-Path $repoRoot 'tests\perf' }
$Markk = (Resolve-Path -LiteralPath $Markk).Path
$PerfDir = (Resolve-Path -LiteralPath $PerfDir).Path
if (-not $WorkDir) {
    $WorkDir = Join-Path $env:TEMP ('mkod-perf-' + [Guid]::NewGuid().ToString('N').Substring(0, 8))
}
New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null

function Get-Median {
    param([double[]]$Values)
    if ($Values.Count -eq 0) { return 0 }
    $sorted = @($Values | Sort-Object)
    $mid = [int][Math]::Floor($sorted.Count / 2)
    if ($sorted.Count % 2 -eq 1) { return $sorted[$mid] }
    return ($sorted[$mid - 1] + $sorted[$mid]) / 2.0
}

function Invoke-Program {
    param([string]$Exe, [string]$Cwd)
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $Exe
    $psi.WorkingDirectory = $Cwd
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.CreateNoWindow = $true
    $process = New-Object System.Diagnostics.Process
    $process.StartInfo = $psi
    $watch = [System.Diagnostics.Stopwatch]::StartNew()
    $null = $process.Start()
    $outTask = $process.StandardOutput.ReadToEndAsync()
    $errTask = $process.StandardError.ReadToEndAsync()
    if (-not $process.WaitForExit($TimeoutMs)) {
        try { $process.Kill() } catch { }
        $watch.Stop()
        return [pscustomobject]@{ Code = 124; Output = ''; Error = 'timeout'; WallMs = $watch.Elapsed.TotalMilliseconds }
    }
    $watch.Stop()
    return [pscustomobject]@{
        Code = $process.ExitCode
        Output = $outTask.Result
        Error = $errTask.Result
        WallMs = $watch.Elapsed.TotalMilliseconds
    }
}

function ConvertFrom-Metrics {
    param([string]$Text)
    $metrics = [ordered]@{}
    foreach ($line in ($Text -split "`r?`n")) {
        foreach ($match in [regex]::Matches($line, '([A-Za-z_][A-Za-z0-9_]*)=(-?[0-9]+(?:\.[0-9]+)?)')) {
            $metrics[$match.Groups[1].Value] = $match.Groups[2].Value
        }
    }
    return $metrics
}


$files = @(Get-ChildItem -LiteralPath $PerfDir -Filter '*.mkod' -File | Sort-Object Name)
if ($files.Count -eq 0) {
    Write-Host ("perf: no benchmarks found in {0}" -f $PerfDir)
    exit 1
}

$results = New-Object System.Collections.Generic.List[object]
$failures = New-Object System.Collections.Generic.List[string]

foreach ($backend in $Backends) {
    $backendArgs = @()
    if ($backend -eq 'msvc') { $backendArgs = @('--backend=msvc', '--link=static') }
    elseif ($backend -eq 'native') { $backendArgs = @('--backend=native') }
    else { $backendArgs = @("--backend=$backend") }

    $backendDir = Join-Path $WorkDir $backend
    New-Item -ItemType Directory -Force -Path $backendDir | Out-Null
    $cache = Join-Path $WorkDir "cache-$backend"

    foreach ($file in $files) {
        $name = [System.IO.Path]::GetFileNameWithoutExtension($file.Name)
        $exe = Join-Path $backendDir ($name + '.exe')
        $buildWatch = [System.Diagnostics.Stopwatch]::StartNew()
        # Warnings (MK7xxx) are written to stderr; only the exit code decides success.
        $buildResult = Invoke-CapturedNative -Exe $Markk -Arguments (@(
            'build', $file.FullName, '-o', $exe, '--cache-dir', $cache) + $backendArgs + @('--force', '-q'))
        $buildOutput = $buildResult.Output
        $buildCode = $buildResult.ExitCode
        $buildWatch.Stop()
        if ($buildCode -ne 0 -or -not (Test-Path -LiteralPath $exe)) {
            $failures.Add("$name ($backend): build failed (exit $buildCode)`n$buildOutput")
            continue
        }
        $buildMs = $buildWatch.Elapsed.TotalMilliseconds

        for ($i = 0; $i -lt $Warmups; $i++) {
            $null = Invoke-Program -Exe $exe -Cwd $backendDir
        }
        $wallSamples = New-Object System.Collections.Generic.List[double]
        $metricSamples = @{}
        for ($i = 0; $i -lt $Runs; $i++) {
            $run = Invoke-Program -Exe $exe -Cwd $backendDir
            if ($run.Code -ne 0) { $failures.Add("$name ($backend): exit $($run.Code)`n$($run.Error)"); break }
            $wallSamples.Add($run.WallMs)
            $metrics = ConvertFrom-Metrics -Text $run.Output
            foreach ($key in $metrics.Keys) {
                if (-not $metricSamples.ContainsKey($key)) { $metricSamples[$key] = New-Object System.Collections.Generic.List[double] }
                $metricSamples[$key].Add([double]$metrics[$key])
            }
        }

        $row = [ordered]@{
            Benchmark = $name
            Backend = $backend
            BuildMs = [Math]::Round($buildMs, 1)
            WallMs = [Math]::Round((Get-Median -Values $wallSamples.ToArray()), 2)
            Metrics = [ordered]@{}
        }
        foreach ($key in ($metricSamples.Keys | Sort-Object)) {
            $row.Metrics[$key] = [Math]::Round((Get-Median -Values $metricSamples[$key].ToArray()), 1)
        }
        $results.Add([pscustomobject]$row)
        $metricText = ($row.Metrics.Keys | ForEach-Object { "{0}={1}" -f $_, $row.Metrics[$_] }) -join ' '
        Write-Host ("{0,-20} {1,-6} build={2,7} ms wall={3,8} ms {4}" -f $name, $backend, $row.BuildMs, $row.WallMs, $metricText)
    }
}

if ($failures.Count -gt 0) {
    Write-Host ''
    foreach ($failure in $failures) { Write-Host ("FAIL: " + $failure) }
    Write-Host ("perf: {0} failures" -f $failures.Count)
    exit 1
}


# ---------------------------------------------------------------------------
# print_line to console vs file (bench_print only, internal print_us field)
# ---------------------------------------------------------------------------
$printRows = New-Object System.Collections.Generic.List[object]
foreach ($row in @($results | Where-Object { $_.Benchmark -eq 'bench_print' })) {
    $backend = $row.Backend
    $exe = Join-Path $WorkDir ($backend + '\bench_print.exe')
    $cwd = Split-Path -Parent $exe
    $fileTimes = New-Object System.Collections.Generic.List[double]
    $fileWalls = New-Object System.Collections.Generic.List[double]
    $consoleWalls = New-Object System.Collections.Generic.List[double]
    for ($i = 0; $i -lt $Runs; $i++) {
        $target = Join-Path $cwd ("print-out-{0}.txt" -f $i)
        # cmd.exe redirects stdout to a real file; the program reports print_us as the last line.
        $psi = New-Object System.Diagnostics.ProcessStartInfo
        $psi.FileName = 'cmd.exe'
        $psi.Arguments = ('/d /c ""{0}" > "{1}""' -f $exe, $target)
        $psi.WorkingDirectory = $cwd
        $psi.UseShellExecute = $false
        $psi.CreateNoWindow = $true
        $psi.RedirectStandardError = $true
        $process = New-Object System.Diagnostics.Process
        $process.StartInfo = $psi
        $watch = [System.Diagnostics.Stopwatch]::StartNew()
        $null = $process.Start()
        $errTask = $process.StandardError.ReadToEndAsync()
        $null = $process.WaitForExit($TimeoutMs)
        $watch.Stop()
        if ($process.ExitCode -ne 0) { $failures.Add("bench_print ($backend) file redirect: cmd exit $($process.ExitCode) $($errTask.Result)") }
        $last = ''
        if (Test-Path -LiteralPath $target) {
            $last = @(Get-Content -LiteralPath $target | Where-Object { $_ -match 'print_us=(\d+)' } | Select-Object -Last 1)[0]
        }
        if ($last -and ($last -match 'print_us=(\d+)')) {
            $fileTimes.Add([double]$Matches[1])
            $fileWalls.Add($watch.Elapsed.TotalMilliseconds)
        }
        Remove-Item -LiteralPath $target -Force -ErrorAction SilentlyContinue
    }
    for ($i = 0; $i -lt $Runs; $i++) {
        # Console mode: a real (hidden) console window is created for the child,
        # so print_line goes through the console API without flooding this log.
        $watch = [System.Diagnostics.Stopwatch]::StartNew()
        $child = Start-Process -FilePath $exe -WorkingDirectory $cwd -WindowStyle Hidden -PassThru -Wait
        $watch.Stop()
        if ($child.ExitCode -ne 0) { $failures.Add("bench_print ($backend) console: exit $($child.ExitCode)") }
        $consoleWalls.Add($watch.Elapsed.TotalMilliseconds)
    }
    $printRow = [pscustomobject]@{
        Backend = $backend
        FileInternalUs = if ($fileTimes.Count) { [Math]::Round((Get-Median -Values $fileTimes.ToArray()), 1) } else { 0 }
        FileWallMs = if ($fileWalls.Count) { [Math]::Round((Get-Median -Values $fileWalls.ToArray()), 2) } else { 0 }
        ConsoleWallMs = if ($consoleWalls.Count) { [Math]::Round((Get-Median -Values $consoleWalls.ToArray()), 2) } else { 0 }
    }
    $printRows.Add($printRow)
    Write-Host ("bench_print {0,-6} file_internal={1} us file_wall={2} ms console_wall={3} ms" -f $backend, $printRow.FileInternalUs, $printRow.FileWallMs, $printRow.ConsoleWallMs)
}
if ($printRows.Count -eq 0) { Write-Host 'bench_print not found; skipping console/file comparison' }


if ($failures.Count -gt 0) {
    Write-Host ''
    foreach ($failure in $failures) { Write-Host ("FAIL: " + $failure) }
    Write-Host ("perf: {0} failures" -f $failures.Count)
    exit 1
}

# ---------------------------------------------------------------------------
# Markdown report
# ---------------------------------------------------------------------------
$report = New-Object System.Collections.Generic.List[string]
$report.Add('# MKOD performance benchmarks')
$report.Add('')
$report.Add(('- Markk: `{0}`' -f $Markk))
$report.Add(('- Machine: {0}; OS: {1}; CPU: {2}' -f $env:COMPUTERNAME, [System.Environment]::OSVersion.VersionString, (Get-CimInstance Win32_Processor | Select-Object -First 1).Name))
$report.Add(('- Runs per benchmark: {0}; warmups: {1}' -f $Runs, $Warmups))
$report.Add('- `*_us` values are internal microseconds (std.time.ticks_us) reported by the program, median of the runs; `wall` is the whole process time measured by the script.')
$report.Add('')
$report.Add('| Benchmark | Backend | Build ms | Wall ms | Internal metrics |')
$report.Add('| --- | --- | ---: | ---: | --- |')
foreach ($row in $results) {
    $metricText = ($row.Metrics.Keys | ForEach-Object { "{0}={1}" -f $_, $row.Metrics[$_] }) -join ' '
    $report.Add(('| {0} | {1} | {2} | {3} | {4} |' -f $row.Benchmark, $row.Backend, $row.BuildMs, $row.WallMs, $metricText))
}
$report.Add('')
if ($printRows.Count -gt 0) {
    $report.Add('| bench_print mode | Backend | Internal print_us | Wall ms |')
    $report.Add('| --- | --- | ---: | ---: |')
    foreach ($row in $printRows) {
        $report.Add(('| file redirect | {0} | {1} | {2} |' -f $row.Backend, $row.FileInternalUs, $row.FileWallMs))
        $report.Add(('| console | {0} | - | {1} |' -f $row.Backend, $row.ConsoleWallMs))
    }
    $report.Add('')
}

$csv = Join-Path $WorkDir 'perf-results.csv'
$csvLines = @('Benchmark,Backend,BuildMs,WallMs,Metrics')
foreach ($row in $results) {
    $metricText = ($row.Metrics.Keys | ForEach-Object { "{0}={1}" -f $_, $row.Metrics[$_] }) -join ' '
    $csvLines += ('"{0}","{1}",{2},{3},"{4}"' -f $row.Benchmark, $row.Backend, $row.BuildMs, $row.WallMs, $metricText)
}
[System.IO.File]::WriteAllLines($csv, $csvLines, (New-Object System.Text.UTF8Encoding($false)))
$report.Add(('- Raw results: `{0}`' -f $csv))

if ($OutFile) {
    $reportDir = Split-Path -Parent $OutFile
    if ($reportDir -and -not (Test-Path -LiteralPath $reportDir)) { New-Item -ItemType Directory -Force -Path $reportDir | Out-Null }
    [System.IO.File]::WriteAllLines($OutFile, $report, (New-Object System.Text.UTF8Encoding($false)))
    Write-Host ("perf: report written to {0}" -f $OutFile)
}

Write-Host ("perf: {0} benchmark runs across {1} benchmark(s) and {2} backend(s)" -f $results.Count, $files.Count, $Backends.Count)
exit 0
