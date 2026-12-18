param(
    [Parameter(Mandatory=$true)][string]$Setup,
    [Parameter(Mandatory=$true)][string]$Source
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# Build Cyrillic names from code points (ASCII-only script for PowerShell 5.1).
$rootName = -join ([char[]](0x0423, 0x0441, 0x0442, 0x0430, 0x043D, 0x043E,
                             0x0432, 0x043A, 0x0430, 0x0020, 0x004D, 0x004B,
                             0x004F, 0x0044))
$outName = -join ([char[]](0x041F, 0x0440, 0x0438, 0x0432, 0x0435, 0x0442,
                            0x0020, 0x043C, 0x0438, 0x0440))
$tempBase = Join-Path ([IO.Path]::GetTempPath()) ('mkod-unicode-' + [Guid]::NewGuid().ToString('N'))
$root = Join-Path $tempBase $rootName
New-Item -ItemType Directory -Force -Path $tempBase | Out-Null

$oldHome = $env:MKOD_HOME
$hadHome = Test-Path Env:MKOD_HOME
try {
    & $Setup --yes --no-path --no-extensions --root $root *> $null
    if ($LASTEXITCODE -ne 0) {
        throw "setup failed with exit code $LASTEXITCODE for a Cyrillic installation root"
    }

    $env:MKOD_HOME = $root
    $mkod = Join-Path $root 'bin\mkod.exe'
    $outDir = Join-Path $root $outName
    New-Item -ItemType Directory -Force -Path $outDir | Out-Null
    $src = Join-Path $outDir 'hello.mkod'
    Copy-Item -LiteralPath $Source -Destination $src
    $exe = Join-Path $outDir 'hello.exe'

    $runOutput = & $mkod run $src -o $exe --backend=native --force 2>&1 | Out-String
    $runCode = $LASTEXITCODE
    if ($runCode -ne 0) {
        throw "installed mkod run failed with exit code ${runCode}:`n$runOutput"
    }
    if ($runOutput -notmatch 'Hello, MKOD!') {
        throw "installed mkod run output did not contain Hello, MKOD!:`n$runOutput"
    }
    if (-not (Test-Path -LiteralPath $exe)) {
        throw "installed mkod run did not produce '$exe'"
    }
    if (-not (Test-Path -LiteralPath (Join-Path $outDir 'mkod_rt.dll'))) {
        throw "mkod_rt.dll was not copied next to the executable"
    }
} finally {
    if (Test-Path -LiteralPath $root) {
        & $Setup --root $root --uninstall-all --yes --no-extensions *> $null
    }
    if ($hadHome) { $env:MKOD_HOME = $oldHome }
    else { Remove-Item Env:MKOD_HOME -ErrorAction SilentlyContinue }
    if (Test-Path -LiteralPath $tempBase) {
        Remove-Item -LiteralPath $tempBase -Recurse -Force -ErrorAction SilentlyContinue
    }
}

Write-Output 'installer unicode-path OK: installed mkod run works from a Cyrillic root'
