# verify_clean_machine.ps1 - end-to-end verification for a clean Windows machine
# or Windows Sandbox. Installs MKOD-1.0.3-Setup.exe unattended, checks doctor,
# builds and runs hello, builds the examples, checks DLL dependencies and
# uninstalls. Run from an elevated or normal user shell on a disposable machine.
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$Setup,
    [string]$Repository,
    [string]$Root
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$Setup = (Resolve-Path -LiteralPath $Setup).Path
$repoRoot = Split-Path -Parent $PSScriptRoot
if (-not $Repository) { $Repository = $repoRoot }
if (-not $Root) {
    $Root = Join-Path $env:LOCALAPPDATA ('mkod-clean-' + [Guid]::NewGuid().ToString('N').Substring(0, 6))
}
$work = Join-Path $env:TEMP ('mkod-clean-work-' + [Guid]::NewGuid().ToString('N').Substring(0, 6))
New-Item -ItemType Directory -Force -Path $work | Out-Null
$savedHome = $env:MKOD_HOME

try {
    & $Setup --yes --no-extensions --root $Root
    if ($LASTEXITCODE -ne 0) { throw "setup failed with exit code $LASTEXITCODE" }
    $env:MKOD_HOME = $Root
    $mkod = Join-Path $Root 'bin\mkod.exe'
    $markk = Join-Path $Root '1.0.3\markk.exe'
    if (-not (Test-Path -LiteralPath $mkod)) { throw "dispatcher missing: $mkod" }
    if (-not (Test-Path -LiteralPath $markk)) { throw "compiler missing: $markk" }

    $doctor = & $mkod doctor 2>&1 | Out-String
    if ($LASTEXITCODE -ne 0 -or $doctor -notmatch 'MarkK 1\.0\.2') {
        throw "mkod doctor failed:`n$doctor"
    }

    $hello = Join-Path $Repository 'examples\hello.mkod'
    if (-not (Test-Path -LiteralPath $hello)) { throw "hello example missing: $hello" }
    $helloOut = Join-Path $work 'hello.exe'
    $run = & $mkod run $hello -o $helloOut --backend=native --force 2>&1 | Out-String
    if ($LASTEXITCODE -ne 0 -or $run -notmatch 'Hello, MKOD!') {
        throw "mkod run hello failed:`n$run"
    }

    $examplesOut = Join-Path $work 'examples'
    & (Join-Path $Repository 'examples\build_all.ps1') -Markk $markk -OutDir $examplesOut
    if ($LASTEXITCODE -ne 0) { throw "examples/build_all.ps1 failed" }

    $depScript = Join-Path $Repository 'scripts\check_dependencies.ps1'
    & powershell -NoProfile -ExecutionPolicy Bypass -File $depScript `
        -Markk $markk -Shim $mkod -RuntimeDll (Join-Path $Root '1.0.3\mkod_rt.dll') `
        -Source $hello -WorkDir (Join-Path $work 'deps')
    if ($LASTEXITCODE -ne 0) { throw 'dependency check failed' }

    & $Setup --root $Root --uninstall-all --yes --no-extensions
    if ($LASTEXITCODE -ne 0) { throw "uninstall failed with exit code $LASTEXITCODE" }
    if (Test-Path -LiteralPath (Join-Path $Root '1.0.3')) { throw 'version folder remained after uninstall' }
    Write-Host 'clean-machine verification OK'
} finally {
    if ($null -eq $savedHome) { Remove-Item Env:MKOD_HOME -ErrorAction SilentlyContinue }
    else { $env:MKOD_HOME = $savedHome }
    Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
}
exit 0
