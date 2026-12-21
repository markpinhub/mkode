<#
  build_all.ps1 - builds every MKOD example into a clean output folder and,
  optionally, runs each program and checks its exit code.

  Usage:
    powershell -File examples\build_all.ps1
        Build all examples into dist\examples\ (stale *.exe files removed first).

    powershell -File examples\build_all.ps1 -Run
        Build, then run every example and report PASS/FAIL (exit code 0 = PASS).

    powershell -File examples\build_all.ps1 -OutDir C:\Temp\mkod_examples -Run
        Use a different output folder.

  Options:
    -OutDir <dir>     Output folder (default: dist\examples, relative to the repo root)
    -Run              Execute each built example and verify its exit code
    -Clean            Delete the whole output folder before building
    -Markk <path>     Path to markk.exe (default: build\bin\markk.exe, then PATH)
#>
param(
    [string]$OutDir = "dist\examples",
    [switch]$Run,
    [switch]$Clean,
    [string]$Markk = ""
)

$ErrorActionPreference = "Stop"

$examplesDir = $PSScriptRoot
$repoRoot = Split-Path -Parent $examplesDir

# Refuse to build from a source tree with forbidden files or stray root entries.
$layoutScript = Join-Path $repoRoot "scripts\check_repo_layout.ps1"
if (Test-Path -LiteralPath $layoutScript) {
    & powershell -NoProfile -ExecutionPolicy Bypass -File $layoutScript -Root $repoRoot
    if ($LASTEXITCODE -ne 0) {
        throw "repository layout check failed for $repoRoot"
    }
}

# --- locate the compiler ------------------------------------------------------
if ($Markk -eq "") {
    $candidate = Join-Path $repoRoot "build\bin\markk.exe"
    if (Test-Path -LiteralPath $candidate) {
        $Markk = $candidate
    } else {
        $Markk = "markk"
    }
}
if (-not (Test-Path -LiteralPath $Markk) -and $Markk -ne "markk") {
    throw "markk.exe not found at '$Markk'. Build the compiler first (cmake --build build)."
}
if ($Markk -eq "markk" -and -not (Get-Command markk -ErrorAction SilentlyContinue)) {
    throw "markk is not on PATH and build\bin\markk.exe does not exist."
}

# --- prepare the output folder ------------------------------------------------
$outAbs = $OutDir
if (-not [System.IO.Path]::IsPathRooted($outAbs)) {
    $outAbs = Join-Path $repoRoot $outAbs
}
if ($Clean -and (Test-Path -LiteralPath $outAbs)) {
    Remove-Item -LiteralPath $outAbs -Recurse -Force
}
if (-not (Test-Path -LiteralPath $outAbs)) {
    New-Item -ItemType Directory -Path $outAbs | Out-Null
} else {
    Get-ChildItem -LiteralPath $outAbs -Filter *.exe | Remove-Item -Force
}

Write-Host "markk:   $Markk"
Write-Host "output:  $outAbs"
Write-Host ""

# --- build (and optionally run) every example ---------------------------------
$results = @()
$failures = 0
$sources = Get-ChildItem -LiteralPath $examplesDir -Filter *.mkod | Sort-Object Name

foreach ($source in $sources) {
    $name = $source.BaseName
    $exe = Join-Path $outAbs ($name + ".exe")
    $status = "BUILT"
    $detail = ""
    $ms = 0

    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    & $Markk build $source.FullName -o $exe | Out-Null
    $buildCode = $LASTEXITCODE
    $sw.Stop()
    $ms = $sw.ElapsedMilliseconds

    if ($buildCode -ne 0) {
        $status = "BUILD-FAIL"
        $failures++
        $results += [pscustomobject]@{ Example = $name; Status = $status; Ms = $ms; Detail = "exit $buildCode" }
        Write-Host ("{0,-24} {1}" -f $name, $status)
        continue
    }

    if ($Run) {
        $sw = [System.Diagnostics.Stopwatch]::StartNew()
        $psi = New-Object System.Diagnostics.ProcessStartInfo
        $psi.FileName = $exe
        $psi.WorkingDirectory = (Split-Path -Parent $exe)
        $psi.UseShellExecute = $false
        $psi.RedirectStandardOutput = $true
        $psi.RedirectStandardError = $true
        $proc = New-Object System.Diagnostics.Process
        $proc.StartInfo = $psi
        $null = $proc.Start()
        $stdoutTask = $proc.StandardOutput.ReadToEndAsync()
        $stderrTask = $proc.StandardError.ReadToEndAsync()
        if (-not $proc.WaitForExit(120000)) {
            try { $proc.Kill() } catch { }
            $runCode = 124
        } else {
            $runCode = $proc.ExitCode
        }
        $sw.Stop()
        $ms = $sw.ElapsedMilliseconds
        $programOutput = $stdoutTask.Result
        $null = $stderrTask.Result
        if ($runCode -eq 0) {
            $status = "PASS"
        } elseif ($runCode -eq 77) {
            $status = "SKIP"
        } else {
            $status = "FAIL"
            $failures++
        }
        $detail = "exit $runCode"
        $tail = if ($programOutput) { ($programOutput -split "`r?`n" | Select-Object -Last 200) -join "`n" } else { "" }
        $results += [pscustomobject]@{ Example = $name; Status = $status; Ms = $ms; Detail = $detail; Output = $tail }
        Write-Host ("{0,-24} {1,-10} {2} ms" -f $name, $status, $ms)
    } else {
        $results += [pscustomobject]@{ Example = $name; Status = $status; Ms = $ms; Detail = "" }
        Write-Host ("{0,-24} {1,-10} {2} ms" -f $name, $status, $ms)
    }
}

Write-Host ""

# --- print the captured program output ---------------------------------------
if ($Run) {
    foreach ($result in $results) {
        if ($result.Output -and $result.Output.Trim().Length -gt 0) {
            Write-Host ("---- {0} ({1}) ----" -f $result.Example, $result.Status)
            Write-Host $result.Output
            Write-Host ""
        }
    }
}

$built = ($results | Where-Object { $_.Status -ne "BUILD-FAIL" }).Count
Write-Host ("{0}/{1} examples built, {2} failed" -f $built, $results.Count, $failures)
Write-Host "binaries: $outAbs"

if ($failures -gt 0) {
    exit 1
}
exit 0
