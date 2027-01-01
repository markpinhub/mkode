param(
    [Parameter(Mandatory=$true)][string]$Markk,
    [Parameter(Mandatory=$true)][string]$Source,
    [Parameter(Mandatory=$true)][string]$WorkDir
)

# MKOD 1.0.7: `&local` passed to an `extern "C"` call is a borrow, not an escape.
#
# The native runtime fills the `out` parameter while the call runs and the
# binding is released when its block ends, so 1000 calls that write a `str` and
# an array through `&local` must not keep a single object alive. The MSVC backend
# builds the same program with C++ value types: it has to print the same line
# and exit 0, which is what a double free or a use-after-free would break (the
# program compares the value the runtime wrote after the call returned).
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null
$env:MKOD_STD = (Resolve-Path (Join-Path $PSScriptRoot '..\..\std')).Path
# The value the runtime writes through `&value`; 13 characters.
$env:MKOD_OUT_ARG_TEST = 'out-arg-value'
# A folder with a fixed number of entries for the array out-parameter.
$listDir = Join-Path $WorkDir 'listdir'
New-Item -ItemType Directory -Force -Path $listDir | Out-Null
foreach ($name in @('a.txt', 'b.txt', 'c.txt')) {
    Set-Content -LiteralPath (Join-Path $listDir $name) -Value $name -Encoding ASCII
}
$env:MKOD_OUT_ARG_DIR = (Resolve-Path $listDir).Path

$cache = Join-Path $WorkDir 'cache'

function Invoke-Mkod([string]$arguments) {
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $Markk
    $psi.Arguments = $arguments
    $psi.WorkingDirectory = $WorkDir
    $psi.UseShellExecute = $false
    $psi.RedirectStandardInput = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.StandardOutputEncoding = [System.Text.Encoding]::UTF8
    $psi.StandardErrorEncoding = [System.Text.Encoding]::UTF8
    $proc = [System.Diagnostics.Process]::Start($psi)
    $proc.StandardInput.Close()
    $outTask = $proc.StandardOutput.ReadToEndAsync()
    $errTask = $proc.StandardError.ReadToEndAsync()
    if (-not $proc.WaitForExit(300000)) {
        $proc.Kill()
        Write-Error "markk did not exit within 300 s ($arguments)"
        exit 1
    }
    return [pscustomobject]@{ Code = $proc.ExitCode; Text = ($outTask.Result + "`n" + $errTask.Result) }
}

# --- native: `--memory-report` with 1000 calls -------------------------------
$native = Invoke-Mkod ('run "' + $Source + '" --force --memory-report --backend=native --cache-dir "' + $cache + '"')
if ($native.Code -ne 0) { Write-Output $native.Text; Write-Error "native run exited with code $($native.Code)"; exit 1 }
if ($native.Text -notmatch 'extern-out-arg chars=13013 matches=1001 entries=(\d+)') {
    Write-Output $native.Text
    Write-Error 'the program did not print the expected counters'
    exit 1
}
$entries = [int]$Matches[1]
# 1001 calls of `mk_fs_list` over a folder of three files.
if ($entries -ne 3003) { Write-Output $native.Text; Write-Error "the array out-parameter returned $entries entries, expected 3003"; exit 1 }
if ($native.Text -notmatch 'MKOD memory report:') {
    Write-Output $native.Text
    Write-Error 'no memory report was printed'
    exit 1
}

function Field([string]$text, [string]$name) {
    $m = [regex]::Match($text, $name + ':\s+(\d+)')
    if (-not $m.Success) { Write-Output $text; Write-Error "the memory report has no '$name' line"; exit 1 }
    return [int64]$m.Groups[1].Value
}
$allocations = Field $native.Text 'allocations'
$releases = Field $native.Text 'releases'
$unfreed = Field $native.Text 'unfreed'
$peakLive = Field $native.Text 'peak live'
$peakBytes = Field $native.Text 'peak working set'

# 1000 strings + 1000 arrays (+ the report itself); a bounded run keeps a few.
if ($allocations -lt 2000) { Write-Output $native.Text; Write-Error "too few allocations: $allocations"; exit 1 }
if ($releases -lt ($allocations - 64)) {
    Write-Output $native.Text
    Write-Error "objects written through '&local' were not released: $allocations allocated, $releases released"
    exit 1
}
if ($unfreed -gt 32) { Write-Output $native.Text; Write-Error "leaked $unfreed objects"; exit 1 }
if ($peakLive -gt 64) { Write-Output $native.Text; Write-Error "peak live objects grew to $peakLive"; exit 1 }
if ($peakBytes -gt 100MB) { Write-Output $native.Text; Write-Error "peak working set grew to $peakBytes bytes"; exit 1 }

# --- msvc: same program, value types, no leak to measure --------------------
$msvcExe = Join-Path $WorkDir 'msvc.exe'
$build = Invoke-Mkod ('build "' + $Source + '" -o "' + $msvcExe + '" --force -q --backend=msvc --link=static --cache-dir "' + $cache + '"')
if ($build.Code -ne 0) { Write-Output $build.Text; Write-Error "msvc build failed with exit code $($build.Code)"; exit 1 }

$psi = New-Object System.Diagnostics.ProcessStartInfo
$psi.FileName = $msvcExe
$psi.WorkingDirectory = $WorkDir
$psi.UseShellExecute = $false
$psi.RedirectStandardInput = $true
$psi.RedirectStandardOutput = $true
$psi.RedirectStandardError = $true
$psi.StandardOutputEncoding = [System.Text.Encoding]::UTF8
$psi.StandardErrorEncoding = [System.Text.Encoding]::UTF8
$proc = [System.Diagnostics.Process]::Start($psi)
$proc.StandardInput.Close()
$msvcOutTask = $proc.StandardOutput.ReadToEndAsync()
$msvcErrTask = $proc.StandardError.ReadToEndAsync()
if (-not $proc.WaitForExit(120000)) {
    $proc.Kill()
    Write-Error 'the MSVC program did not exit within 120 s'
    exit 1
}
$msvcText = $msvcOutTask.Result + "`n" + $msvcErrTask.Result
if ($proc.ExitCode -ne 0) {
    Write-Output $msvcText
    Write-Error "the MSVC program exited with code $($proc.ExitCode) (double free?)"
    exit 1
}
if ($msvcText -notmatch ('extern-out-arg chars=13013 matches=1001 entries=' + $entries)) {
    Write-Output $msvcText
    Write-Error 'the MSVC program printed a different result'
    exit 1
}

Write-Output ("extern-out-arg OK: native allocations={0} releases={1} unfreed={2} peak-live={3} peak-bytes={4}; msvc entries={5}" -f `
    $allocations, $releases, $unfreed, $peakLive, $peakBytes, $entries)
exit 0
