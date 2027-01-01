param(
    [Parameter(Mandatory=$true)][string]$Markk,
    [Parameter(Mandatory=$true)][string]$Source,
    [Parameter(Mandatory=$true)][string]$WorkDir,
    [ValidateSet('static','dll')][string]$LinkMode = 'static',
    [switch]$AllowRuntimeDll
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null
$exe = Join-Path $WorkDir ("hello_" + $LinkMode + ".exe")
$cache = Join-Path $WorkDir 'cache'
& $Markk build $Source -o $exe --cache-dir $cache --backend=msvc --link=$LinkMode --force -q
if ($LASTEXITCODE -ne 0) { throw "markk build failed with exit code $LASTEXITCODE" }

function Find-VsDevCmd {
    if ($env:MKOD_VSDEVCMD -and (Test-Path -LiteralPath $env:MKOD_VSDEVCMD)) { return $env:MKOD_VSDEVCMD }
    $candidates = @(
        'C:\Program Files\Microsoft Visual Studio\18\Community\Common7\Tools\VsDevCmd.bat',
        'C:\Program Files\Microsoft Visual Studio\18\Professional\Common7\Tools\VsDevCmd.bat',
        'C:\Program Files\Microsoft Visual Studio\18\Enterprise\Common7\Tools\VsDevCmd.bat',
        'C:\Program Files\Microsoft Visual Studio\18\BuildTools\Common7\Tools\VsDevCmd.bat',
        'C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\Tools\VsDevCmd.bat',
        'C:\Program Files\Microsoft Visual Studio\2022\Professional\Common7\Tools\VsDevCmd.bat',
        'C:\Program Files\Microsoft Visual Studio\2022\Enterprise\Common7\Tools\VsDevCmd.bat',
        'C:\Program Files\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat'
    )
    foreach ($candidate in $candidates) {
        if (Test-Path -LiteralPath $candidate) { return $candidate }
    }
    return $null
}

$vs = Find-VsDevCmd
if (-not $vs) { throw 'VsDevCmd.bat not found; cannot run dumpbin' }
$cmd = "call `"$vs`" -arch=x64 >nul && dumpbin /dependents `"$exe`""
$raw = & cmd.exe /C $cmd 2>&1 | Out-String
if ($LASTEXITCODE -ne 0) { throw "dumpbin failed: $raw" }

$dlls = @()
foreach ($line in ($raw -split "`r?`n")) {
    $m = [regex]::Match($line, '^\s+([A-Za-z0-9_\.\-]+\.dll)\s*$', 'IgnoreCase')
    if ($m.Success) { $dlls += $m.Groups[1].Value.ToLowerInvariant() }
}
if ($dlls.Count -eq 0) { throw "dumpbin reported no DLL dependencies`n$raw" }

$allowed = @(
    'kernel32.dll','kernelbase.dll','ntdll.dll','user32.dll','gdi32.dll','ws2_32.dll',
    'winhttp.dll','bcrypt.dll','advapi32.dll','shell32.dll','ole32.dll','oleaut32.dll',
    'comctl32.dll','shlwapi.dll','psapi.dll','opengl32.dll','d3d11.dll','d3d12.dll',
    'dxgi.dll','windowscodecs.dll','comdlg32.dll','cabinet.dll','winmm.dll','rpcrt4.dll',
    'sechost.dll',
    # MKOD 1.0.7: Dear ImGui (platform backend: input method manager, DWM; the
    # Direct3D 11 renderer backend compiles its shaders with D3DCompile).
    'imm32.dll','dwmapi.dll','d3dcompiler_47.dll'
)
if ($AllowRuntimeDll) { $allowed += 'mkod_rt.dll' }
$bad = @()
foreach ($dll in $dlls) {
    if ($allowed -contains $dll) { continue }
    if ($dll -like 'api-ms-win-core-*') { continue }
    $bad += $dll
}
if ($bad.Count -gt 0) {
    Write-Error ("dependency whitelist failed; unexpected DLLs: " + ($bad -join ', ') + "`nall: " + ($dlls -join ', '))
    exit 1
}
Write-Output ("dependency-check OK ($LinkMode): " + ($dlls -join ', '))
exit 0
