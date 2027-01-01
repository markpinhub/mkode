# translate_shaders.ps1 - MKOD 1.0.7: one HLSL source, every 3D backend.
#
# Reads scene.hlsl (in this folder) and translates it at build time:
#
#   d3dcompiler_47.dll (Windows) -> DXBC bytecode      Direct3D 11 and 12
#   dxc.exe       (SPIR-V mode)  -> SPIR-V             Vulkan
#   spirv-cross.exe              -> GLSL 330           OpenGL
#
# The results are written into runtime\src\gfx3d_shaders.hpp, which is committed
# together with the generated output, so a user who builds an MKOD program needs
# none of these tools. The whole folder - this script, scene.hlsl, the two
# translators and their licences - ships in the installer as tools\shader, so a
# user who wants to translate a shader of their own runs this script in place
# (or `-Pack out.g3dpack` for `std.gfx3d.Shader.load`).
#
# Usage (from the MKOD source tree, or from <MKOD>\tools\shader once installed):
#   powershell -ExecutionPolicy Bypass -File tools\shader\translate_shaders.ps1
#   powershell -ExecutionPolicy Bypass -File tools\shader\translate_shaders.ps1 -Source my.hlsl -Pack my.g3dpack
#   powershell -ExecutionPolicy Bypass -File tools\shader\translate_shaders.ps1 -Check
#
# Options:
#   -Source <file>   HLSL source (default scene.hlsl next to this script)
#   -Out <file>      generated header (default runtime\src\gfx3d_shaders.hpp in
#                    the MKOD source tree, otherwise gfx3d_shaders.hpp next to
#                    this script)
#   -Pack <file>     also write a .g3dpack shader pack for std.gfx3d.Shader.load
#   -Check           translate into a temp folder and fail when the header is not
#                    byte-identical (used by the release gate)
#   -ToolsDir <dir>  folder with dxc.exe / spirv-cross.exe (default: the folder
#                    this script is in, then tools\shader of the source tree)
#   -DxbcTool <tool> auto (default), d3dcompiler or fxc: which compiler produces
#                    the Direct3D 11/12 bytecode
#
# No Windows SDK is needed: the DXBC step calls D3DCompile in
# %SystemRoot%\System32\d3dcompiler_47.dll (a Windows component, the same
# compiler fxc.exe wraps) and produces byte-identical bytecode. fxc.exe is only
# used when that DLL is missing or `-DxbcTool fxc` asks for it.

[CmdletBinding()]
param(
    [string]$Source,
    [string]$Out,
    [string]$Pack,
    [string]$ToolsDir,
    [ValidateSet('auto', 'd3dcompiler', 'fxc')][string]$DxbcTool = 'auto',
    [switch]$Check
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$here = $PSScriptRoot
# The script runs in two layouts and finds everything next to itself in both:
#   source tree  <root>\tools\shader\translate_shaders.ps1, header in <root>\runtime\src
#   installed    <MKOD>\tools\shader\translate_shaders.ps1, no runtime\src
# The source tree is whichever folder up the chain owns runtime\src.
$root = ''
$probe = $here
for ($depth = 0; $depth -lt 3; $depth++) {
    if (Test-Path -LiteralPath (Join-Path $probe 'runtime\src')) { $root = $probe; break }
    $parent = Split-Path -Parent $probe
    if (-not $parent -or $parent -eq $probe) { break }
    $probe = $parent
}
$sourceTree = ($root -ne '')
if (-not $root) { $root = Split-Path -Parent $here }
if (-not $Source) { $Source = Join-Path $here 'scene.hlsl' }
if (-not $Out) {
    if ($sourceTree) { $Out = Join-Path $root 'runtime\src\gfx3d_shaders.hpp' }
    else { $Out = Join-Path $here 'gfx3d_shaders.hpp' }
}
if (-not $ToolsDir) {
    if (Test-Path -LiteralPath (Join-Path $here 'dxc.exe')) { $ToolsDir = $here }
    else { $ToolsDir = Join-Path $root 'tools\shader' }
}

$Source = (Resolve-Path -LiteralPath $Source).Path
$Out = [System.IO.Path]::GetFullPath($Out)

# The Vulkan bindings are fixed: cbuffers keep their register number (b0 -> 0,
# b1 -> 1), the texture and the sampler move to 100 and 200 so the three
# descriptor kinds never collide. The reflection check below verifies them.
$textureShift = 100
$samplerShift = 200

function Find-Tool([string]$name, [string[]]$candidates) {
    foreach ($candidate in $candidates) {
        if ($candidate -and (Test-Path -LiteralPath $candidate)) { return (Resolve-Path -LiteralPath $candidate).Path }
    }
    $command = Get-Command $name -ErrorAction SilentlyContinue
    if ($command) { return $command.Source }
    return ''
}

# --- locate the translators --------------------------------------------------
$dxc = Find-Tool 'dxc.exe' @((Join-Path $ToolsDir 'dxc.exe'))
$spirvCross = Find-Tool 'spirv-cross.exe' @((Join-Path $ToolsDir 'spirv-cross.exe'))
if (-not $dxc) { throw "dxc.exe not found (looked in $ToolsDir and PATH)" }
if (-not $spirvCross) { throw "spirv-cross.exe not found (looked in $ToolsDir and PATH)" }

# --- the DXBC compiler --------------------------------------------------------
# Direct3D 11 and 12 take DXBC bytecode. `d3dcompiler_47.dll` ships with Windows
# and exposes the very compiler fxc.exe is a front end for (`D3DCompile`), so the
# DXBC step needs no Windows SDK - a machine with no SDK and no fxc.exe in PATH
# still translates all three formats. The two compilers produce byte-identical
# bytecode for the default shader; `-DxbcTool fxc` forces the standalone tool.
$d3dCompilerDll = Join-Path $env:SystemRoot 'System32\d3dcompiler_47.dll'
$dxbcCompiler = ''
if ($DxbcTool -ne 'fxc' -and (Test-Path -LiteralPath $d3dCompilerDll)) { $dxbcCompiler = 'd3dcompiler' }
if ($dxbcCompiler -eq '' -and $DxbcTool -ne 'd3dcompiler') {
    $fxc = Find-Tool 'fxc.exe' @()
    if (-not $fxc) {
        $kits = @("${env:ProgramFiles(x86)}\Windows Kits\10\bin", "$env:ProgramFiles\Windows Kits\10\bin")
        foreach ($kit in $kits) {
            if (-not (Test-Path -LiteralPath $kit)) { continue }
            $versions = @(Get-ChildItem -LiteralPath $kit -Directory | Sort-Object Name -Descending)
            foreach ($version in $versions) {
                $candidate = Join-Path $version.FullName 'x64\fxc.exe'
                if (Test-Path -LiteralPath $candidate) { $fxc = $candidate; break }
            }
            if ($fxc) { break }
        }
    }
    if ($fxc) { $dxbcCompiler = 'fxc' }
}
if ($dxbcCompiler -eq '') {
    throw ("no DXBC compiler: $d3dCompilerDll is missing and fxc.exe (Windows SDK) was not found")
}

if ($dxbcCompiler -eq 'd3dcompiler') {
    # D3DCompile through P/Invoke: a Windows component, no SDK and no external
    # tool, so the build works on a machine that never installed one.
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;

public static class MkodDxbc {
    [DllImport("d3dcompiler_47.dll", CallingConvention = CallingConvention.StdCall, CharSet = CharSet.Ansi)]
    private static extern int D3DCompile(byte[] source, UIntPtr sourceSize, string sourceName,
        IntPtr defines, IntPtr include, string entryPoint, string target,
        uint flags1, uint flags2, out IntPtr code, out IntPtr errors);

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    private delegate IntPtr GetPointerFn(IntPtr self);
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    private delegate UIntPtr GetSizeFn(IntPtr self);
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    private delegate uint ReleaseFn(IntPtr self);

    private static T Slot<T>(IntPtr comObject, int index) {
        IntPtr vtable = Marshal.ReadIntPtr(comObject);
        return (T)(object)Marshal.GetDelegateForFunctionPointer(
            Marshal.ReadIntPtr(vtable, index * IntPtr.Size), typeof(T));
    }

    private static string BlobText(IntPtr blob) {
        if (blob == IntPtr.Zero) { return ""; }
        try {
            IntPtr pointer = Slot<GetPointerFn>(blob, 3)(blob);
            ulong size = Slot<GetSizeFn>(blob, 4)(blob).ToUInt64();
            if (pointer == IntPtr.Zero || size == 0) { return ""; }
            byte[] text = new byte[size];
            Marshal.Copy(pointer, text, 0, text.Length);
            return System.Text.Encoding.ASCII.GetString(text);
        } finally {
            Slot<ReleaseFn>(blob, 2)(blob);
        }
    }

    public static byte[] Compile(string path, string entryPoint, string target) {
        byte[] source = System.IO.File.ReadAllBytes(path);
        IntPtr code, errors;
        int hr = D3DCompile(source, (UIntPtr)source.Length, path, IntPtr.Zero, IntPtr.Zero,
            entryPoint, target, 0, 0, out code, out errors);
        string message = BlobText(errors);
        if (hr < 0) {
            throw new Exception("D3DCompile(" + entryPoint + ", " + target + ") failed: 0x" +
                hr.ToString("X8") + "\n" + message);
        }
        try {
            IntPtr pointer = Slot<GetPointerFn>(code, 3)(code);
            ulong size = Slot<GetSizeFn>(code, 4)(code).ToUInt64();
            byte[] bytecode = new byte[size];
            Marshal.Copy(pointer, bytecode, 0, bytecode.Length);
            return bytecode;
        } finally {
            Slot<ReleaseFn>(code, 2)(code);
        }
    }
}
'@ -Language CSharp
    Write-Host ("dxbc       : " + $d3dCompilerDll + " (D3DCompile, no Windows SDK needed)")
} else {
    Write-Host ("dxbc       : " + $fxc + " (fxc.exe)")
}
Write-Host ("dxc        : " + $dxc)
Write-Host ("spirv-cross: " + $spirvCross)

$work = Join-Path ([System.IO.Path]::GetTempPath()) ('mkod-shader-' + [Guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Force -Path $work | Out-Null

function Invoke-Tool([string]$exe, [string[]]$arguments, [string]$what) {
    $output = & $exe @arguments 2>&1 | Out-String
    if ($LASTEXITCODE -ne 0) {
        throw "$what failed (exit code $LASTEXITCODE):`n$output"
    }
    return $output
}

# --- translate ----------------------------------------------------------------
# The programs the runtime draws with. Every one is a vertex entry point and a
# pixel entry point of scene.hlsl; an entry point used by several programs is
# compiled once and shared.
$programs = @(
    @{ Name = 'Scene';     Vs = 'VSMain';  Ps = 'PSMain';      Legacy = $true },
    @{ Name = 'Skin';      Vs = 'VSSkin';  Ps = 'PSMain' },
    @{ Name = 'Shadow';    Vs = 'VSMain';  Ps = 'PSShadow' },
    @{ Name = 'Sky';       Vs = 'VSSky';   Ps = 'PSSky' },
    @{ Name = 'Bright';    Vs = 'VSPost';  Ps = 'PSBright' },
    @{ Name = 'Blur';      Vs = 'VSPost';  Ps = 'PSBlur' },
    @{ Name = 'Composite'; Vs = 'VSPost';  Ps = 'PSComposite' }
)

$shifts = @('-fvk-b-shift', '0', '0', '-fvk-t-shift', "$textureShift", '0',
            '-fvk-s-shift', "$samplerShift", '0')

# One entry point of scene.hlsl in every format: DXBC, SPIR-V, GLSL 330 and the
# reflection of the SPIR-V.
function Compile-Entry([string]$entry, [string]$kind) {
    $fxcProfile = if ($kind -eq 'vs') { 'vs_5_0' } else { 'ps_5_0' }
    $dxcProfile = if ($kind -eq 'vs') { 'vs_6_0' } else { 'ps_6_0' }
    $cso = Join-Path $work "$entry.dxbc"
    $spv = Join-Path $work "$entry.spv"
    $glsl = Join-Path $work "$entry.glsl"
    $json = Join-Path $work "$entry.json"

    if ($dxbcCompiler -eq 'd3dcompiler') {
        $csoBytes = [MkodDxbc]::Compile($Source, $entry, $fxcProfile)
        [System.IO.File]::WriteAllBytes($cso, $csoBytes)
    } else {
        Invoke-Tool $fxc @('/nologo', '/T', $fxcProfile, '/E', $entry, '/Fo', $cso, $Source) "fxc ($entry)" | Out-Null
    }
    Invoke-Tool $dxc (@('-spirv', '-T', $dxcProfile, '-E', $entry) + $shifts + @('-Fo', $spv, $Source)) "dxc ($entry)" | Out-Null
    Invoke-Tool $spirvCross @($spv, '--version', '330', '--output', $glsl) "spirv-cross ($entry)" | Out-Null
    Invoke-Tool $spirvCross @($spv, '--reflect', '--output', $json) "spirv-cross reflection ($entry)" | Out-Null

    $result = @{ Entry = $entry; Kind = $kind }
    $result.Cso = [System.IO.File]::ReadAllBytes($cso)
    $result.Spv = [System.IO.File]::ReadAllBytes($spv)
    # The GLSL is stored without the 420pack guard: the runtime binds the uniform
    # blocks with glUniformBlockBinding, so no explicit binding layout is needed.
    $text = [System.IO.File]::ReadAllText($glsl)
    $text = $text -replace "(?m)^#ifdef GL_ARB_shading_language_420pack\r?\n", ''
    $text = $text -replace "(?m)^#extension GL_ARB_shading_language_420pack : require\r?\n", ''
    $text = $text -replace "(?m)^#endif\r?\n", ''
    $text = $text -replace 'layout\(binding = [0-9]+, std140\)', 'layout(std140)'
    # spirv-cross names the vertex outputs `out_var_X` and the fragment inputs
    # `in_var_X`, so the two stages would not match at link time. Both sides are
    # renamed to `vary_X`; the vertex attributes (in_var_*) and the pixel output
    # (out_var_SV_TARGET) keep their names.
    if ($kind -eq 'vs') {
        $text = $text -replace 'out_var_', 'vary_'
    } else {
        $text = $text -replace 'in_var_', 'vary_'
    }
    $result.Glsl = ($text -replace "`r`n", "`n").Trim() + "`n"
    $result.Reflect = ([System.IO.File]::ReadAllText($json) | ConvertFrom-Json)
    return $result
}

$compiled = @{}
foreach ($program in $programs) {
    $vsKey = 'vs:' + $program.Vs
    $psKey = 'ps:' + $program.Ps
    if (-not $compiled.ContainsKey($vsKey)) { $compiled[$vsKey] = Compile-Entry $program.Vs 'vs' }
    if (-not $compiled.ContainsKey($psKey)) { $compiled[$psKey] = Compile-Entry $program.Ps 'ps' }
    $program.VsStage = $compiled[$vsKey]
    $program.PsStage = $compiled[$psKey]
}

# --- verify the bindings the runtime uses -------------------------------------
$scene = $programs | Where-Object { $_.Name -eq 'Scene' }
$ps = $scene.PsStage
$reflection = $ps.Reflect
$textureBinding = -1
$samplerBinding = -1
$extraBinding = -1
$extraSamplerBinding = -1
foreach ($image in @($reflection.separate_images)) {
    if ($image -and $image.name -eq 'uTexture') { $textureBinding = [int]$image.binding }
    if ($image -and $image.name -eq 'uExtra') { $extraBinding = [int]$image.binding }
}
foreach ($sampler in @($reflection.separate_samplers)) {
    if ($sampler -and $sampler.name -eq 'uSampler') { $samplerBinding = [int]$sampler.binding }
    if ($sampler -and $sampler.name -eq 'uExtraSampler') { $extraSamplerBinding = [int]$sampler.binding }
}
if ($textureBinding -ne $textureShift -or $samplerBinding -ne $samplerShift) {
    throw "unexpected Vulkan bindings: uTexture=$textureBinding uSampler=$samplerBinding (expected $textureShift and $samplerShift)"
}
if ($extraBinding -ne ($textureShift + 1) -or $extraSamplerBinding -ne ($samplerShift + 1)) {
    throw "unexpected Vulkan bindings: uExtra=$extraBinding uExtraSampler=$extraSamplerBinding (expected $($textureShift + 1) and $($samplerShift + 1))"
}
$uniformBuffers = @{}
$blockSizes = @{}
$blockSets = @{}
foreach ($block in @($reflection.ubos)) {
    if (-not $block) { continue }
    $name = [string]$block.name
    if ($name.Contains('.')) { $name = $name.Substring($name.LastIndexOf('.') + 1) }
    $uniformBuffers[$name] = [int]$block.binding
    $blockSizes[$name] = [int]$block.block_size
    $blockSets[$name] = [int]$block.set
}
if (-not $uniformBuffers.ContainsKey('Frame') -or -not $uniformBuffers.ContainsKey('Object')) {
    throw "the reflection does not contain the Frame and Object uniform buffers: $($uniformBuffers.Keys -join ', ')"
}
$frameBinding = $uniformBuffers['Frame']
$objectBinding = $uniformBuffers['Object']
$frameSize = $blockSizes['Frame']
$objectSize = $blockSizes['Object']
if ($frameBinding -ne 0 -or $objectBinding -ne 1) {
    throw "unexpected uniform buffer bindings: Frame=$frameBinding Object=$objectBinding (expected 0 and 1)"
}
if ($blockSets['Frame'] -ne 0 -or $blockSets['Object'] -ne 0) {
    throw "unexpected uniform buffer descriptor sets: Frame=$($blockSets['Frame']) Object=$($blockSets['Object']) (expected 0)"
}

# The sampler names in the generated GLSL (spirv-cross combines image + sampler
# for OpenGL); the runtime assigns the first one texture unit 0 and the second
# one unit 1.
$samplerName = ''
$sampler2Name = ''
foreach ($match in [regex]::Matches($ps.Glsl, 'uniform sampler2D ([A-Za-z_][A-Za-z0-9_]*);')) {
    $name = $match.Groups[1].Value
    if ($name -like '*uExtra*') { $sampler2Name = $name }
    elseif ($samplerName -eq '') { $samplerName = $name }
}
if (-not $samplerName) { throw 'the generated GLSL has no sampler2D uniform' }
if (-not $sampler2Name) { throw 'the generated GLSL has no second sampler2D uniform' }

# --- emit the header -----------------------------------------------------------
function Format-Bytes([byte[]]$bytes, [int]$indent) {
    $pad = ' ' * $indent
    $lines = New-Object System.Collections.Generic.List[string]
    for ($i = 0; $i -lt $bytes.Length; $i += 16) {
        $count = [Math]::Min(16, $bytes.Length - $i)
        $chunk = New-Object System.Collections.Generic.List[string]
        for ($j = 0; $j -lt $count; $j++) {
            $chunk.Add(('0x{0:X2}' -f $bytes[$i + $j]))
        }
        $lines.Add($pad + ($chunk -join ',') + ',')
    }
    return $lines
}

function Format-Text([string]$text, [int]$indent) {
    $pad = ' ' * $indent
    $lines = New-Object System.Collections.Generic.List[string]
    foreach ($line in ($text -split "`n")) {
        $escaped = $line.Replace('\', '\\').Replace('"', '\"')
        $lines.Add($pad + '"' + $escaped + '\n"')
    }
    return $lines
}

$builder = New-Object System.Collections.Generic.List[string]
$builder.Add('// runtime/src/gfx3d_shaders.hpp - GENERATED FILE, do not edit.')
$builder.Add('//')
$builder.Add('// Written by tools\shader\translate_shaders.ps1 from tools\shader\scene.hlsl:')
$builder.Add('//   d3dcompiler_47.dll (D3DCompile) -> DXBC (Direct3D 11 and 12), dxc -> SPIR-V (Vulkan),')
$builder.Add('//   spirv-cross -> GLSL 330 (OpenGL).')
$builder.Add('//')
$builder.Add('// Re-run the script after editing the HLSL source; the header is committed so')
$builder.Add('// that building an MKOD program needs none of the tools.')
$builder.Add('#pragma once')
$builder.Add('')
$builder.Add('#include <cstddef>')
$builder.Add('#include <cstdint>')
$builder.Add('')
$builder.Add('namespace mkod_gfx3d_shaders {')
$builder.Add('')
$builder.Add('// Constant buffer sizes (bytes) of the default shader.')
$builder.Add("inline constexpr uint32_t kFrameSize = $frameSize;   // uModel, uViewProj, uLightDir, uLightColor")
$builder.Add("inline constexpr uint32_t kObjectSize = $objectSize;   // uTint")
$builder.Add('')
$builder.Add('// Vulkan descriptor layout (set 0), verified against spirv-cross reflection.')
$builder.Add('inline constexpr uint32_t kVkSet = 0;')
$builder.Add("inline constexpr uint32_t kVkFrameBinding = $frameBinding;")
$builder.Add("inline constexpr uint32_t kVkObjectBinding = $objectBinding;")
$builder.Add("inline constexpr uint32_t kVkTextureBinding = $textureBinding;")
$builder.Add("inline constexpr uint32_t kVkSamplerBinding = $samplerBinding;")
$builder.Add("inline constexpr uint32_t kVkExtraTextureBinding = $extraBinding;")
$builder.Add("inline constexpr uint32_t kVkExtraSamplerBinding = $extraSamplerBinding;")
$builder.Add('')
$builder.Add('// Uniform block bindings used by the OpenGL backend.')
$builder.Add('inline constexpr uint32_t kGlFrameBinding = 0;')
$builder.Add('inline constexpr uint32_t kGlObjectBinding = 1;')
$builder.Add("inline constexpr const char* kGlSamplerName = `"$samplerName`";")
$builder.Add("inline constexpr const char* kGlSampler2Name = `"$sampler2Name`";")
$builder.Add('')
$builder.Add('// GLSL uniform block names (spirv-cross names them after the HLSL cbuffer).')
$builder.Add('inline constexpr const char* kGlFrameBlock = "type_Frame";')
$builder.Add('inline constexpr const char* kGlObjectBlock = "type_Object";')
$builder.Add('')

# The scene program keeps the historical names (kVsDxbc, kPsGlsl, ...); every
# other program is prefixed with its name (kSkinVsDxbc, kSkyPsGlsl, ...).
function Add-Stage([string]$prefix, [string]$suffix, [hashtable]$stage) {
    $builder.Add("inline constexpr unsigned char k${prefix}${suffix}Dxbc[] = {")
    foreach ($line in (Format-Bytes $stage.Cso 4)) { $builder.Add($line) }
    $builder.Add('};')
    $builder.Add("inline constexpr uint32_t k${prefix}${suffix}DxbcSize = sizeof(k${prefix}${suffix}Dxbc);")
    $builder.Add('')
    $builder.Add("inline constexpr unsigned char k${prefix}${suffix}Spv[] = {")
    foreach ($line in (Format-Bytes $stage.Spv 4)) { $builder.Add($line) }
    $builder.Add('};')
    $builder.Add("inline constexpr uint32_t k${prefix}${suffix}SpvSize = sizeof(k${prefix}${suffix}Spv);")
    $builder.Add('')
    $builder.Add("inline constexpr const char* k${prefix}${suffix}Glsl =")
    $textLines = @(Format-Text $stage.Glsl 4)
    for ($i = 0; $i -lt $textLines.Count; $i++) {
        $tail = if ($i -lt $textLines.Count - 1) { '' } else { ';' }
        $builder.Add($textLines[$i] + $tail)
    }
    $builder.Add('')
}

foreach ($program in $programs) {
    $prefix = if ($program.ContainsKey('Legacy') -and $program.Legacy) { '' } else { [string]$program.Name }
    $builder.Add("// --- the $($program.Name) program: $($program.Vs) / $($program.Ps) ------------------------------")
    Add-Stage $prefix 'Vs' $program.VsStage
    Add-Stage $prefix 'Ps' $program.PsStage
}
$builder.Add('}  // namespace mkod_gfx3d_shaders')
$builder.Add('')

$headerText = ($builder -join "`r`n")
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)

if ($Check) {
    if (-not (Test-Path -LiteralPath $Out)) { throw "the generated header does not exist: $Out (pass -Out <file>)" }
    $existing = [System.IO.File]::ReadAllText($Out)
    if ($existing -ne $headerText) {
        throw "the generated header is out of date: $Out (re-run tools\shader\translate_shaders.ps1)"
    }
    Write-Host 'shader header is up to date'
} else {
    $outDir = Split-Path -Parent $Out
    if (-not (Test-Path -LiteralPath $outDir)) { New-Item -ItemType Directory -Force -Path $outDir | Out-Null }
    [System.IO.File]::WriteAllText($Out, $headerText, $utf8NoBom)
    Write-Host ("wrote " + $Out + " (" + $headerText.Length + " chars)")
}

# --- optional shader pack for std.gfx3d.Shader.load ----------------------------
if ($Pack) {
    $packPath = [System.IO.Path]::GetFullPath($Pack)
    $packDir = Split-Path -Parent $packPath
    if ($packDir -and -not (Test-Path -LiteralPath $packDir)) {
        New-Item -ItemType Directory -Force -Path $packDir | Out-Null
    }
    $sections = New-Object System.Collections.Generic.List[object]
    foreach ($stage in @(@{ Key = 'Vs'; Data = $scene.VsStage }, @{ Key = 'Ps'; Data = $scene.PsStage })) {
        $key = $stage.Key
        $dxbcKind = if ($key -eq 'Vs') { 1 } else { 2 }
        $spvKind = if ($key -eq 'Vs') { 3 } else { 4 }
        $glslKind = if ($key -eq 'Vs') { 5 } else { 6 }
        $sections.Add(@{ Kind = $dxbcKind; Data = [byte[]]$stage.Data.Cso })
        $sections.Add(@{ Kind = $spvKind; Data = [byte[]]$stage.Data.Spv })
        $sections.Add(@{ Kind = $glslKind; Data = $utf8NoBom.GetBytes([string]$stage.Data.Glsl) })
    }
    $stream = [System.IO.File]::Create($packPath)
    try {
        $writer = New-Object System.IO.BinaryWriter($stream)
        $writer.Write([uint32]0x44334B4D)   # "MK3D"
        $writer.Write([uint32]1)            # format version
        $writer.Write([uint32]$sections.Count)
        foreach ($section in $sections) {
            $writer.Write([uint32]$section.Kind)
            $writer.Write([uint32]$section.Data.Length)
            $writer.Write([byte[]]$section.Data)
        }
        $writer.Flush()
    } finally {
        $stream.Dispose()
    }
    Write-Host ("wrote shader pack " + $packPath + " (" + (Get-Item -LiteralPath $packPath).Length + " bytes)")
}

Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
exit 0
