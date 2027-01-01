# check_repo_layout.ps1 - validates the source tree, installer payload and
# release archives for MKOD.
#
# Modes (can be combined):
#   -Root <dir>     source tree (repository root)
#   -Payload <dir>  installer payload / portable distribution folder
#   -Zip <file>     release archive; inspected without extracting
#
# Exit code 0 when all requested checks pass, 1 otherwise. The script has no
# Visual Studio dependency and works with Windows PowerShell 5.1.

[CmdletBinding()]
param(
    [string]$Root,
    [string]$Payload,
    [string]$Zip
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$script:violations = New-Object System.Collections.Generic.List[string]

$forbiddenNames = @(
    'mkod_test_report.md',
    'patch_notes.md',
    'progress.md',
    'verify.md'
)

function Add-Violation([string]$message) {
    $script:violations.Add($message)
}

function Test-ForbiddenName([string]$name) {
    return $forbiddenNames -contains $name.ToLowerInvariant()
}

function Test-FileName([string]$name, [byte[]]$head) {
    if (Test-ForbiddenName $name) { return "forbidden file '$name'" }
    $ext = [System.IO.Path]::GetExtension($name).ToLowerInvariant()
    if ($ext -eq '.obj') {
        # MKOD 1.0.7: a Wavefront OBJ model is a text file that starts with a
        # vertex or a comment; a compiler object file is binary. Only the model
        # is allowed (`tests\graphics\data\quad.obj`).
        if ($null -eq $head -or $head.Length -eq 0) { return "forbidden build artifact '$name'" }
        $limit = [Math]::Min(64, $head.Length)
        $printable = $true
        for ($i = 0; $i -lt $limit; $i++) {
            if ($head[$i] -lt 9 -or ($head[$i] -gt 13 -and $head[$i] -lt 32)) { $printable = $false }
        }
        if (-not $printable) { return "forbidden build artifact '$name'" }
        $prefix = ([System.Text.Encoding]::ASCII.GetString($head, 0, $limit)).TrimStart()
        if (-not ($prefix.StartsWith('#') -or $prefix.StartsWith('v '))) {
            return "forbidden build artifact '$name'"
        }
        return ''
    }
    if ($ext -eq '.pdb' -or $ext -eq '.ilk') {
        return "forbidden build artifact '$name'"
    }
    return ''
}

if (-not $Root -and -not $Payload -and -not $Zip) {
    Write-Error 'usage: check_repo_layout.ps1 [-Root <dir>] [-Payload <dir>] [-Zip <file>]'
    exit 2
}

# ---------------------------------------------------------------------------
# Source tree
# ---------------------------------------------------------------------------
if ($Root) {
    if (-not (Test-Path -LiteralPath $Root -PathType Container)) {
        Add-Violation "root directory not found: $Root"
    } else {
        $rootPath = (Resolve-Path -LiteralPath $Root).Path
        $allowedRootFiles = @(
            'CMakeLists.txt', 'README.md', 'PROMPT_FOR_AI_MODELS.MD', 'CHANGELOG.md',
            'LICENSE', 'VERSION.txt', '.gitignore', '.gitattributes'
        )
        $allowedRootDirs = @(
            'compiler', 'runtime', 'std', 'examples', 'installer', 'extensions',
            'tests', 'scripts', '.github', 'common', 'dispatcher',
            # MKOD 1.0.7: tools\shader holds the HLSL translators (dxc.exe and
            # spirv-cross.exe with their licences), the script that drives them
            # and the default shader source; the installer ships the folder as it
            # is, so a user can translate a shader of their own.
            'tools'
        )
        # Generated/gitignored locations are not part of the source payload.
        # They are still rejected inside -Payload and -Zip below.
        $generatedRootDirs = @('.git', '.work', '.mkod-cache', 'build', 'dist', 'node_modules')
        # Nested gitignored build output (installer/build, extensions/build,
        # tests scratch folders, ...) is never part of the source payload.
        $generatedAnyDepth = @('.git', '.work', '.mkod-cache', 'node_modules')

        foreach ($item in Get-ChildItem -LiteralPath $rootPath -Force) {
            $name = $item.Name
            if ($item.PSIsContainer) {
                if ($allowedRootDirs -contains $name) { }
                elseif ($generatedRootDirs -contains $name) { }
                else { Add-Violation "root directory not allowed: $name" }
            } else {
                if (-not ($allowedRootFiles -contains $name)) {
                    Add-Violation "root file not allowed: $name"
                }
            }
            if (Test-ForbiddenName $name) {
                Add-Violation "forbidden file in root: $name"
            }
        }

        foreach ($item in Get-ChildItem -LiteralPath $rootPath -Recurse -Force -File -ErrorAction SilentlyContinue) {
            $relative = $item.FullName.Substring($rootPath.Length).TrimStart('\', '/')
            $segments = @($relative -split '[\\/]')
            $top = $segments[0]
            if ($generatedRootDirs -contains $top) { continue }
            $skip = $false
            foreach ($segment in $segments) {
                if ($generatedAnyDepth -contains $segment) { $skip = $true; break }
            }
            if ($skip) { continue }
            # `installer/build` and `extensions/build` hold generated files.
            if ($segments.Count -ge 2 -and $segments[1] -eq 'build') { continue }
            $reason = Test-FileName $item.Name ([System.IO.File]::ReadAllBytes($item.FullName))
            if ($reason) { Add-Violation "${reason}: $relative" }
        }
    }
}

# ---------------------------------------------------------------------------
# Installer payload / portable distribution
# ---------------------------------------------------------------------------
if ($Payload) {
    if (-not (Test-Path -LiteralPath $Payload -PathType Container)) {
        Add-Violation "payload directory not found: $Payload"
    } else {
        $payloadPath = (Resolve-Path -LiteralPath $Payload).Path
        foreach ($item in Get-ChildItem -LiteralPath $payloadPath -Recurse -Force -ErrorAction SilentlyContinue) {
            $relative = $item.FullName.Substring($payloadPath.Length).TrimStart('\', '/')
            $segments = @($relative -split '[\\/]')
            foreach ($segment in $segments) {
                $lower = $segment.ToLowerInvariant()
                if ($lower -eq '.work' -or $lower -eq '.mkod-cache' -or $lower -eq '.git') {
                    Add-Violation "forbidden directory in payload: $relative"
                    break
                }
            }
            $head = $null
            if (-not $item.PSIsContainer) { $head = [System.IO.File]::ReadAllBytes($item.FullName) }
            $reason = Test-FileName $item.Name $head
            if ($reason) { Add-Violation "${reason} in payload: $relative" }
        }
    }
}

# ---------------------------------------------------------------------------
# Release ZIP archive (read without extracting)
# ---------------------------------------------------------------------------
if ($Zip) {
    if (-not (Test-Path -LiteralPath $Zip -PathType Leaf)) {
        Add-Violation "zip archive not found: $Zip"
    } else {
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        $archive = [System.IO.Compression.ZipFile]::OpenRead((Resolve-Path -LiteralPath $Zip).Path)
        try {
            foreach ($entry in $archive.Entries) {
                $name = $entry.FullName
                $segments = @($name -split '[\\/]')
                foreach ($segment in $segments) {
                    $lower = $segment.ToLowerInvariant()
                    if ($lower -eq '.work' -or $lower -eq '.mkod-cache' -or $lower -eq '.git') {
                        Add-Violation "forbidden directory in zip: $name"
                        break
                    }
                }
                $base = [System.IO.Path]::GetFileName($name)
                if ($base) {
                    $head = $null
                    if ([System.IO.Path]::GetExtension($base).ToLowerInvariant() -eq '.obj' -and
                        $entry.Length -gt 0) {
                        $stream = $entry.Open()
                        try {
                            $head = New-Object byte[] ([Math]::Min(64, $entry.Length))
                            $null = $stream.Read($head, 0, $head.Length)
                        } finally {
                            $stream.Dispose()
                        }
                    }
                    $reason = Test-FileName $base $head
                    if ($reason) { Add-Violation "${reason} in zip: $name" }
                }
            }

            # MKOD 1.0.7: the source archive must carry the whole tools\shader
            # folder - the HLSL translators with their licences, the script that
            # drives them and the default shader source - exactly as the payload
            # and the repository do, so a fresh checkout of the zip translates
            # shaders exactly like the repository does.
            # ZipFile::CreateFromDirectory on .NET Framework writes entry names
            # with backslashes, so normalise before matching.
            $zipNames = @($archive.Entries | ForEach-Object { $_.FullName.Replace('\', '/') })
            $requiredZip = @(
                'tools/shader/dxc.exe',
                'tools/shader/dxcompiler.dll',
                'tools/shader/spirv-cross.exe',
                'tools/shader/LICENSE-dxc-MIT.txt',
                'tools/shader/LICENSE-dxc-LLVM.txt',
                'tools/shader/LICENSE-spirv-cross.txt',
                'tools/shader/translate_shaders.ps1',
                'tools/shader/scene.hlsl',
                'runtime/src/gfx3d_shaders.hpp'
            )
            foreach ($item in $requiredZip) {
                $present = $false
                foreach ($name in $zipNames) {
                    if ($name -eq $item -or $name.EndsWith('/' + $item)) { $present = $true; break }
                }
                if (-not $present) { Add-Violation "required file missing from zip: $item" }
            }
        } finally {
            $archive.Dispose()
        }
    }
}

if ($script:violations.Count -gt 0) {
    Write-Host 'repository layout check FAILED:'
    foreach ($violation in $script:violations) {
        Write-Host ("  - " + $violation)
    }
    exit 1
}

Write-Host 'repository layout check OK'
exit 0

