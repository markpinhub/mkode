# mkod_invoke.ps1 - run a native tool (markk.exe, an installer, a compiled
# program) and capture stdout + stderr + exit code without let stderr output
# trip PowerShell's NativeCommandError handling.
#
# Windows PowerShell 5.1 turns a native command's stderr into a terminating
# NativeCommandError when $ErrorActionPreference is 'Stop' and the stream is
# merged with 2>&1.  Compiler warnings (MK7xxx) are printed to stderr by design,
# so every script that runs markk has to capture through this helper instead of
# judging warnings as build failures.

function Invoke-CapturedNative {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory = $true)][string]$Exe,
        [string[]]$Arguments = @()
    )
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    $text = ''
    $code = 0
    try {
        $lines = & $Exe @Arguments 2>&1 | ForEach-Object { "$_" }
        $code = $LASTEXITCODE
        $text = (@($lines) -join [Environment]::NewLine)
    } finally {
        $ErrorActionPreference = $previous
    }
    return [pscustomobject]@{
        ExitCode = $code
        Output = $text
    }
}
