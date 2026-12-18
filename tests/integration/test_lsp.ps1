param(
    [Parameter(Mandatory=$true)][string]$Markk
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$psi = New-Object System.Diagnostics.ProcessStartInfo
$psi.FileName = $Markk
$psi.Arguments = 'lsp'
$psi.UseShellExecute = $false
$psi.RedirectStandardInput = $true
$psi.RedirectStandardOutput = $true
$psi.RedirectStandardError = $true
$psi.CreateNoWindow = $true
$process = [System.Diagnostics.Process]::Start($psi)
$stdin = $process.StandardInput.BaseStream
$stdout = $process.StandardOutput.BaseStream
$utf8 = New-Object System.Text.UTF8Encoding($false)

function Send-Lsp([string]$json) {
    $body = $utf8.GetBytes($json)
    $header = $utf8.GetBytes("Content-Length: $($body.Length)`r`n`r`n")
    $stdin.Write($header, 0, $header.Length)
    $stdin.Write($body, 0, $body.Length)
    $stdin.Flush()
}

function Read-Lsp {
    $length = 0
    $line = ''
    while ($true) {
        $b = $stdout.ReadByte()
        if ($b -lt 0) { return $null }
        if ($b -eq 10) {
            if ($line -match 'Content-Length:\s*(\d+)') { $length = [int]$Matches[1] }
            if ($line -eq '') { break }
            $line = ''
        } elseif ($b -ne 13) {
            $line += [char]$b
        }
    }
    if ($length -le 0) { return $null }
    $buffer = New-Object byte[] $length
    $read = 0
    while ($read -lt $length) {
        $n = $stdout.Read($buffer, $read, $length - $read)
        if ($n -le 0) { break }
        $read += $n
    }
    return $utf8.GetString($buffer)
}

try {
    Send-Lsp '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{}}'
    $init = Read-Lsp
    if ($null -eq $init -or $init -notmatch '"capabilities"' -or $init -notmatch '"hoverProvider":true' -or $init -notmatch 'markk-lsp') {
        throw "unexpected initialize response: $init"
    }
    Send-Lsp '{"jsonrpc":"2.0","method":"initialized","params":{}}'
    Send-Lsp '{"jsonrpc":"2.0","id":2,"method":"shutdown","params":null}'
    $shutdown = Read-Lsp
    if ($null -eq $shutdown -or $shutdown -notmatch '"id":2' -or $shutdown -notmatch '"result":null') {
        throw "unexpected shutdown response: $shutdown"
    }
    Send-Lsp '{"jsonrpc":"2.0","method":"exit"}'
    $stdin.Close()
    if (-not $process.WaitForExit(5000)) { throw 'markk lsp did not exit' }
    if ($process.ExitCode -ne 0) { throw "markk lsp exit code $($process.ExitCode)" }
    Write-Output 'lsp OK: initialize + shutdown'
    exit 0
} finally {
    if (-not $process.HasExited) { $process.Kill() }
    $process.Dispose()
}
