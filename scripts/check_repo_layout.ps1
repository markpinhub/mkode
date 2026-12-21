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

function Test-FileName([string]$name) {
    if (Test-ForbiddenName $name) { return "forbidden file '$name'" }
    $ext = [System.IO.Path]::GetExtension($name).ToLowerInvariant()
    if ($ext -eq '.obj' -or $ext -eq '.pdb' -or $ext -eq '.ilk') {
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
            'tests', 'scripts', '.github', 'common', 'dispatcher'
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
            $reason = Test-FileName $item.Name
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
            $reason = Test-FileName $item.Name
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
                    $reason = Test-FileName $base
                    if ($reason) { Add-Violation "${reason} in zip: $name" }
                }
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

