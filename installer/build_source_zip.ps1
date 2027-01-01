# Builds dist\MKOD_<version>_Release.zip: the MKOD source-release archive. The
# version follows installer\main.cpp (`kVersion`).
#
# The archive holds one top-level MKOD-<version>\ folder with the compiler, runtime,
# standard library, examples, language extensions, installer sources, tests and
# the HLSL translators (tools\shader), plus README.md, PROMPT_FOR_AI_MODELS.MD,
# CHANGELOG.md, VERSION.txt, LICENSE, CMakeLists.txt and .gitignore. Build
# artefacts (.mkod-cache, build, dist, tests_scratch, *.obj, *.lib, *.pdb,
# *.vsix, *.zip) are excluded, so the zip is a clean, buildable source tree.
# The shader translators (tools\shader\dxc.exe, spirv-cross.exe, dxcompiler.dll)
# are the one exception: they are prebuilt binaries the build runs through
# tools\shader\translate_shaders.ps1, so the whole tools\shader folder - the
# binaries, the script and the shader source it translates - ships in the archive
# with their licences, exactly as the installer payload carries it.
#
# Usage:
#   powershell -ExecutionPolicy Bypass -File installer\build_source_zip.ps1
#   powershell -ExecutionPolicy Bypass -File installer\build_source_zip.ps1 -OutFile dist\custom.zip

[CmdletBinding()]
param(
    [string]$OutFile
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
# The version follows installer\main.cpp (`kVersion`).
$versionMatch = [regex]::Match((Get-Content -LiteralPath (Join-Path $PSScriptRoot 'main.cpp') -Raw),
    'kVersion\[\] = L"([0-9]+\.[0-9]+\.[0-9]+)"')
if (-not $versionMatch.Success) { throw 'cannot read kVersion from installer\main.cpp' }
$version = $versionMatch.Groups[1].Value
if (-not $OutFile) { $OutFile = Join-Path $root "dist\MKOD_${version}_Release.zip" }
$OutFile = [System.IO.Path]::GetFullPath($OutFile)

$layoutScript = Join-Path $root 'scripts\check_repo_layout.ps1'
if (-not (Test-Path -LiteralPath $layoutScript)) {
    throw "layout checker not found: $layoutScript"
}
& powershell -NoProfile -ExecutionPolicy Bypass -File $layoutScript -Root $root
if ($LASTEXITCODE -ne 0) {
    throw "source tree layout check failed for $root"
}

$stageParent = Join-Path $PSScriptRoot 'build\source'
$stageRoot = Join-Path $stageParent "MKOD-$version"
if (Test-Path -LiteralPath $stageParent) {
    Remove-Item -LiteralPath $stageParent -Recurse -Force
}
New-Item -ItemType Directory -Force -Path $stageRoot | Out-Null

$excludeDirs = @('.mkod-cache', 'build', 'dist', 'tests_scratch', '.git')
$excludeExt = @('.exe', '.obj', '.lib', '.pdb', '.ilk', '.exp', '.vsix', '.zip')
# MKOD 1.0.6: the WebView2 static loader is vendored source (runtime/third_party)
# and must travel with the archive, or the tree cannot be built.
# MKOD 1.0.7: the shader translators (tools\shader\dxc.exe, spirv-cross.exe) are
# binaries too, and the build runs them from tools\shader\translate_shaders.ps1.
$keepFiles = @('WebView2LoaderStatic.lib', 'dxc.exe', 'spirv-cross.exe')

function Copy-SourceFile([string]$source, [string]$destination) {
    $parent = Split-Path -Parent $destination
    if (-not (Test-Path -LiteralPath $parent)) {
        New-Item -ItemType Directory -Force -Path $parent | Out-Null
    }
    Copy-Item -LiteralPath $source -Destination $destination -Force
}

function Copy-SourceTree([string]$sourceDir, [string]$destinationDir) {
    foreach ($item in Get-ChildItem -LiteralPath $sourceDir -Force) {
        if ($item.PSIsContainer) {
            if ($excludeDirs -contains $item.Name) { continue }
            Copy-SourceTree $item.FullName (Join-Path $destinationDir $item.Name)
            continue
        }
        if ($excludeExt -contains $item.Extension.ToLowerInvariant() -and
            -not ($keepFiles -contains $item.Name)) { continue }
        Copy-SourceFile $item.FullName (Join-Path $destinationDir $item.Name)
    }
}

# Top-level files.
foreach ($name in @('.gitignore', '.gitattributes', 'CMakeLists.txt', 'LICENSE', 'README.md', 'PROMPT_FOR_AI_MODELS.MD', 'CHANGELOG.md', 'VERSION.txt')) {
    $source = Join-Path $root $name
    if (-not (Test-Path -LiteralPath $source)) {
        throw "required source file is missing: $source"
    }
    Copy-SourceFile $source (Join-Path $stageRoot $name)
}

# Source trees.
# `common` holds the shared version parser used by the dispatcher and the
# installer; `dispatcher` is the mkod/markk version shim; `tools\shader` holds
# the HLSL translators and the script that drives them (MKOD 1.0.7).
foreach ($name in @('common', 'compiler', 'dispatcher', 'examples', 'extensions', 'installer', 'runtime', 'scripts', 'std', 'tests', 'tools')) {
    $source = Join-Path $root $name
    if (-not (Test-Path -LiteralPath $source)) {
        throw "required source directory is missing: $source"
    }
    Copy-SourceTree $source (Join-Path $stageRoot $name)
}

# The translators are binaries, so the extension filter above is what keeps or
# drops them; verify they really landed in the staged tree before packing.
$requiredStaged = @(
    'tools\shader\dxc.exe',
    'tools\shader\dxcompiler.dll',
    'tools\shader\spirv-cross.exe',
    'tools\shader\LICENSE-dxc-MIT.txt',
    'tools\shader\LICENSE-dxc-LLVM.txt',
    'tools\shader\LICENSE-spirv-cross.txt',
    'tools\shader\translate_shaders.ps1',
    'tools\shader\scene.hlsl',
    'runtime\src\gfx3d_shaders.hpp'
)
foreach ($item in $requiredStaged) {
    if (-not (Test-Path -LiteralPath (Join-Path $stageRoot $item))) {
        throw "staged source tree is incomplete: '$item' is missing from $stageRoot"
    }
}

$fileCount = (Get-ChildItem -LiteralPath $stageRoot -Recurse -File | Measure-Object).Count

Add-Type -AssemblyName System.IO.Compression.FileSystem
$outDir = Split-Path -Parent $OutFile
if (-not (Test-Path -LiteralPath $outDir)) {
    New-Item -ItemType Directory -Force -Path $outDir | Out-Null
}
if (Test-Path -LiteralPath $OutFile) {
    Remove-Item -LiteralPath $OutFile -Force
}
[System.IO.Compression.ZipFile]::CreateFromDirectory(
    $stageRoot, $OutFile, [System.IO.Compression.CompressionLevel]::Optimal, $true)

& powershell -NoProfile -ExecutionPolicy Bypass -File $layoutScript -Zip $OutFile
if ($LASTEXITCODE -ne 0) {
    Remove-Item -LiteralPath $OutFile -Force -ErrorAction SilentlyContinue
    throw "source archive layout check failed for $OutFile"
}

$info = Get-Item -LiteralPath $OutFile
$hash = (Get-FileHash -LiteralPath $OutFile -Algorithm SHA256).Hash
Write-Host ''
Write-Host ("source   : {0} files from {1}" -f $fileCount, $stageRoot)
Write-Host ("archive  : {0}" -f $info.FullName)
Write-Host ("size     : {0:N0} bytes" -f $info.Length)
Write-Host ("sha256   : {0}" -f $hash)
