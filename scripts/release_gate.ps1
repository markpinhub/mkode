# release_gate.ps1 - MKOD release gate: checks one version end to end.
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File scripts\release_gate.ps1
#   powershell -NoProfile -ExecutionPolicy Bypass -File scripts\release_gate.ps1 -Tests
#
# What it does (every step is reported, exit code 1 when one fails):
#   1. version consistency: CMakeLists.txt project VERSION, MKOD_VERSION in
#      compiler/driver/main.cpp, VERSION.txt header, the VS Code package.json
#      version and extension.vsixmanifest Version, the installer constants;
#   2. repository/artifact layout: scripts\check_repo_layout.ps1 -Root, plus
#      -Payload dist\mkod-<version> and -Zip dist\MKOD_<version>_Release.zip when
#      they exist;
#   3. artifacts: dist\mkod-<version> payload files, the VSIX packages inside it
#      (VS Code and Visual Studio; the Visual Studio package is opened and its
#      entries and packaged manifest version are checked), the source archive
#      and dist\MKOD-<version>-Setup.exe; SHA-256 of every artifact is printed;
#   4. the payload compiler reports the expected version and builds + runs
#      examples\hello.mkod with the native backend;
#   5. -Tests also runs the full ctest suite in build\.
#
# The script has no Visual Studio dependency and works with Windows PowerShell 5.1.

[CmdletBinding()]
param(
    [string]$Root,
    [string]$Version,
    [string]$BuildDir,
    [switch]$Tests,
    [switch]$SkipRun
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8

if (-not $Root) { $Root = Split-Path -Parent $PSScriptRoot }
$Root = (Resolve-Path -LiteralPath $Root).Path
if (-not $BuildDir) { $BuildDir = Join-Path $Root 'build' }

$script:passed = 0
$script:failed = New-Object System.Collections.Generic.List[string]

function Pass([string]$message) {
    $script:passed++
    Write-Host ("  ok   " + $message)
}

function Fail([string]$message) {
    $script:failed.Add($message)
    Write-Host ("  FAIL " + $message)
}

function Check([string]$name, [bool]$condition, [string]$detail) {
    if ($condition) { Pass ($name + $(if ($detail) { " (" + $detail + ")" } else { '' })) }
    else { Fail ($name + $(if ($detail) { " (" + $detail + ")" } else { '' })) }
}

function Read-Text([string]$path) {
    if (-not (Test-Path -LiteralPath $path)) { return '' }
    return [IO.File]::ReadAllText($path)
}

function Hash-Of([string]$path) {
    if (-not (Test-Path -LiteralPath $path)) { return '' }
    return (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash
}

# ---------------------------------------------------------------------------
# 1. Version consistency
# ---------------------------------------------------------------------------
Write-Host 'release gate: version consistency'
$cmake = Read-Text (Join-Path $Root 'CMakeLists.txt')
if (-not $Version) {
    $m = [regex]::Match($cmake, 'project\(MKOD\s+VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)')
    if ($m.Success) { $Version = $m.Groups[1].Value }
}
if (-not $Version) { throw 'cannot determine the version (CMakeLists.txt project(MKOD VERSION ...))' }
Write-Host ("  version under test: " + $Version)

Check 'CMakeLists.txt project VERSION' ($cmake -match ('project\(MKOD\s+VERSION\s+' + [regex]::Escape($Version) + '\b')) $Version
$mainCpp = Read-Text (Join-Path $Root 'compiler\driver\main.cpp')
Check 'MKOD_VERSION in compiler\driver\main.cpp' ($mainCpp -match ('#define MKOD_VERSION "' + [regex]::Escape($Version) + '"')) $Version
$versionTxt = Read-Text (Join-Path $Root 'VERSION.txt')
Check 'VERSION.txt header' ($versionTxt.StartsWith('MKOD ' + $Version + ' - release build')) ('MKOD ' + $Version)
$packageJson = Read-Text (Join-Path $Root 'extensions\vscode\package.json')
Check 'extensions\vscode\package.json version' ($packageJson -match ('"version"\s*:\s*"' + [regex]::Escape($Version) + '"')) $Version
$manifest = Read-Text (Join-Path $Root 'extensions\vscode\extension.vsixmanifest')
Check 'extension.vsixmanifest Version' ($manifest -match ('Version="' + [regex]::Escape($Version) + '"')) $Version
$vsManifest = Read-Text (Join-Path $Root 'extensions\visualstudio\MKOD.VisualStudio\source.extension.vsixmanifest')
Check 'Visual Studio extension manifest Version' ($vsManifest -match ('Identity[^>]*Version="' + [regex]::Escape($Version) + '"')) $Version
Check 'Visual Studio extension manifest ProjectTemplate asset' ($vsManifest -match 'Microsoft\.VisualStudio\.ProjectTemplate') 'Microsoft.VisualStudio.ProjectTemplate'
$installerCpp = Read-Text (Join-Path $Root 'installer\main.cpp')
Check 'installer kVersion' ($installerCpp -match ('kVersion\[\]\s*=\s*L"' + [regex]::Escape($Version) + '"')) $Version
Check 'installer kInstallerVersion' ($installerCpp -match ('kInstallerVersion\[\]\s*=\s*L"' + [regex]::Escape($Version) + '"')) $Version
Check 'installer kAppName is built from kVersion' ($installerCpp -match 'kAppName\s*=\s*std::wstring\(L"MKOD "\)\s*\+\s*kVersion\s*\+\s*L" Setup"') 'MKOD <kVersion> Setup'
$installerLiterals = @([regex]::Matches($installerCpp, 'L"[^"\r\n]*"') | ForEach-Object { $_.Value } |
    Where-Object { $_ -match '1\.0\.[0-9]+' -and $_ -notmatch [regex]::Escape($Version) } | Select-Object -Unique)
Check 'installer has no stale version literal' ($installerLiterals.Count -eq 0) ($(if ($installerLiterals.Count -eq 0) { 'none' } else { $installerLiterals -join ' ' }))
$extScript = Read-Text (Join-Path $Root 'extensions\build_extensions.ps1')
Check 'extensions\build_extensions.ps1 VSIX name' ($extScript -match 'mkod-\$vsixVersion\.vsix') ('mkod-<package.json version>.vsix')
Check 'extensions\build_extensions.ps1 Visual Studio VSIX name' ($extScript -match 'mkod-visualstudio-" \+ \$vsixVersion \+ "\.vsix') ('mkod-visualstudio-<package.json version>.vsix')
$changelog = Read-Text (Join-Path $Root 'CHANGELOG.md')
Check 'CHANGELOG.md has this version' ($changelog -match ('(?m)^## ' + [regex]::Escape($Version) + ' \(')) ('## ' + $Version)

# ---------------------------------------------------------------------------
# 2. Layout checks
# ---------------------------------------------------------------------------
Write-Host 'release gate: layout'
$layoutScript = Join-Path $PSScriptRoot 'check_repo_layout.ps1'
$distDir = Join-Path $Root ('dist\mkod-' + $Version)
$zipPath = Join-Path $Root ('dist\MKOD_' + $Version + '_Release.zip')
$setupPath = Join-Path $Root ('dist\MKOD-' + $Version + '-Setup.exe')

& powershell -NoProfile -ExecutionPolicy Bypass -File $layoutScript -Root $Root
Check 'source tree layout (check_repo_layout.ps1 -Root)' ($LASTEXITCODE -eq 0)
if (Test-Path -LiteralPath $distDir) {
    & powershell -NoProfile -ExecutionPolicy Bypass -File $layoutScript -Payload $distDir
    Check ('payload layout (dist\mkod-' + $Version + ')') ($LASTEXITCODE -eq 0)
} else {
    Fail ('payload folder missing: dist\mkod-' + $Version)
}
if (Test-Path -LiteralPath $zipPath) {
    & powershell -NoProfile -ExecutionPolicy Bypass -File $layoutScript -Zip $zipPath
    Check ('archive layout (dist\MKOD_' + $Version + '_Release.zip)') ($LASTEXITCODE -eq 0)
} else {
    Fail ('source archive missing: dist\MKOD_' + $Version + '_Release.zip')
}

# ---------------------------------------------------------------------------
# 3. Artifacts
# ---------------------------------------------------------------------------
Write-Host 'release gate: artifacts'
$requiredPayload = @(
    'markk.exe', 'mkod.cmd', 'markk.cmd', 'mkod_rt.dll', 'bin\mkod.exe', 'bin\markk.exe',
    'README.md', 'PROMPT_FOR_AI_MODELS.MD', 'CHANGELOG.md', 'LICENSE', 'VERSION.txt',
    'runtime\lib\mkod_rtlib.lib', 'runtime\lib\mkod_rt.lib',
    'runtime\lib\WebView2LoaderStatic.lib', 'runtime\include\mkod\runtime.hpp',
    # MKOD 1.0.7: the whole tools\shader folder - the HLSL translators, the script
    # that drives them and the default shader source - ships in the payload, so a
    # user can translate a shader of their own without the Windows SDK.
    'tools\shader\dxc.exe', 'tools\shader\dxcompiler.dll', 'tools\shader\spirv-cross.exe',
    'tools\shader\translate_shaders.ps1', 'tools\shader\scene.hlsl',
    'tools\shader\LICENSE-dxc-MIT.txt', 'tools\shader\LICENSE-dxc-LLVM.txt',
    'tools\shader\LICENSE-spirv-cross.txt',
    'std\devices.mkod', 'std\io.mkod', 'std\term.mkod',
    ('extensions\vscode\mkod-' + $Version + '.vsix'),
    'extensions\windsurf\README.md',
    'extensions\jetbrains\mkod-lsp.json',
    ('extensions\visualstudio\mkod-visualstudio-' + $Version + '.vsix'),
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
foreach ($item in $requiredPayload) {
    Check ('payload file ' + $item) (Test-Path -LiteralPath (Join-Path $distDir $item))
}
# Visual Studio is VSIX-only (MKOD 1.0.6): the payload must not ship the
# obsolete drop-in descriptor `markk editors install` used to copy.
Check 'payload has no obsolete Visual Studio descriptor' `
    (-not (Test-Path -LiteralPath (Join-Path $distDir 'extensions\visualstudio\mkod-lsp.json')))
$stdCount = 0
if (Test-Path -LiteralPath (Join-Path $distDir 'std')) {
    $stdCount = @(Get-ChildItem -LiteralPath (Join-Path $distDir 'std') -Filter '*.mkod' -File).Count
}
Check 'payload std module count' ($stdCount -ge 56) ('' + $stdCount + ' modules')
Check 'installer exists' (Test-Path -LiteralPath $setupPath) ('dist\MKOD-' + $Version + '-Setup.exe')
Check 'source archive exists' (Test-Path -LiteralPath $zipPath) ('dist\MKOD_' + $Version + '_Release.zip')

# The Visual Studio VSIX is a zip: the packaged manifest must name the package
# and the version, and the package must hold the extension, its pkgdef and the
# project template.
$vsVsix = Join-Path $distDir ('extensions\visualstudio\mkod-visualstudio-' + $Version + '.vsix')
if (Test-Path -LiteralPath $vsVsix) {
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $vsPackage = [System.IO.Compression.ZipFile]::OpenRead($vsVsix)
    try {
        $vsEntries = @($vsPackage.Entries | ForEach-Object { $_.FullName })
        $vsNeeded = @('MKOD.VisualStudio.dll', 'MKOD.VisualStudio.pkgdef',
            'ProjectTemplates/MKODProject/MKODProject.vstemplate',
            'ProjectTemplates/MKODProject/MKODProject.vcxproj',
            'ProjectTemplates/MKODProject/main.mkod')
        $vsMissing = @($vsNeeded | Where-Object { $vsEntries -notcontains $_ })
        Check 'Visual Studio VSIX entries' ($vsMissing.Count -eq 0) `
            ($(if ($vsMissing.Count -eq 0) { '' + $vsEntries.Count + ' entries' } else { 'missing ' + ($vsMissing -join ', ') }))
        $vsEntry = $vsPackage.GetEntry('extension.vsixmanifest')
        $vsPackaged = ''
        if ($vsEntry) {
            $vsReader = New-Object System.IO.StreamReader($vsEntry.Open())
            try { $vsPackaged = $vsReader.ReadToEnd() } finally { $vsReader.Close() }
        }
        Check 'Visual Studio VSIX identity' ($vsPackaged -match 'Identity[^>]*Id="mkod\.visualstudio"') 'mkod.visualstudio'
        Check 'Visual Studio VSIX version' ($vsPackaged -match ('Identity[^>]*Version="' + [regex]::Escape($Version) + '"')) $Version
    } finally {
        $vsPackage.Dispose()
    }
} else {
    Fail 'Visual Studio VSIX missing, cannot inspect its contents'
}

$artifacts = @(
    $setupPath,
    $zipPath,
    (Join-Path $distDir 'markk.exe'),
    (Join-Path $distDir 'mkod_rt.dll'),
    (Join-Path $distDir ('extensions\vscode\mkod-' + $Version + '.vsix')),
    (Join-Path $distDir ('extensions\visualstudio\mkod-visualstudio-' + $Version + '.vsix'))
)
foreach ($artifact in $artifacts) {
    $hash = Hash-Of $artifact
    if ($hash) {
        Write-Host ("  SHA-256 " + $hash + "  " + $artifact.Substring($Root.Length + 1))
    } else {
        Fail ('missing artifact: ' + $artifact)
    }
}


# ---------------------------------------------------------------------------
# 4. Smoke run with the payload compiler
# ---------------------------------------------------------------------------
if (-not $SkipRun) {
    Write-Host 'release gate: payload compiler'
    $payloadMarkk = Join-Path $distDir 'markk.exe'
    if (Test-Path -LiteralPath $payloadMarkk) {
        $out = & $payloadMarkk --version 2>&1 | Out-String
        Check 'payload markk --version' ($out -match ('MarkK ' + [regex]::Escape($Version))) (($out -split "`r?`n")[0].Trim())
        $work = Join-Path $env:TEMP ('mkod-release-gate-' + [Guid]::NewGuid().ToString('N').Substring(0, 8))
        New-Item -ItemType Directory -Force -Path $work | Out-Null
        try {
            $exe = Join-Path $work 'hello.exe'
            $build = & $payloadMarkk build (Join-Path $Root 'examples\hello.mkod') -o $exe --backend=native --cache-dir (Join-Path $work 'cache') 2>&1 | Out-String
            Check 'payload markk builds examples\hello.mkod' (($LASTEXITCODE -eq 0) -and (Test-Path -LiteralPath $exe)) $build.Trim()
            if (Test-Path -LiteralPath $exe) {
                $run = & $exe 2>&1 | Out-String
                Check 'generated hello.exe prints the greeting' ($run -match 'Hello, MKOD!') $run.Trim()
            }
        } finally {
            Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
        }
    } else {
        Fail 'payload markk.exe missing, cannot run the smoke test'
    }
}

# ---------------------------------------------------------------------------
# 5. Optional full test suite
# ---------------------------------------------------------------------------
if ($Tests) {
    Write-Host 'release gate: ctest'
    $ctest = Get-Command ctest.exe -ErrorAction SilentlyContinue
    if (-not $ctest) {
        $found = Get-ChildItem -Path (Join-Path $env:ProgramFiles 'Microsoft Visual Studio') -Recurse `
            -Filter 'ctest.exe' -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($found) { $ctest = $found }
    }
    if (-not $ctest) {
        Fail 'ctest.exe not found, -Tests skipped'
    } else {
        $ctestPath = if ($ctest.PSObject.Properties.Name -contains 'Source') { $ctest.Source } else { $ctest.FullName }
        $ctestArgs = @('--test-dir', $BuildDir, '--output-on-failure')
        # A multi-config build tree (Visual Studio generator) needs the config
        # name, otherwise ctest looks for the Debug test binaries.
        $cacheFile = Join-Path $BuildDir 'CMakeCache.txt'
        if ((Test-Path -LiteralPath $cacheFile) -and ((Read-Text $cacheFile) -match '(?m)^CMAKE_CONFIGURATION_TYPES:STRING=')) {
            $ctestArgs += @('-C', 'Release')
        }
        & $ctestPath @ctestArgs
        Check 'ctest suite' ($LASTEXITCODE -eq 0)
    }
}

# ---------------------------------------------------------------------------
# Summary
# ---------------------------------------------------------------------------
Write-Host ''
Write-Host ("release gate summary: " + $script:passed + " passed, " + $script:failed.Count + " failed")
if ($script:failed.Count -gt 0) {
    foreach ($item in $script:failed) { Write-Host ("  FAILED: " + $item) }
    exit 1
}
Write-Host ("release gate PASS for MKOD " + $Version)
exit 0

