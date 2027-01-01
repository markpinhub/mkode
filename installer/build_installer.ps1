# Builds dist\MKOD-1.0.5-Setup.exe: a self-contained console installer.
#
#   1. packs the portable distribution (default dist\mkod-1.0.5) into a stored
#      (uncompressed) ZIP archive and embeds it as an RCDATA resource;
#   2. compiles installer\main.cpp with MSVC (/MT static CRT) and links the
#      resource, producing the setup executable.
#
# Usage:
#   powershell -ExecutionPolicy Bypass -File installer\build_installer.ps1
#   powershell -ExecutionPolicy Bypass -File installer\build_installer.ps1 -Clean
#
# The MSVC environment is located through %MKOD_VSDEVCMD% or the usual Visual
# Studio 18/2022 installation folders, the same way the compiler backend finds
# VsDevCmd.bat.

[CmdletBinding()]
param(
    [string]$DistDir,
    [string]$OutFile,
    [string]$VsDevCmd,
    # The CMake build directory that holds the version dispatcher: bin\mkod.exe
    # for a single-config generator (Ninja) or bin\Release\mkod.exe for a
    # multi-config one (Visual Studio). Defaults to <repo>\build.
    [string]$BuildDir,
    [switch]$Clean
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot

# The installer version follows installer\main.cpp (`kVersion`), so a version
# bump is one edit there and the default paths, the resource strings and the
# VSIX name follow.
$installerMain = Join-Path $PSScriptRoot 'main.cpp'
$versionMatch = [regex]::Match((Get-Content -LiteralPath $installerMain -Raw),
    'kVersion\[\] = L"([0-9]+\.[0-9]+\.[0-9]+)"')
if (-not $versionMatch.Success) { throw "cannot read kVersion from $installerMain" }
$version = $versionMatch.Groups[1].Value
$versionNumbers = ($version -split '\.') -join ','
if (-not $DistDir) { $DistDir = Join-Path $root "dist\mkod-$version" }
if (-not $OutFile) { $OutFile = Join-Path $root "dist\MKOD-$version-Setup.exe" }
$OutFile = [System.IO.Path]::GetFullPath($OutFile)

$DistDir = (Resolve-Path -LiteralPath $DistDir).Path
$mainCpp = Join-Path $PSScriptRoot 'main.cpp'
if (-not (Test-Path -LiteralPath $mainCpp)) { throw "installer source not found: $mainCpp" }

# The version dispatcher is built by CMake as bin\mkod.exe (Ninja) or
# bin\Release\mkod.exe (Visual Studio). The payload
# ships it twice (bin\mkod.exe and bin\markk.exe); setup copies that folder to
# <root>\bin and keeps only the compiler in <root>\<version>\.
if (-not $BuildDir) { $BuildDir = Join-Path $root 'build' }
$shimSource = $null
foreach ($candidate in @((Join-Path $BuildDir 'bin\mkod.exe'), (Join-Path $BuildDir 'bin\Release\mkod.exe'))) {
    if (Test-Path -LiteralPath $candidate) { $shimSource = $candidate; break }
}
if (-not $shimSource) {
    throw "version dispatcher not found under $BuildDir (run 'cmake --build <dir> --target mkod_shim' first)"
}
$shimDir = Join-Path $DistDir 'bin'
New-Item -ItemType Directory -Force -Path $shimDir | Out-Null
Copy-Item -LiteralPath $shimSource -Destination (Join-Path $shimDir 'mkod.exe') -Force
Copy-Item -LiteralPath $shimSource -Destination (Join-Path $shimDir 'markk.exe') -Force

# Build the language-extension packages straight into the payload so the
# installer always embeds fresh copies: the VS Code VSIX and the Visual Studio
# extension next to the drop-in descriptors.
$extensionsScript = Join-Path $root 'extensions\build_extensions.ps1'
if (-not (Test-Path -LiteralPath $extensionsScript)) {
    throw "extensions build script not found: $extensionsScript"
}
Write-Host 'Building IDE language extensions...'
& $extensionsScript -OutDir (Join-Path $DistDir 'extensions')

# The source/payload layout must be clean before anything is packed.
$layoutScript = Join-Path $root 'scripts\check_repo_layout.ps1'
if (-not (Test-Path -LiteralPath $layoutScript)) {
    throw "layout checker not found: $layoutScript"
}
& powershell -NoProfile -ExecutionPolicy Bypass -File $layoutScript -Payload $DistDir
if ($LASTEXITCODE -ne 0) {
    throw "distribution layout check failed for $DistDir"
}

$required = @(
    'markk.exe',
    'mkod.cmd',
    'markk.cmd',
    'bin\mkod.exe',
    'bin\markk.exe',
    'README.md',
    'PROMPT_FOR_AI_MODELS.MD',
    'LICENSE',
    'VERSION.txt',
    'mkod_rt.dll',
    'runtime\lib\mkod_rtlib.lib',
    'runtime\lib\mkod_rt.lib',
    'runtime\lib\WebView2LoaderStatic.lib',
    'runtime\include\mkod\runtime.hpp',
    'std\core.mkod',
    'std\sb.mkod',
    'std\strings.mkod',
    'std\collections.mkod',
    'std\random.mkod',
    'std\datetime.mkod',
    'std\test.mkod',
    'std\process.mkod',
    'std\term.mkod',
    'std\uuid.mkod',
    'std\url.mkod',
    'std\csv.mkod',
    'std\crypto.mkod',
    'std\encoding.mkod',
    'std\xml.mkod',
    'std\regex.mkod',
    'std\zip.mkod',
    'std\dialog.mkod',
    'std\clipboard.mkod',
    'std\registry.mkod',
    'std\websocket.mkod',
    'std\webview.mkod',
    # MKOD 1.0.7: the 3D API, the desktop-app framework and the tray module.
    'std\gfx3d.mkod',
    'std\app.mkod',
    'std\tray.mkod',
    # MKOD 1.0.7: the UI layer, the game stack and the editor document.
    'std\imgui.mkod',
    'std\assets.mkod',
    'std\audio.mkod',
    'std\physics.mkod',
    'std\engine.mkod',
    'std\multiplayer.mkod',
    'std\editor.mkod',
    # MKOD 1.0.7: the HLSL translators, the script that drives them and the
    # default shader source, all shipped with their licences so a user can
    # translate a shader of their own.
    'tools\shader\dxc.exe',
    'tools\shader\dxcompiler.dll',
    'tools\shader\spirv-cross.exe',
    'tools\shader\translate_shaders.ps1',
    'tools\shader\scene.hlsl',
    'tools\shader\LICENSE-dxc-MIT.txt',
    'tools\shader\LICENSE-dxc-LLVM.txt',
    'tools\shader\LICENSE-spirv-cross.txt',
    "extensions\vscode\mkod-$version.vsix",
    'extensions\windsurf\README.md',
    'extensions\jetbrains\mkod-lsp.json',
    "extensions\visualstudio\mkod-visualstudio-$version.vsix",
    'extensions\neovim\lsp\mkod.lua',
    'extensions\neovim\ftdetect\mkod.lua',
    'extensions\vim\plugin\mkod_lsp.vim',
    'extensions\vim\ftdetect\mkod.vim',
    'extensions\sublime\mkod.sublime-syntax',
    'extensions\sublime\LSP-mkod.sublime-settings',
    'extensions\notepadpp\userDefineLangs\mkod.xml',
    'extensions\notepadpp\mkod-lsp.xml',
    'extensions\kate\lspclient\mkod.json',
    'extensions\kate\syntax\mkod.xml',
    'extensions\zed\settings.json',
    'extensions\helix\languages.toml',
    'extensions\emacs\mkod-lsp.el',
    'extensions\emacs\init.el'
)
foreach ($item in $required) {
    if (-not (Test-Path -LiteralPath (Join-Path $DistDir $item))) {
        throw "distribution is incomplete: '$item' is missing from $DistDir"
    }
}

$stageDir = Join-Path $PSScriptRoot 'build'
if ($Clean -and (Test-Path -LiteralPath $stageDir)) {
    Remove-Item -LiteralPath $stageDir -Recurse -Force
}
New-Item -ItemType Directory -Force -Path $stageDir | Out-Null

# ---------------------------------------------------------------------------
# 1. Payload archive (stored ZIP, so the installer needs no decompressor)
#    The archive is written by hand: every entry uses method 0 (store) and
#    carries a correct CRC-32, so it is both a valid ZIP and trivial for the
#    C++ installer to read.
# ---------------------------------------------------------------------------
$zipCode = @'
using System;
using System.Collections.Generic;
using System.IO;
using System.Text;

public static class MkodZipWriter
{
    private static readonly uint[] Table = BuildTable();

    private static uint[] BuildTable()
    {
        uint[] table = new uint[256];
        for (uint i = 0; i < 256; i++)
        {
            uint c = i;
            for (int k = 0; k < 8; k++)
            {
                if ((c & 1) != 0) c = 0xEDB88320u ^ (c >> 1);
                else c >>= 1;
            }
            table[i] = c;
        }
        return table;
    }

    private static uint Crc32(byte[] data)
    {
        uint crc = 0xFFFFFFFFu;
        for (int i = 0; i < data.Length; i++)
            crc = Table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
        return crc ^ 0xFFFFFFFFu;
    }

    private static void WriteU16(BinaryWriter w, ushort v) { w.Write(v); }
    private static void WriteU32(BinaryWriter w, uint v) { w.Write(v); }

    public static int CreateStored(string zipPath, string rootDir)
    {
        rootDir = Path.GetFullPath(rootDir).TrimEnd('\\');
        List<string> files = new List<string>(Directory.GetFiles(rootDir, "*", SearchOption.AllDirectories));
        files.Sort(StringComparer.Ordinal);
        List<string> names = new List<string>();
        List<uint> crcs = new List<uint>();
        List<uint> sizes = new List<uint>();
        List<uint> offsets = new List<uint>();
        using (FileStream fs = new FileStream(zipPath, FileMode.Create, FileAccess.Write))
        using (BinaryWriter w = new BinaryWriter(fs))
        {
            foreach (string file in files)
            {
                string relative = file.Substring(rootDir.Length + 1).Replace('\\', '/');
                byte[] nameBytes = Encoding.UTF8.GetBytes(relative);
                byte[] data = File.ReadAllBytes(file);
                uint crc = Crc32(data);
                uint offset = (uint)fs.Position;
                WriteU32(w, 0x04034b50u);
                WriteU16(w, 20);
                WriteU16(w, 0x0800);
                WriteU16(w, 0);
                WriteU16(w, 0);
                WriteU16(w, 0x21);
                WriteU32(w, crc);
                WriteU32(w, (uint)data.Length);
                WriteU32(w, (uint)data.Length);
                WriteU16(w, (ushort)nameBytes.Length);
                WriteU16(w, 0);
                w.Write(nameBytes);
                w.Write(data);
                names.Add(relative);
                crcs.Add(crc);
                sizes.Add((uint)data.Length);
                offsets.Add(offset);
            }
            uint centralStart = (uint)fs.Position;
            for (int i = 0; i < names.Count; i++)
            {
                byte[] nameBytes = Encoding.UTF8.GetBytes(names[i]);
                WriteU32(w, 0x02014b50u);
                WriteU16(w, 20);
                WriteU16(w, 20);
                WriteU16(w, 0x0800);
                WriteU16(w, 0);
                WriteU16(w, 0);
                WriteU16(w, 0x21);
                WriteU32(w, crcs[i]);
                WriteU32(w, sizes[i]);
                WriteU32(w, sizes[i]);
                WriteU16(w, (ushort)nameBytes.Length);
                WriteU16(w, 0);
                WriteU16(w, 0);
                WriteU16(w, 0);
                WriteU16(w, 0);
                WriteU32(w, 0);
                WriteU32(w, offsets[i]);
                w.Write(nameBytes);
            }
            uint centralSize = (uint)fs.Position - centralStart;
            WriteU32(w, 0x06054b50u);
            WriteU16(w, 0);
            WriteU16(w, 0);
            WriteU16(w, (ushort)names.Count);
            WriteU16(w, (ushort)names.Count);
            WriteU32(w, centralSize);
            WriteU32(w, centralStart);
            WriteU16(w, 0);
        }
        return names.Count;
    }
}
'@
Add-Type -TypeDefinition $zipCode -Language CSharp | Out-Null

$payloadPath = Join-Path $stageDir 'payload.zip'
if (Test-Path -LiteralPath $payloadPath) { Remove-Item -LiteralPath $payloadPath -Force }
$entryCount = [MkodZipWriter]::CreateStored($payloadPath, $DistDir)
Write-Host ("payload : {0} files, {1:N0} bytes -> {2}" -f `
    $entryCount, (Get-Item -LiteralPath $payloadPath).Length, $payloadPath)


# ---------------------------------------------------------------------------
# 2. Resource script (payload + version info)
# ---------------------------------------------------------------------------
$rcPath = Join-Path $stageDir 'payload.rc'
$resPath = Join-Path $stageDir 'payload.res'
$rcText = @'
#include <winver.h>

1 RCDATA "payload.zip"

1 VERSIONINFO
FILEVERSION 1,0,1,0
PRODUCTVERSION 1,0,1,0
FILEFLAGSMASK 0x3fL
FILEFLAGS 0x0L
FILEOS 0x40004L
FILETYPE 0x1L
FILESUBTYPE 0x0L
BEGIN
    BLOCK "StringFileInfo"
    BEGIN
        BLOCK "040904b0"
        BEGIN
            VALUE "CompanyName", "MKOD"
            VALUE "FileDescription", "MKOD 1.0.5 Setup"
            VALUE "FileVersion", "1.0.5.0"
            VALUE "InternalName", "MKOD-1.0.5-Setup"
            VALUE "OriginalFilename", "MKOD-1.0.5-Setup.exe"
            VALUE "ProductName", "MKOD 1.0.5"
            VALUE "ProductVersion", "1.0.5.0"
        END
    END
    BLOCK "VarFileInfo"
    BEGIN
        VALUE "Translation", 0x409, 1200
    END
END
'@
# The resource strings follow `$version` (the here-string above is literal, so
# the version is substituted here).
$rcText = $rcText.Replace('FILEVERSION 1,0,1,0', "FILEVERSION $versionNumbers")
$rcText = $rcText.Replace('PRODUCTVERSION 1,0,1,0', "PRODUCTVERSION $versionNumbers")
$rcText = $rcText.Replace('MKOD 1.0.5', "MKOD $version")
$rcText = $rcText.Replace('"1.0.5.0"', "`"$version.0`"")
$rcText = $rcText.Replace('MKOD-1.0.5-Setup', "MKOD-$version-Setup")
Set-Content -LiteralPath $rcPath -Value $rcText -Encoding ASCII

# ---------------------------------------------------------------------------
# 3. Locate the MSVC developer environment
# ---------------------------------------------------------------------------
if (-not $VsDevCmd) { $VsDevCmd = $env:MKOD_VSDEVCMD }
if (-not $VsDevCmd -or -not (Test-Path -LiteralPath $VsDevCmd)) {
    $roots = @(
        'C:\Program Files\Microsoft Visual Studio\18\Community',
        'C:\Program Files\Microsoft Visual Studio\18\Professional',
        'C:\Program Files\Microsoft Visual Studio\18\Enterprise',
        'C:\Program Files\Microsoft Visual Studio\18\BuildTools',
        'C:\Program Files\Microsoft Visual Studio\2022\Community',
        'C:\Program Files\Microsoft Visual Studio\2022\Professional',
        'C:\Program Files\Microsoft Visual Studio\2022\Enterprise',
        'C:\Program Files\Microsoft Visual Studio\2022\BuildTools'
    )
    $VsDevCmd = $null
    foreach ($candidateRoot in $roots) {
        $candidate = Join-Path $candidateRoot 'Common7\Tools\VsDevCmd.bat'
        if (Test-Path -LiteralPath $candidate) {
            $VsDevCmd = $candidate
            break
        }
    }
}
if (-not $VsDevCmd) {
    throw 'VsDevCmd.bat was not found; install Visual Studio with the Desktop development with C++ workload or set MKOD_VSDEVCMD.'
}
Write-Host ("MSVC    : {0}" -f $VsDevCmd)

# ---------------------------------------------------------------------------
# 4. Compile and link
# ---------------------------------------------------------------------------
$outDir = Split-Path -Parent $OutFile
if (-not (Test-Path -LiteralPath $outDir)) {
    New-Item -ItemType Directory -Force -Path $outDir | Out-Null
}
if (Test-Path -LiteralPath $OutFile) { Remove-Item -LiteralPath $OutFile -Force }

$batchPath = Join-Path $stageDir 'build.bat'
$batchText = @"
@echo off
call "$VsDevCmd" -arch=x64 -host_arch=x64 >NUL || exit /b 1
rc.exe /nologo /fo "$resPath" "$rcPath" || exit /b 1
cl.exe /nologo /O2 /MT /EHsc /std:c++17 /utf-8 /DUNICODE /D_UNICODE "$mainCpp" "$resPath" /Fe:"$OutFile" /link /SUBSYSTEM:CONSOLE /INCREMENTAL:NO /MANIFEST:EMBED user32.lib shell32.lib advapi32.lib ole32.lib || exit /b 1
exit /b 0
"@
Set-Content -LiteralPath $batchPath -Value $batchText -Encoding ASCII

Push-Location -LiteralPath $stageDir
try {
    & cmd.exe /d /c 'build.bat'
    if ($LASTEXITCODE -ne 0) { throw "installer build failed (exit code $LASTEXITCODE)" }
} finally {
    Pop-Location
}

if (-not (Test-Path -LiteralPath $OutFile)) { throw "installer was not produced: $OutFile" }
$info = Get-Item -LiteralPath $OutFile
$hash = (Get-FileHash -LiteralPath $OutFile -Algorithm SHA256).Hash
Write-Host ''
Write-Host ("installer: {0}" -f $info.FullName)
Write-Host ("size     : {0:N0} bytes" -f $info.Length)
Write-Host ("sha256   : {0}" -f $hash)

