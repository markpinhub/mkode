# Runs the extension's pure versioning unit tests under Node.
#
# Uses `node` when available and otherwise VS Code's embedded Node
# (ELECTRON_RUN_AS_NODE=1 Code.exe). Exits 77 when no JavaScript runtime exists,
# so CTest can mark the test as skipped instead of failed.
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$Test,
    [string[]]$Arguments = @(),
    [string]$Vsix = ''
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$Test = (Resolve-Path -LiteralPath $Test).Path
$effectiveArguments = @()
if ($Arguments) { $effectiveArguments += $Arguments }
if ($Vsix) { $effectiveArguments += @('--vsix', $Vsix) }

$node = Get-Command node -ErrorAction SilentlyContinue
if ($node) {
    & $node.Source $Test @effectiveArguments
    $code = 0
    if (Get-Variable -Name LASTEXITCODE -ErrorAction SilentlyContinue) { $code = $LASTEXITCODE }
    exit $code
}

$codeCandidates = @(
    (Join-Path $env:LOCALAPPDATA 'Programs\Microsoft VS Code\Code.exe'),
    (Join-Path $env:ProgramFiles 'Microsoft VS Code\Code.exe'),
    (Join-Path ${env:ProgramFiles(x86)} 'Microsoft VS Code\Code.exe')
)
foreach ($candidate in $codeCandidates) {
    if ($candidate -and (Test-Path -LiteralPath $candidate)) {
        $env:ELECTRON_RUN_AS_NODE = '1'
        & $candidate $Test @effectiveArguments
        $code = 0
        if (Get-Variable -Name LASTEXITCODE -ErrorAction SilentlyContinue) { $code = $LASTEXITCODE }
        exit $code
    }
}

Write-Host 'SKIP: no node.exe and no Visual Studio Code found'
exit 77
