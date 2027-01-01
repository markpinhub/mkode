param(
    [Parameter(Mandatory=$true)][string]$Markk,
    [Parameter(Mandatory=$true)][string]$Source,
    [Parameter(Mandatory=$true)][string]$WorkDir
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# The default version resource carries the compiler's own version, so a version
# bump needs no edit here.
$markkVersion = ''
if (((& $Markk --version 2>&1 | Out-String) -match 'MarkK ([0-9]+\.[0-9]+\.[0-9]+)')) {
    $markkVersion = $Matches[1]
}
if (-not $markkVersion) { throw "cannot read the version of $Markk" }

New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null
$cache = Join-Path $WorkDir 'cache'

function Read-Pe([string]$path) {
    $b = [IO.File]::ReadAllBytes($path)
    $pe = [BitConverter]::ToInt32($b, 0x3C)
    $o = $pe + 24
    $nsec = [BitConverter]::ToUInt16($b, $pe + 6)
    $optSize = [BitConverter]::ToUInt16($b, $pe + 20)
    $st = $o + $optSize
    $secs = @()
    for ($i = 0; $i -lt $nsec; $i++) {
        $s = $st + $i * 40
        $name = [Text.Encoding]::ASCII.GetString($b, $s, 8).TrimEnd([char]0)
        $secs += [pscustomobject]@{
            Name = $name
            VS = [BitConverter]::ToUInt32($b, $s + 8)
            VA = [BitConverter]::ToUInt32($b, $s + 12)
            RS = [BitConverter]::ToUInt32($b, $s + 16)
            RP = [BitConverter]::ToUInt32($b, $s + 20)
        }
    }
    $dd = $o + 112
    return [pscustomobject]@{
        Bytes = $b
        Opt = $o
        Pe = $pe
        Sections = $secs
        Subsystem = [BitConverter]::ToUInt16($b, $o + 68)
        DllChar = [BitConverter]::ToUInt16($b, $o + 70)
        Timestamp = [BitConverter]::ToUInt32($b, $pe + 8)
        Checksum = [BitConverter]::ToUInt32($b, $o + 64)
        RsrcRva = [BitConverter]::ToUInt32($b, $dd + 16)
        RsrcSize = [BitConverter]::ToUInt32($b, $dd + 20)
    }
}

function Get-Checksum($pe) {
    $b = $pe.Bytes
    $sum = [uint64]0
    $ck = $pe.Opt + 64
    for ($i = 0; $i -lt $b.Length; $i += 2) {
        if ($i -eq $ck -or $i -eq ($ck + 2)) { continue }
        if ($i + 1 -lt $b.Length) { $w = [uint32]$b[$i] -bor ([uint32]$b[$i + 1] -shl 8) }
        else { $w = [uint32]$b[$i] }
        $sum += $w
        $sum = ($sum -band 0xFFFF) + ($sum -shr 16)
    }
    if ($b.Length % 2 -eq 1) {
        $sum += $b[$b.Length - 1]
        $sum = ($sum -band 0xFFFF) + ($sum -shr 16)
    }
    $sum = ($sum -band 0xFFFF) + ($sum -shr 16)
    return [uint32]((($sum -band 0xFFFF) + $b.Length) -band 0xFFFFFFFF)
}

function Assert([bool]$cond, [string]$message) {
    if (-not $cond) { Write-Error $message; exit 1 }
}

# --- 1. Default build: resources, flags, checksum, subsystem, timestamp ----
$exe = Join-Path $WorkDir 'default.exe'
& $Markk build $Source -o $exe --cache-dir $cache --backend=native --force -q
if ($LASTEXITCODE -ne 0) { throw "native build failed with exit code $LASTEXITCODE" }

$pe = Read-Pe $exe
Assert ($pe.Subsystem -eq 3) "default subsystem should be 3 (console), got $($pe.Subsystem)"
Assert ((($pe.DllChar -band 0x0040) -ne 0) -and (($pe.DllChar -band 0x0100) -ne 0) -and (($pe.DllChar -band 0x0020) -ne 0)) `
    "DllCharacteristics must include DYNAMIC_BASE|NX_COMPAT|HIGH_ENTROPY_VA, got 0x$('{0:X4}' -f $pe.DllChar)"
Assert ($pe.Timestamp -eq 0) "default TimeDateStamp should be 0, got $($pe.Timestamp)"
Assert ((Get-Checksum $pe) -eq $pe.Checksum) "PE checksum mismatch"
Assert ((@($pe.Sections | Where-Object { $_.Name -eq '.rsrc' })).Count -eq 1) "missing .rsrc section"
Assert ($pe.RsrcRva -ne 0 -and $pe.RsrcSize -gt 0) "resource directory missing"

$text = [Text.Encoding]::UTF8.GetString($pe.Bytes)
Assert ($text.Contains('PerMonitorV2')) "manifest missing PerMonitorV2"
Assert ($text.Contains('asInvoker')) "manifest missing asInvoker"
Assert ($text.Contains('longPathAware')) "manifest missing longPathAware"
Assert ($text.Contains('activeCodePage')) "manifest missing activeCodePage"
Assert ($text.Contains('8e0f7a12-bfb3-4fe8-b9a5-48fd50a15a9a')) "manifest missing Windows 10/11 supportedOS"

$vi = (Get-Item $exe).VersionInfo
Assert ($vi.ProductName -eq 'MKOD') "default ProductName should be MKOD, got '$($vi.ProductName)'"
Assert ($vi.CompanyName -eq 'MKOD') "default CompanyName should be MKOD, got '$($vi.CompanyName)'"
Assert ($vi.FileVersion.StartsWith($markkVersion)) "default FileVersion should start with $markkVersion, got '$($vi.FileVersion)'"

# --- 2. Options: subsystem, version metadata -------------------------------
$optExe = Join-Path $WorkDir 'options.exe'
& $Markk build $Source -o $optExe --cache-dir $cache --backend=native --force -q `
    --subsystem windows --product-name 'TestProduct' --company 'TestCompany' `
    --description 'TestDescription' --file-version 3.4.5.6
if ($LASTEXITCODE -ne 0) { throw "native build with options failed with exit code $LASTEXITCODE" }
$pe2 = Read-Pe $optExe
Assert ($pe2.Subsystem -eq 2) "subsystem windows should be 2, got $($pe2.Subsystem)"
Assert ((Get-Checksum $pe2) -eq $pe2.Checksum) "checksum mismatch with options"
$vi2 = (Get-Item $optExe).VersionInfo
Assert ($vi2.ProductName -eq 'TestProduct') "ProductName option not applied"
Assert ($vi2.CompanyName -eq 'TestCompany') "CompanyName option not applied"
Assert ($vi2.FileDescription -eq 'TestDescription') "FileDescription option not applied"
Assert ($vi2.FileVersion -eq '3.4.5.6') "FileVersion option not applied: $($vi2.FileVersion)"

# --- 3. Custom manifest replaces the built-in one --------------------------
$manifest = Join-Path $WorkDir 'custom.manifest'
Set-Content -Path $manifest -Encoding ASCII -Value @(
    '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>',
    '<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0">',
    '  <description>CustomManifestMarker</description>',
    '</assembly>')
$manExe = Join-Path $WorkDir 'manifest.exe'
& $Markk build $Source -o $manExe --cache-dir $cache --backend=native --force -q --manifest $manifest
if ($LASTEXITCODE -ne 0) { throw "native build with manifest failed" }
$manText = [Text.Encoding]::UTF8.GetString([IO.File]::ReadAllBytes($manExe))
Assert ($manText.Contains('CustomManifestMarker')) "custom manifest was not embedded"
Assert (-not $manText.Contains('PerMonitorV2')) "built-in manifest should be replaced"

# --- 4. Reproducible builds ------------------------------------------------
# Same input and same output name must produce a bit-identical image.
$a = Join-Path $WorkDir 'repro.exe'
& $Markk build $Source -o $a --cache-dir $cache --backend=native --force -q
$ha = (Get-FileHash -LiteralPath $a -Algorithm SHA256).Hash
& $Markk build $Source -o $a --cache-dir $cache --backend=native --force -q
$hb = (Get-FileHash -LiteralPath $a -Algorithm SHA256).Hash
Assert ($ha -eq $hb) "two builds of the same input differ ($ha vs $hb)"

$env:SOURCE_DATE_EPOCH = '1700000000'
$c = Join-Path $WorkDir 'repro_epoch.exe'
& $Markk build $Source -o $c --cache-dir $cache --backend=native --force -q
$hc = (Get-FileHash -LiteralPath $c -Algorithm SHA256).Hash
& $Markk build $Source -o $c --cache-dir $cache --backend=native --force -q
$hd = (Get-FileHash -LiteralPath $c -Algorithm SHA256).Hash
Remove-Item Env:\SOURCE_DATE_EPOCH
Assert ($hc -eq $hd) "two SOURCE_DATE_EPOCH builds differ"
$peC = Read-Pe $c
Assert ($peC.Timestamp -eq 1700000000) "SOURCE_DATE_EPOCH was not applied to TimeDateStamp"
Assert ((Get-Checksum $peC) -eq $peC.Checksum) "checksum mismatch with SOURCE_DATE_EPOCH"

Write-Output "pe_resources OK: checksum, DllCharacteristics=0x$('{0:X4}' -f $pe.DllChar), subsystem, version info, manifest, reproducible"
exit 0
