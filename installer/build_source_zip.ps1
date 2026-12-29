# Builds dist\MKOD_<version>_Release.zip: the MKOD source-release archive. The
# version follows installer\main.cpp (`kVersion`).
#
# The archive holds one top-level MKOD-<version>\ folder with the compiler, runtime,
# standard library, examples, language extensions, installer sources and tests,
# plus README.md, PROMPT_FOR_AI_MODELS.MD, CHANGELOG.md, VERSION.txt, LICENSE,
# CMakeLists.txt and .gitignore. Build artefacts (.mkod-cache, build, dist,
# tests_scratch, *.exe, *.obj, *.lib, *.pdb, *.vsix, *.zip) are excluded, so the
# zip is a clean, buildable source tree.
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
$keepFiles = @('WebView2LoaderStatic.lib')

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
# Source trees. `common` holds the shared version parser used by the dispatcher
# and the installer; `dispatcher` is the mkod/markk version shim.
foreach ($name in @('common', 'compiler', 'dispatcher', 'examples', 'extensions', 'installer', 'runtime', 'scripts', 'std', 'tests')) {
    $source = Join-Path $root $name
    if (-not (Test-Path -LiteralPath $source)) {
        throw "required source directory is missing: $source"
    }
    Copy-SourceTree $source (Join-Path $stageRoot $name)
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
