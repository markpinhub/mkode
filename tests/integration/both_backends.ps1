param(
    [Parameter(Mandatory=$true)][string]$Markk,
    [Parameter(Mandatory=$true)][string]$Source,
    [Parameter(Mandatory=$true)][string]$WorkDir,
    [string]$Expect = '',
    [string]$InputFile = '',
    [switch]$NoCompare,
    [switch]$PipeInput
)

# Build the same MKOD program with the native and the MSVC backend, run both
# and require identical output plus the expected marker (MKOD 1.0.4).
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null
$nativeExe = Join-Path $WorkDir 'native.exe'
$msvcExe = Join-Path $WorkDir 'msvc.exe'
$cache = Join-Path $WorkDir 'cache'

function Invoke-Program([string]$exe, [string]$stdinFile) {
    if ($PipeInput) {
        # stdin is a pipe the parent fills and then closes.
        $psi = New-Object System.Diagnostics.ProcessStartInfo
        $psi.FileName = $exe
        $psi.UseShellExecute = $false
        $psi.RedirectStandardInput = $true
        $psi.RedirectStandardOutput = $true
        $psi.RedirectStandardError = $true
        $psi.StandardOutputEncoding = [System.Text.Encoding]::UTF8
        $psi.StandardErrorEncoding = [System.Text.Encoding]::UTF8
        $proc = [System.Diagnostics.Process]::Start($psi)
        if ($stdinFile -ne '' -and (Test-Path -LiteralPath $stdinFile)) {
            $bytes = [System.IO.File]::ReadAllBytes($stdinFile)
            if ($bytes.Length -gt 0) {
                $proc.StandardInput.BaseStream.Write($bytes, 0, $bytes.Length)
                $proc.StandardInput.BaseStream.Flush()
            }
        }
        # Closing the pipe delivers end-of-input: a program must not hang here.
        $proc.StandardInput.Close()
        $out = $proc.StandardOutput.ReadToEnd()
        $err = $proc.StandardError.ReadToEnd()
        if (-not $proc.WaitForExit(60000)) {
            $proc.Kill()
            throw "program '$exe' did not exit within 60 s (stdin EOF hang?)"
        }
        return @{ Out = ($out + $err).TrimEnd(); Code = $proc.ExitCode }
    }
    # Default: stdin is the file itself (cmd.exe `< file`), which is what
    # `mkod run prog.mkod < input.txt` does in a shell.
    $outFile = Join-Path $WorkDir 'stdout.txt'
    if (Test-Path -LiteralPath $outFile) { Remove-Item -LiteralPath $outFile -Force }
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = 'cmd.exe'
    $quotedExe = '"' + $exe + '"'
    if ($stdinFile -ne '' -and (Test-Path -LiteralPath $stdinFile)) {
        $psi.Arguments = '/c "' + $quotedExe + ' < "' + $stdinFile + '" > "' + $outFile + '" 2>&1"'
    } else {
        $psi.Arguments = '/c "' + $quotedExe + ' < nul > "' + $outFile + '" 2>&1"'
    }
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $proc = [System.Diagnostics.Process]::Start($psi)
    $sink = $proc.StandardOutput.ReadToEnd()
    $void = $proc.StandardError.ReadToEnd()
    if (-not $proc.WaitForExit(60000)) {
        $proc.Kill()
        throw "program '$exe' did not exit within 60 s (stdin EOF hang?)"
    }
    $text = ''
    if (Test-Path -LiteralPath $outFile) {
        $text = [System.IO.File]::ReadAllText($outFile, [System.Text.Encoding]::UTF8)
    }
    return @{ Out = $text.TrimEnd(); Code = $proc.ExitCode }
}

& $Markk build $Source -o $nativeExe --cache-dir $cache --backend=native --force -q
if ($LASTEXITCODE -ne 0) { throw "native build failed with exit code $LASTEXITCODE" }
$native = Invoke-Program $nativeExe $InputFile

$msvcCode = 0
$msvcOut = ''
if (-not $NoCompare) {
    & $Markk build $Source -o $msvcExe --cache-dir $cache --backend=msvc --link=static --force -q
    if ($LASTEXITCODE -ne 0) { throw "msvc build failed with exit code $LASTEXITCODE" }
    $msvc = Invoke-Program $msvcExe $InputFile
    $msvcCode = $msvc.Code
    $msvcOut = $msvc.Out
    if ($native.Code -ne $msvcCode) {
        Write-Error "exit code mismatch: native=$($native.Code) msvc=$msvcCode"
        exit 1
    }
    if ($native.Out -ne $msvcOut) {
        Write-Error "output mismatch:`n--- native ---`n$($native.Out)`n--- msvc ---`n$msvcOut"
        exit 1
    }
}

if ($Expect -ne '') {
    if ($native.Out.IndexOf($Expect) -lt 0) {
        Write-Error "output does not contain '$Expect':`n$($native.Out)"
        exit 1
    }
}

$mode = if ($NoCompare) { 'native-only' } else { 'native+msvc' }
Write-Output ("both-backends OK ($mode): exit=$($native.Code) output=[$($native.Out -replace "`r?`n", ' | ')]")
exit 0
