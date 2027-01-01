param(
    [Parameter(Mandatory=$true)][string]$Markk,
    [Parameter(Mandatory=$true)][string]$Source,
    [Parameter(Mandatory=$true)][string]$WorkDir
)

# MKOD 1.0.6: `markk run --memory-report` sets MKOD_MEMORY_REPORT=1 for the
# program, which then prints its allocation counters at exit. A loop that builds
# and drops values has to release what it no longer uses, so the number of live
# objects stays flat instead of growing with the number of iterations.
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null
$env:MKOD_STD = (Resolve-Path (Join-Path $PSScriptRoot '..\..\std')).Path

$psi = New-Object System.Diagnostics.ProcessStartInfo
$psi.FileName = $Markk
$psi.Arguments = 'run "' + $Source + '" --force --memory-report'
$psi.WorkingDirectory = $WorkDir
$psi.UseShellExecute = $false
$psi.RedirectStandardInput = $true
$psi.RedirectStandardOutput = $true
$psi.RedirectStandardError = $true
$psi.StandardOutputEncoding = [System.Text.Encoding]::UTF8
$psi.StandardErrorEncoding = [System.Text.Encoding]::UTF8
$proc = [System.Diagnostics.Process]::Start($psi)
$proc.StandardInput.Close()
$stdout = $proc.StandardOutput.ReadToEnd()
$stderr = $proc.StandardError.ReadToEnd()
if (-not $proc.WaitForExit(180000)) {
    $proc.Kill()
    Write-Error 'memory-report program did not exit within 180 s'
    exit 1
}
$text = $stdout + "`n" + $stderr
if ($proc.ExitCode -ne 0) {
    Write-Output $text
    Write-Error "program exited with code $($proc.ExitCode)"
    exit 1
}
if ($text -notmatch 'total=') { Write-Output $text; Write-Error 'program produced no output' ; exit 1 }
if ($text -notmatch 'MKOD memory report:') {
    Write-Output $text
    Write-Error 'no memory report was printed'
    exit 1
}

function Field([string]$name) {
    $m = [regex]::Match($text, $name + ':\s+(\d+)')
    if (-not $m.Success) { Write-Error "the memory report has no '$name' line"; exit 1 }
    return [int64]$m.Groups[1].Value
}
$allocations = Field 'allocations'
$releases = Field 'releases'
$unfreed = Field 'unfreed'
$peakLive = Field 'peak live'
$peakBytes = Field 'peak working set'

# The loop allocates more than 100000 objects; a bounded run keeps a handful.
if ($allocations -lt 100000) { Write-Output $text; Write-Error "too few allocations: $allocations"; exit 1 }
if ($releases -lt ($allocations - 64)) { Write-Output $text; Write-Error "objects were not released: $allocations allocated, $releases released"; exit 1 }
if ($unfreed -gt 32) { Write-Output $text; Write-Error "leaked $unfreed objects"; exit 1 }
if ($peakLive -gt 64) { Write-Output $text; Write-Error "peak live objects grew to $peakLive"; exit 1 }
if ($peakBytes -gt 100MB) { Write-Output $text; Write-Error "peak working set grew to $peakBytes bytes"; exit 1 }

Write-Output ("memory-report OK: allocations={0} releases={1} unfreed={2} peak-live={3} peak-bytes={4}" -f `
    $allocations, $releases, $unfreed, $peakLive, $peakBytes)
