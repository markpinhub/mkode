# Builds the MKOD language support for the editors.
#
#   * Visual Studio Code family : dist\mkod-<version>\extensions\vscode\mkod-<version>.vsix
#     (the version comes from extensions\vscode\package.json)
#   * Visual Studio             : dist\mkod-<version>\extensions\visualstudio\
#     mkod-visualstudio-<version>.vsix, built with the Visual Studio MSBuild
#     from extensions\visualstudio\MKOD.VisualStudio (needs Visual Studio 2022
#     or 2026 with MSBuild; the project template is packed into the VSIX)
#   * the other editors         : dist\mkod-<version>\extensions\<editor>\... (the
#     drop-in files from extensions\<editor>\: JetBrains IDEs, Neovim, Vim,
#     Sublime Text, Notepad++, Kate, Zed, Helix, Emacs; every one of them
#     starts `markk lsp`)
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
if (-not $OutDir) {
    # The payload folder follows the version of the extension (package.json).
    $pkgVersion = (Get-Content -LiteralPath (Join-Path $PSScriptRoot 'vscode\package.json') -Raw |
        ConvertFrom-Json).version
    $OutDir = Join-Path $root "dist\mkod-$pkgVersion\extensions"
}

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

$vsixVersion = (Get-Content -LiteralPath (Join-Path $vscodeSrc 'package.json') -Raw |
    ConvertFrom-Json).version
$vscodeVsix = Join-Path $vscodeOutDir "mkod-$vsixVersion.vsix"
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

# ---------------------------------------------------------------------------
# Visual Studio extension (MKOD.VisualStudio): the project template zip, the
# VSIX built with the Visual Studio MSBuild, and the payload copy. The project
# template is packed first because the csproj embeds it in the VSIX when it
# exists.
# ---------------------------------------------------------------------------
$vsSource = Join-Path $PSScriptRoot 'visualstudio'
$vsProjectDir = Join-Path $vsSource 'MKOD.VisualStudio'
$vsProject = Join-Path $vsProjectDir 'MKOD.VisualStudio.csproj'
$vsTemplate = Join-Path $vsSource 'templates\MKODProject'
foreach ($required in @(
    $vsProject,
    (Join-Path $vsProjectDir 'source.extension.vsixmanifest'),
    (Join-Path $vsProjectDir 'MKODPackage.vsct'),
    (Join-Path $vsTemplate 'MKODProject.vstemplate'),
    (Join-Path $vsTemplate 'MKODProject.vcxproj'),
    (Join-Path $vsTemplate 'main.mkod'),
    (Join-Path $vsTemplate 'mkod.json')
)) {
    if (-not (Test-Path -LiteralPath $required)) {
        throw "Visual Studio extension source not found: $required"
    }
}

function Find-VsMSBuild {
    $candidates = New-Object System.Collections.Generic.List[string]
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path -LiteralPath $vswhere) {
        $instances = @(& $vswhere -latest -prerelease -products * `
            -requires Microsoft.Component.MSBuild -property installationPath 2>$null)
        foreach ($instance in $instances) {
            if ($instance) {
                $candidates.Add((Join-Path $instance 'MSBuild\Current\Bin\MSBuild.exe'))
            }
        }
    }
    foreach ($year in @('18', '2022')) {
        foreach ($sku in @('Community', 'Professional', 'Enterprise', 'BuildTools')) {
            $candidates.Add((Join-Path $env:ProgramFiles "Microsoft Visual Studio\$year\$sku\MSBuild\Current\Bin\MSBuild.exe"))
        }
    }
    $onPath = Get-Command msbuild.exe -ErrorAction SilentlyContinue
    if ($onPath) { $candidates.Add($onPath.Source) }
    foreach ($candidate in $candidates) {
        if ($candidate -and (Test-Path -LiteralPath $candidate)) { return $candidate }
    }
    return $null
}

$vsBuildDir = Join-Path $buildRoot 'visualstudio'
New-Item -ItemType Directory -Force -Path $vsBuildDir | Out-Null
$templateZip = Join-Path $vsBuildDir 'MKODProject.zip'
$templateEntries = [MkodVsixZipWriter]::CreateStored($templateZip, $vsTemplate)

$msbuild = Find-VsMSBuild
if (-not $msbuild) {
    throw 'Visual Studio MSBuild (MSBuild.exe) was not found: the Visual Studio extension cannot be built'
}
Write-Host ("Building the Visual Studio extension with " + $msbuild)
foreach ($target in @('Restore', 'Build')) {
    & $msbuild $vsProject ('-t:' + $target) '-p:Configuration=Release' '-v:m' '-nologo'
    if ($LASTEXITCODE -ne 0) {
        throw ("Visual Studio extension " + $target + " failed (exit " + $LASTEXITCODE + ")")
    }
}
$vsixSource = Join-Path $vsBuildDir 'bin\Release\MKOD.VisualStudio.vsix'
if (-not (Test-Path -LiteralPath $vsixSource)) {
    throw "the Visual Studio extension package was not produced: $vsixSource"
}
# The Visual Studio folder of the payload carries the VSIX (MKOD.VisualStudio:
# highlighting, the language server, build and run, the project template) and
# the README. Visual Studio is VSIX-only since MKOD 1.0.6: no drop-in
# configuration file is shipped, the installer and `markk editors install`
# only delete the obsolete mkod-lsp.json an earlier build wrote.
$vsExtOutDir = Join-Path $OutDir 'visualstudio'
if (-not (Test-Path -LiteralPath $vsExtOutDir)) {
    New-Item -ItemType Directory -Force -Path $vsExtOutDir | Out-Null
}
foreach ($old in @(Get-ChildItem -LiteralPath $vsExtOutDir -Filter '*.vsix' -File -ErrorAction SilentlyContinue)) {
    Remove-Item -LiteralPath $old.FullName -Force
}
foreach ($obsolete in @(Get-ChildItem -LiteralPath $vsExtOutDir -Filter 'mkod-lsp.json' -File -ErrorAction SilentlyContinue)) {
    Remove-Item -LiteralPath $obsolete.FullName -Force
}
foreach ($doc in @(Get-ChildItem -LiteralPath $vsSource -File)) {
    Copy-ExtensionFile $doc.FullName (Join-Path $vsExtOutDir $doc.Name)
}
$vsVsix = Join-Path $vsExtOutDir ("mkod-visualstudio-" + $vsixVersion + ".vsix")
Copy-Item -LiteralPath $vsixSource -Destination $vsVsix -Force
$vsixEntries = 0
try {
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $vsixArchive = [System.IO.Compression.ZipFile]::OpenRead($vsVsix)
    try { $vsixEntries = $vsixArchive.Entries.Count } finally { $vsixArchive.Dispose() }
} catch {
    throw ("the Visual Studio extension package is not a readable archive: " + $vsVsix + " (" + $_.Exception.Message + ")")
}

# ---------------------------------------------------------------------------
# Drop-in configuration for the other editors (MKOD 1.0.6): every editor
# folder under extensions\ is copied to <OutDir>\<editor>\ exactly as the
# installer and `markk editors install` expect it. Every drop-in starts
# `markk lsp`; the VS Code family uses its VSIX and Visual Studio is VSIX-only
# (its VSIX is copied above, no drop-in file).
# ---------------------------------------------------------------------------
$editorIds = @(
    'windsurf', 'jetbrains', 'neovim', 'vim', 'sublime',
    'notepadpp', 'kate', 'zed', 'helix', 'emacs'
)
$editorResults = @()
foreach ($editor in $editorIds) {
    $source = Join-Path $PSScriptRoot $editor
    if (-not (Test-Path -LiteralPath $source)) {
        throw "editor integration not found: $source"
    }
    $files = @(Get-ChildItem -LiteralPath $source -Recurse -File)
    if ($files.Count -eq 0) {
        throw "editor integration is empty: $source"
    }
    $destination = Join-Path $OutDir $editor
    if (Test-Path -LiteralPath $destination) {
        Remove-Item -LiteralPath $destination -Recurse -Force
    }
    New-Item -ItemType Directory -Force -Path $destination | Out-Null
    foreach ($file in $files) {
        $relative = $file.FullName.Substring($source.Length + 1)
        Copy-ExtensionFile $file.FullName (Join-Path $destination $relative)
    }
    $editorResults += [pscustomobject]@{ Name = $editor; Path = $destination; Files = $files.Count }
}

foreach ($result in @(
    @{ Name = 'VS Code VSIX'; Path = $vscodeVsix; Entries = $vscodeEntries },
    @{ Name = 'VS VSIX'; Path = $vsVsix; Entries = $vsixEntries }
)) {
    $info = Get-Item -LiteralPath $result.Path
    $hash = (Get-FileHash -LiteralPath $result.Path -Algorithm SHA256).Hash
    Write-Host ("{0,-12}: {1} files, {2:N0} bytes -> {3}" -f $result.Name, $result.Entries, $info.Length, $info.FullName)
    Write-Host ("              sha256 {0}" -f $hash)
}
foreach ($result in $editorResults) {
    Write-Host ("{0,-12}: {1} files -> {2}" -f $result.Name, $result.Files, $result.Path)
}

