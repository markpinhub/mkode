# verify_clean_machine.ps1 - end-to-end verification for a clean Windows machine
# or Windows Sandbox. Installs MKOD-<version>-Setup.exe unattended, checks doctor,
# builds and runs hello, builds the examples, checks DLL dependencies and
# uninstalls. Run from an elevated or normal user shell on a disposable machine.
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$Setup,
    [string]$Repository,
    [string]$Root,
    [string]$Version
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$Setup = (Resolve-Path -LiteralPath $Setup).Path
$repoRoot = Split-Path -Parent $PSScriptRoot
# The version folder of the installation follows installer\main.cpp (`kVersion`).
if (-not $Version) {
    $versionMatch = [regex]::Match(
        (Get-Content -LiteralPath (Join-Path $repoRoot 'installer\main.cpp') -Raw),
        'kVersion\[\] = L"([0-9]+\.[0-9]+\.[0-9]+)"')
    if (-not $versionMatch.Success) { throw 'cannot read kVersion from installer\main.cpp' }
    $Version = $versionMatch.Groups[1].Value
}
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
    $markk = Join-Path $Root ($Version + '\markk.exe')
    if (-not (Test-Path -LiteralPath $mkod)) { throw "dispatcher missing: $mkod" }
    if (-not (Test-Path -LiteralPath $markk)) { throw "compiler missing: $markk" }

    $doctor = & $mkod doctor 2>&1 | Out-String
    if ($LASTEXITCODE -ne 0 -or $doctor -notmatch ('MarkK ' + [regex]::Escape($Version))) {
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
        -Markk $markk -Shim $mkod -RuntimeDll (Join-Path $Root ($Version + '\mkod_rt.dll')) `
        -Source $hello -WorkDir (Join-Path $work 'deps')
    if ($LASTEXITCODE -ne 0) { throw 'dependency check failed' }

    & $Setup --root $Root --uninstall-all --yes --no-extensions
    if ($LASTEXITCODE -ne 0) { throw "uninstall failed with exit code $LASTEXITCODE" }
    if (Test-Path -LiteralPath (Join-Path $Root $Version)) { throw 'version folder remained after uninstall' }
    Write-Host 'clean-machine verification OK'
} finally {
    if ($null -eq $savedHome) { Remove-Item Env:MKOD_HOME -ErrorAction SilentlyContinue }
    else { $env:MKOD_HOME = $savedHome }
    Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
}
exit 0
