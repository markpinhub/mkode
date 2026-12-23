# Builds the MKOD VS Code language extension as a hand-crafted VSIX package.
#
#   * Visual Studio Code : dist\mkod-1.0.3\extensions\vscode\mkod-1.0.3.vsix
#
# The package is a standard ZIP archive written with method 0 (store), so it can
# be embedded in the MKOD installer payload without recompression.
#
# Usage:
#   powershell -ExecutionPolicy Bypass -File extensions\build_extensions.ps1
#   powershell -ExecutionPolicy Bypass -File extensions\build_extensions.ps1 -OutDir <folder>

[CmdletBinding()]
param(
    [string]$OutDir
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
if (-not $OutDir) { $OutDir = Join-Path $root 'dist\mkod-1.0.3\extensions' }

$commonDir = Join-Path $PSScriptRoot 'common'
$vscodeSrc = Join-Path $PSScriptRoot 'vscode'
$grammar = Join-Path $commonDir 'mkod.tmLanguage.json'
$languageConfig = Join-Path $commonDir 'language-configuration.json'

foreach ($required in @(
    $grammar,
    $languageConfig,
    (Join-Path $vscodeSrc 'package.json'),
    (Join-Path $vscodeSrc 'extension.js'),
    (Join-Path $vscodeSrc 'features.js'),
    (Join-Path $vscodeSrc 'lsp.js'),
    (Join-Path $vscodeSrc 'versioning.js'),
    (Join-Path $vscodeSrc 'README.md'),
    (Join-Path $vscodeSrc 'snippets\mkod.json'),
    (Join-Path $vscodeSrc 'media\step-new-project.md'),
    (Join-Path $vscodeSrc 'media\step-edit.md'),
    (Join-Path $vscodeSrc 'media\step-build-run.md'),
    (Join-Path $vscodeSrc 'extension.vsixmanifest'),
    (Join-Path $vscodeSrc 'scripts\check-package.js'),
    (Join-Path $vscodeSrc 'test\activation.test.js'),
    (Join-Path $vscodeSrc 'test\versioning.test.js')
)) {
    if (-not (Test-Path -LiteralPath $required)) {
        throw "extension source not found: $required"
    }
}

$zipCode = @'
using System;
using System.Collections.Generic;
using System.IO;
using System.Text;

public static class MkodVsixZipWriter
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
function Copy-ExtensionFile {
    param([string]$Source, [string]$Destination)
    $parent = Split-Path -Parent $Destination
    if (-not (Test-Path -LiteralPath $parent)) {
        New-Item -ItemType Directory -Force -Path $parent | Out-Null
    }
    Copy-Item -LiteralPath $Source -Destination $Destination -Force
}

function Invoke-JsCheck {
    param(
        [Parameter(Mandatory = $true)][string]$ScriptPath,
        [string[]]$ScriptArguments = @()
    )
    $ScriptPath = (Resolve-Path -LiteralPath $ScriptPath).Path
    $node = Get-Command node -ErrorAction SilentlyContinue
    if ($node) {
        & $node.Source $ScriptPath @ScriptArguments
        if ($LASTEXITCODE -ne 0) {
            throw "JavaScript check failed (exit $LASTEXITCODE): $ScriptPath"
        }
        return
    }
    $codeCandidates = @(
        (Join-Path $env:LOCALAPPDATA 'Programs\Microsoft VS Code\Code.exe'),
        (Join-Path $env:ProgramFiles 'Microsoft VS Code\Code.exe'),
        (Join-Path ${env:ProgramFiles(x86)} 'Microsoft VS Code\Code.exe')
    )
    foreach ($candidate in $codeCandidates) {
        if (-not $candidate -or -not (Test-Path -LiteralPath $candidate)) { continue }
        $stamp = [Guid]::NewGuid().ToString('N')
        $stdout = Join-Path $env:TEMP ("mkod-js-$stamp.out.txt")
        $stderr = Join-Path $env:TEMP ("mkod-js-$stamp.err.txt")
        $previousElectron = $env:ELECTRON_RUN_AS_NODE
        $env:ELECTRON_RUN_AS_NODE = '1'
        try {
            $arguments = @($ScriptPath) + $ScriptArguments
            $process = Start-Process -FilePath $candidate -ArgumentList $arguments `
                -Wait -PassThru -NoNewWindow `
                -RedirectStandardOutput $stdout -RedirectStandardError $stderr
            $exitCode = $process.ExitCode
            if (Test-Path -LiteralPath $stdout) {
                Get-Content -LiteralPath $stdout | ForEach-Object { Write-Host $_ }
            }
            if (Test-Path -LiteralPath $stderr) {
                Get-Content -LiteralPath $stderr | ForEach-Object { Write-Host $_ }
            }
        } finally {
            if ($null -eq $previousElectron) {
                Remove-Item Env:ELECTRON_RUN_AS_NODE -ErrorAction SilentlyContinue
            } else {
                $env:ELECTRON_RUN_AS_NODE = $previousElectron
            }
            Remove-Item -LiteralPath $stdout -Force -ErrorAction SilentlyContinue
            Remove-Item -LiteralPath $stderr -Force -ErrorAction SilentlyContinue
        }
        if ($exitCode -ne 0) {
            throw "JavaScript check failed (exit $exitCode): $ScriptPath"
        }
        return
    }
    throw "No JavaScript runtime found (node.exe or VS Code) for $ScriptPath"
}

# Fail the build before packaging if the manifest, main entry point, command
# registrations or activation tests are broken.
$checkScript = Join-Path $vscodeSrc 'scripts\check-package.js'
Write-Host 'Validating extension package and activation...'
Invoke-JsCheck -ScriptPath $checkScript
Invoke-JsCheck -ScriptPath (Join-Path $vscodeSrc 'test\versioning.test.js')
Invoke-JsCheck -ScriptPath (Join-Path $vscodeSrc 'test\activation.test.js')

$buildRoot = Join-Path $PSScriptRoot 'build'
if (Test-Path -LiteralPath $buildRoot) {
    Remove-Item -LiteralPath $buildRoot -Recurse -Force
}

# ---------------------------------------------------------------------------
# Visual Studio Code package: <root>\extension\<files> + manifest + types
# ---------------------------------------------------------------------------
$vscodeStage = Join-Path $buildRoot 'vscode'
$vscodeExt = Join-Path $vscodeStage 'extension'
New-Item -ItemType Directory -Force -Path $vscodeExt | Out-Null
Copy-ExtensionFile (Join-Path $vscodeSrc 'extension.vsixmanifest') (Join-Path $vscodeStage 'extension.vsixmanifest')
Copy-ExtensionFile (Join-Path $vscodeSrc '[Content_Types].xml') (Join-Path $vscodeStage '[Content_Types].xml')
Copy-ExtensionFile (Join-Path $vscodeSrc 'package.json') (Join-Path $vscodeExt 'package.json')
Copy-ExtensionFile (Join-Path $vscodeSrc 'extension.js') (Join-Path $vscodeExt 'extension.js')
Copy-ExtensionFile (Join-Path $vscodeSrc 'features.js') (Join-Path $vscodeExt 'features.js')
Copy-ExtensionFile (Join-Path $vscodeSrc 'lsp.js') (Join-Path $vscodeExt 'lsp.js')
Copy-ExtensionFile (Join-Path $vscodeSrc 'versioning.js') (Join-Path $vscodeExt 'versioning.js')
Copy-ExtensionFile (Join-Path $vscodeSrc 'README.md') (Join-Path $vscodeExt 'README.md')
Copy-ExtensionFile $languageConfig (Join-Path $vscodeExt 'language-configuration.json')
Copy-ExtensionFile $grammar (Join-Path $vscodeExt 'syntaxes\mkod.tmLanguage.json')
Copy-ExtensionFile (Join-Path $vscodeSrc 'snippets\mkod.json') (Join-Path $vscodeExt 'snippets\mkod.json')
foreach ($media in (Get-ChildItem -LiteralPath (Join-Path $vscodeSrc 'media') -File)) {
    Copy-ExtensionFile $media.FullName (Join-Path $vscodeExt ('media\' + $media.Name))
}

$vscodeOutDir = Join-Path $OutDir 'vscode'
if (-not (Test-Path -LiteralPath $vscodeOutDir)) {
    New-Item -ItemType Directory -Force -Path $vscodeOutDir | Out-Null
}

# Drop the obsolete Visual Studio 2026 package from earlier builds so the
# payload ships only the VS Code extension.
$vsOutDir = Join-Path $OutDir 'vs2026'
if (Test-Path -LiteralPath $vsOutDir) {
    Remove-Item -LiteralPath $vsOutDir -Recurse -Force
}

$vscodeVsix = Join-Path $vscodeOutDir 'mkod-1.0.3.vsix'
# Remove VSIX packages left over from earlier versions so only the current
# package is shipped in the payload and found by the installer.
foreach ($old in (Get-ChildItem -LiteralPath $vscodeOutDir -Filter '*.vsix' -File)) {
    Remove-Item -LiteralPath $old.FullName -Force
}

$vscodeEntries = [MkodVsixZipWriter]::CreateStored($vscodeVsix, $vscodeStage)

# Validate the actual VSIX payload (main file, manifest, commands, version).
try {
    Invoke-JsCheck -ScriptPath $checkScript -ScriptArguments @('--vsix', $vscodeVsix)
} catch {
    Remove-Item -LiteralPath $vscodeVsix -Force -ErrorAction SilentlyContinue
    throw
}

foreach ($result in @(
    @{ Name = 'VS Code VSIX'; Path = $vscodeVsix; Entries = $vscodeEntries }
)) {
    $info = Get-Item -LiteralPath $result.Path
    $hash = (Get-FileHash -LiteralPath $result.Path -Algorithm SHA256).Hash
    Write-Host ("{0,-12}: {1} files, {2:N0} bytes -> {3}" -f $result.Name, $result.Entries, $info.Length, $info.FullName)
    Write-Host ("              sha256 {0}" -f $hash)
}

