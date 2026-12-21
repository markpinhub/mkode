param(
    [Parameter(Mandatory=$true)][string]$Markk,
    [Parameter(Mandatory=$true)][string]$WorkDir
)

# Interop test: MKOD must read DEFLATE (method 8) entries written by another
# tool (Windows PowerShell Compress-Archive), and the archive MKOD writes must
# be readable by that tool again (round trip through a foreign implementation).

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null
$cache = Join-Path $WorkDir 'cache'

function Assert([bool]$cond, [string]$message) {
    if (-not $cond) { Write-Error $message; exit 1 }
}

# --- 1. Foreign archive -> MKOD reads it -----------------------------------
$payloadDir = Join-Path $WorkDir 'payload'
Remove-Item -Recurse -Force $payloadDir -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force -Path $payloadDir | Out-Null
$bigText = 'mkod-foreign-deflate-entry-' * 200
Set-Content -Path (Join-Path $payloadDir 'big.txt') -Value $bigText -NoNewline -Encoding ASCII
Set-Content -Path (Join-Path $payloadDir 'small.txt') -Value 'foreign small' -NoNewline -Encoding ASCII

$foreign = Join-Path $WorkDir 'foreign.zip'
Remove-Item -Force $foreign -ErrorAction SilentlyContinue
Compress-Archive -Path (Join-Path $payloadDir '*') -DestinationPath $foreign -Force | Out-Null
Assert (Test-Path -LiteralPath $foreign) 'Compress-Archive did not create the archive'

$program = @(
    'import std.io',
    'import std.zip as zip',
    'import std.fs as fs',
    'import std.path as path',
    '',
    'fn main() -> i32:',
    '    var ok = true',
    ('    let archive = "' + ($foreign -replace '\\', '/') + '"'),
    '    let out = path.join(fs.temp_dir(), "mkod_zip_interop_out")',
    '    fs.remove_tree(out)',
    '    ok = ok && zip.entry_count(archive) == 2',
    '    ok = ok && zip.contains(archive, "big.txt")',
    '    ok = ok && zip.entry_method(archive, "big.txt") == 8',
    '    ok = ok && zip.entry_method(archive, "small.txt") == 8',
    '    let big = zip.read_text(archive, "big.txt")',
    ('    ok = ok && big.len() == ' + $bigText.Length),
    ('    ok = ok && big == "' + $bigText + '"'),
    '    ok = ok && zip.read_text(archive, "small.txt") == "foreign small"',
    '    ok = ok && zip.extract_all(archive, out)',
    '    ok = ok && fs.read_text(path.join(out, "big.txt")) == big',
    '    fs.remove_tree(out)',
    '    print_line("interop_read_ok={ok}")',
    '    if !ok:',
    '        return 1',
    '    return 0'
)
$reader = Join-Path $WorkDir 'read_foreign.mkod'
Set-Content -Path $reader -Encoding ASCII -Value $program
$exe = Join-Path $WorkDir 'read_foreign.exe'
& $Markk build $reader -o $exe --cache-dir $cache --force -q
if ($LASTEXITCODE -ne 0) { throw "build of the reader failed with exit code $LASTEXITCODE" }
$out = & $exe
if ($LASTEXITCODE -ne 0) { throw "reader failed ($LASTEXITCODE): $out" }
Assert ($out -contains 'interop_read_ok=true') "MKOD could not read the foreign archive: $out"

# --- 2. MKOD archive -> foreign tool reads it -------------------------------
$writerProgram = @(
    'import std.io',
    'import std.zip as zip',
    '',
    'fn main() -> i32:',
    ('    let archive = "' + ($foreign -replace '\\', '/') + '"'),
    ('    let out = "' + ((Join-Path $WorkDir 'mkod_written.zip') -replace '\\', '/') + '"'),
    ('    let text = "' + $bigText + '"'),
    '    var w = zip.ZipWriter.create(out)',
    '    var ok = w.valid()',
    '    ok = ok && w.add_text_deflated("big.txt", text)',
    '    ok = ok && w.add_text("small.txt", "mkod small")',
    '    ok = ok && w.finish()',
    '    print_line("interop_write_ok={ok}")',
    '    if !ok:',
    '        return 1',
    '    return 0'
)
$writer = Join-Path $WorkDir 'write_mkod.mkod'
Set-Content -Path $writer -Encoding ASCII -Value $writerProgram
$writerExe = Join-Path $WorkDir 'write_mkod.exe'
& $Markk build $writer -o $writerExe --cache-dir $cache --force -q
if ($LASTEXITCODE -ne 0) { throw "build of the writer failed with exit code $LASTEXITCODE" }
$wout = & $writerExe
if ($LASTEXITCODE -ne 0) { throw "writer failed ($LASTEXITCODE): $wout" }
Assert ($wout -contains 'interop_write_ok=true') "MKOD writer failed: $wout"

$mkodZip = Join-Path $WorkDir 'mkod_written.zip'
$extractDir = Join-Path $WorkDir 'extracted'
Remove-Item -Recurse -Force $extractDir -ErrorAction SilentlyContinue
Expand-Archive -Path $mkodZip -DestinationPath $extractDir -Force
Assert (Test-Path -LiteralPath (Join-Path $extractDir 'big.txt')) 'Expand-Archive did not extract big.txt'
Assert (Test-Path -LiteralPath (Join-Path $extractDir 'small.txt')) 'Expand-Archive did not extract small.txt'
$extractedBig = [IO.File]::ReadAllText((Join-Path $extractDir 'big.txt'))
Assert ($extractedBig -eq $bigText) 'Expand-Archive returned different big.txt content'
$extractedSmall = [IO.File]::ReadAllText((Join-Path $extractDir 'small.txt'))
Assert ($extractedSmall -eq 'mkod small') 'Expand-Archive returned different small.txt content'

Write-Output 'zip_interop OK: foreign method-8 entries read, MKOD method-8 entries extracted by Expand-Archive'
exit 0
