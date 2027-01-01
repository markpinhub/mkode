# check_dependencies.ps1 - verifies that MKOD binaries and generated programs
# do not import vcruntime*.dll / msvcp*.dll or any non-whitelisted DLL.
# Reads the PE import table directly (no dumpbin requirement).
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$Markk,
    [string]$Shim,
    [string]$RuntimeDll,
    [string]$Source,
    [string]$WorkDir,
    [string[]]$ExtraFile = @()
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSScriptRoot
$Markk = (Resolve-Path -LiteralPath $Markk).Path
if (-not $Shim) { $Shim = Join-Path (Split-Path -Parent $Markk) 'mkod.exe' }
if (-not $RuntimeDll) { $RuntimeDll = Join-Path (Split-Path -Parent $Markk) '..\runtime\mkod_rt.dll' }
if (-not $Source) { $Source = Join-Path $repoRoot 'examples\hello.mkod' }
if (-not $WorkDir) { $WorkDir = Join-Path $env:TEMP ('mkod-deps-' + [Guid]::NewGuid().ToString('N').Substring(0, 8)) }
New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null

function Read-PeImports {
    param([string]$Path)
    $bytes = [System.IO.File]::ReadAllBytes($Path)
    if ($bytes.Length -lt 64 -or $bytes[0] -ne 0x4D -or $bytes[1] -ne 0x5A) {
        throw "not a PE file: $Path"
    }
    $pe = [BitConverter]::ToInt32($bytes, 0x3C)
    if ($pe -lt 0 -or $pe + 24 -gt $bytes.Length) { throw "invalid PE header: $Path" }
    if ($bytes[$pe] -ne 0x50 -or $bytes[$pe + 1] -ne 0x45) { throw "missing PE signature: $Path" }
    $sections = [BitConverter]::ToUInt16($bytes, $pe + 6)
    $optSize = [BitConverter]::ToUInt16($bytes, $pe + 20)
    $opt = $pe + 24
    $magic = [BitConverter]::ToUInt16($bytes, $opt)
    $dataDir = $opt + $(if ($magic -eq 0x20B) { 112 } else { 96 })
    $importRva = [BitConverter]::ToUInt32($bytes, $dataDir + 8)
    if ($importRva -eq 0) { return @() }
    $sectionTable = $opt + $optSize
    $map = @()
    for ($i = 0; $i -lt $sections; $i++) {
        $s = $sectionTable + $i * 40
        $map += [pscustomobject]@{
            VirtualSize = [BitConverter]::ToUInt32($bytes, $s + 8)
            VirtualAddress = [BitConverter]::ToUInt32($bytes, $s + 12)
            RawSize = [BitConverter]::ToUInt32($bytes, $s + 16)
            RawPointer = [BitConverter]::ToUInt32($bytes, $s + 20)
        }
    }
    function Convert-Rva([uint32]$Rva) {
        foreach ($section in $map) {
            $size = [Math]::Max($section.VirtualSize, $section.RawSize)
            if ($Rva -ge $section.VirtualAddress -and $Rva -lt ($section.VirtualAddress + $size)) {
                return [int]($section.RawPointer + ($Rva - $section.VirtualAddress))
            }
        }
        return -1
    }
    function Read-CString([int]$Offset) {
        if ($Offset -lt 0 -or $Offset -ge $bytes.Length) { return '' }
        $end = $Offset
        while ($end -lt $bytes.Length -and $bytes[$end] -ne 0) { $end++ }
        return [System.Text.Encoding]::ASCII.GetString($bytes, $Offset, $end - $Offset)
    }
    $offset = Convert-Rva $importRva
    if ($offset -lt 0) { throw "cannot map import table in $Path" }
    $dlls = New-Object System.Collections.Generic.List[string]
    while ($offset + 20 -le $bytes.Length) {
        $nameRva = [BitConverter]::ToUInt32($bytes, $offset + 12)
        if ($nameRva -eq 0) { break }
        $name = Read-CString (Convert-Rva $nameRva)
        if ($name) { $dlls.Add($name.ToLowerInvariant()) }
        $offset += 20
    }
    return $dlls.ToArray()
}


$allowed = @(
    'kernel32.dll','kernelbase.dll','ntdll.dll','user32.dll','gdi32.dll','ws2_32.dll',
    'winhttp.dll','bcrypt.dll','advapi32.dll','shell32.dll','ole32.dll','oleaut32.dll',
    'comctl32.dll','comdlg32.dll','shlwapi.dll','psapi.dll','opengl32.dll','d3d11.dll',
    'd3d12.dll','dxgi.dll','windowscodecs.dll','uuid.dll','cabinet.dll','winmm.dll',
    'rpcrt4.dll','sechost.dll','mkod_rt.dll'
)

$targets = New-Object System.Collections.Generic.List[object]
foreach ($item in @(
    @{ Name = 'markk.exe'; Path = $Markk },
    @{ Name = 'mkod.exe'; Path = $Shim },
    @{ Name = 'mkod_rt.dll'; Path = $RuntimeDll }
)) {
    if ($item.Path -and (Test-Path -LiteralPath $item.Path -PathType Leaf)) {
        $targets.Add([pscustomobject]@{ Name = $item.Name; Path = (Resolve-Path -LiteralPath $item.Path).Path })
    }
}
foreach ($path in $ExtraFile) {
    if (Test-Path -LiteralPath $path -PathType Leaf) {
        $targets.Add([pscustomobject]@{ Name = [System.IO.Path]::GetFileName($path); Path = (Resolve-Path -LiteralPath $path).Path })
    }
}

$cache = Join-Path $WorkDir 'cache'
$nativeExe = Join-Path $WorkDir 'hello_native.exe'
$msvcExe = Join-Path $WorkDir 'hello_msvc.exe'
& $Markk build $Source -o $nativeExe --cache-dir $cache --backend=native --force -q | Out-Null
if ($LASTEXITCODE -ne 0) { throw "native hello build failed (exit $LASTEXITCODE)" }
& $Markk build $Source -o $msvcExe --cache-dir $cache --backend=msvc --link=static --force -q | Out-Null
if ($LASTEXITCODE -ne 0) { throw "MSVC static hello build failed (exit $LASTEXITCODE)" }
$targets.Add([pscustomobject]@{ Name = 'hello_native.exe'; Path = $nativeExe })
$targets.Add([pscustomobject]@{ Name = 'hello_msvc_static.exe'; Path = $msvcExe })

$badTotal = 0
foreach ($target in $targets) {
    $dlls = Read-PeImports $target.Path
    $bad = @()
    foreach ($dll in $dlls) {
        if ($allowed -contains $dll) { continue }
        if ($dll -like 'api-ms-win-*') { continue }
        $bad += $dll
    }
    if ($bad.Count -gt 0) {
        $badTotal += $bad.Count
        Write-Host ("FAIL {0}: unexpected imports: {1} (all: {2})" -f $target.Name, ($bad -join ', '), ($dlls -join ', '))
    } else {
        Write-Host ("OK   {0}: {1}" -f $target.Name, ($dlls -join ', '))
    }
}
if ($badTotal -gt 0) { exit 1 }
Write-Host ("dependency check OK ({0} binaries)" -f $targets.Count)
exit 0
