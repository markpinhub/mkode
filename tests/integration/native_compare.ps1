param(
    [Parameter(Mandatory=$true)][string]$Markk,
    [Parameter(Mandatory=$true)][string]$Source,
    [Parameter(Mandatory=$true)][string]$WorkDir
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null
$nativeExe = Join-Path $WorkDir 'native.exe'
$msvcExe = Join-Path $WorkDir 'msvc.exe'
$cache = Join-Path $WorkDir 'cache'

& $Markk build $Source -o $nativeExe --cache-dir $cache --backend=native --force -q
if ($LASTEXITCODE -ne 0) { throw "native build failed with exit code $LASTEXITCODE" }
& $Markk build $Source -o $msvcExe --cache-dir $cache --backend=msvc --link=static --force -q
if ($LASTEXITCODE -ne 0) { throw "msvc build failed with exit code $LASTEXITCODE" }

$nativeOut = (& $nativeExe 2>&1 | Out-String).TrimEnd()
$nativeCode = $LASTEXITCODE
$msvcOut = (& $msvcExe 2>&1 | Out-String).TrimEnd()
$msvcCode = $LASTEXITCODE

if ($nativeCode -ne $msvcCode) {
    Write-Error "exit code mismatch: native=$nativeCode msvc=$msvcCode"
    exit 1
}
if ($nativeOut -ne $msvcOut) {
    Write-Error "output mismatch:`n--- native ---`n$nativeOut`n--- msvc ---`n$msvcOut"
    exit 1
}
Write-Output ("native-compare OK: exit=$nativeCode output=[$($nativeOut -replace "`r?`n", ' | ')]")
exit 0
