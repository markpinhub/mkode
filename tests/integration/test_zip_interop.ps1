param(
    [Parameter(Mandatory=$true)][string]$Markk,
    [Parameter(Mandatory=$true)][string]$WorkDir
)

# Interop test (MKOD 1.0.3): archives written by Windows/.NET are read by MKOD,
# archives and gzip streams written by MKOD are opened by .NET again. Covers
# DEFLATE (method 8), stored entries, compression levels, Zip64 (more than
# 65535 entries) and the gzip header/trailer written by std.compress.

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem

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

# A second foreign archive: .NET ZipFile.CreateFromDirectory with an
# explicitly stored entry and a deflated entry, plus a UTF-8 name (the name is
# assembled from code points so the script itself stays ASCII).
$utf8Name = ([string]::new([char[]]@(0x043A, 0x0438, 0x0440, 0x0438, 0x043B, 0x043B, 0x0438, 0x0446, 0x0430))) + '.txt'
$foreign2 = Join-Path $WorkDir 'foreign2.zip'
Remove-Item -Force $foreign2 -ErrorAction SilentlyContinue
$fs2 = [System.IO.File]::Open($foreign2, [System.IO.FileMode]::Create, [System.IO.FileAccess]::ReadWrite, [System.IO.FileShare]::None)
$zip2 = New-Object System.IO.Compression.ZipArchive($fs2, [System.IO.Compression.ZipArchiveMode]::Create)
try {
    $e1 = $zip2.CreateEntry('stored.txt', [System.IO.Compression.CompressionLevel]::NoCompression)
    $w1 = New-Object System.IO.StreamWriter($e1.Open())
    $w1.Write('stored by dotnet')
    $w1.Dispose()
    $e2 = $zip2.CreateEntry('memory.txt', [System.IO.Compression.CompressionLevel]::Optimal)
    $w2 = New-Object System.IO.StreamWriter($e2.Open())
    $w2.Write($bigText)
    $w2.Dispose()
    $e3 = $zip2.CreateEntry($utf8Name, [System.IO.Compression.CompressionLevel]::Optimal)
    $w3 = New-Object System.IO.StreamWriter($e3.Open(), (New-Object System.Text.UTF8Encoding($false)))
    $w3.Write('utf8 name')
    $w3.Dispose()
} finally {
    $zip2.Dispose()
    $fs2.Dispose()
}

$program = @(
    'import std.io',
    'import std.zip as zip',
    'import std.fs as fs',
    'import std.path as path',
    '',
    'fn main() -> i32:',
    '    var ok = true',
    ('    let archive = "' + ($foreign -replace '\\', '/') + '"'),
    ('    let archive2 = "' + ($foreign2 -replace '\\', '/') + '"'),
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
    '    ok = ok && zip.entry_count(archive2) == 3',
    '    ok = ok && zip.read_text(archive2, "stored.txt") == "stored by dotnet"',
    '    ok = ok && zip.read_text(archive2, "memory.txt") == big',
    '    var found = ""',
    '    for name in zip.list(archive2):',
    '        if name != "stored.txt" && name != "memory.txt":',
    '            found = name',
    '    ok = ok && found.len() == 22',
    '    ok = ok && zip.read_text(archive2, found) == "utf8 name"',
    '    print_line("interop_read_ok={ok}")',
    '    if !ok:',
    '        return 1',
    '    return 0'
)
$reader = Join-Path $WorkDir 'read_foreign.mkod'
[System.IO.File]::WriteAllLines($reader, $program, (New-Object System.Text.UTF8Encoding($false)))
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
    ('    let out = "' + ((Join-Path $WorkDir 'mkod_written.zip') -replace '\\', '/') + '"'),
    ('    let many = "' + ((Join-Path $WorkDir 'mkod_many.zip') -replace '\\', '/') + '"'),
    ('    let text = "' + $bigText + '"'),
    '    var ok = true',
    '    var w = zip.ZipWriter.create(out)',
    '    ok = ok && w.valid()',
    '    ok = ok && w.add_text_deflated("big.txt", text)',
    '    ok = ok && w.add_text("small.txt", "mkod small")',
    '    ok = ok && w.add_text_level("level1.txt", text, 1)',
    '    ok = ok && w.add_text_level("level9.txt", text, 9)',
    '    ok = ok && w.set_comment("interop")',
    '    ok = ok && w.finish()',
    '    // Zip64: more than 65535 entries forces the Zip64 end records.',
    '    var m = zip.ZipWriter.create(many)',
    '    var n = 0',
    '    while n < 66000:',
    '        if !m.add_text("f{n}.txt", "d{n}"):',
    '            ok = false',
    '            break',
    '        n += 1',
    '    ok = ok && m.finish()',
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
Assert (Test-Path -LiteralPath (Join-Path $extractDir 'level1.txt')) 'Expand-Archive did not extract level1.txt'
Assert (Test-Path -LiteralPath (Join-Path $extractDir 'level9.txt')) 'Expand-Archive did not extract level9.txt'
$extractedBig = [IO.File]::ReadAllText((Join-Path $extractDir 'big.txt'))
Assert ($extractedBig -eq $bigText) 'Expand-Archive returned different big.txt content'
$extractedSmall = [IO.File]::ReadAllText((Join-Path $extractDir 'small.txt'))
Assert ($extractedSmall -eq 'mkod small') 'Expand-Archive returned different small.txt content'
Assert ([IO.File]::ReadAllText((Join-Path $extractDir 'level9.txt')) -eq $bigText) 'level9.txt differs'

# --- 3. Zip64 archive written by MKOD, opened by .NET -----------------------
$mkodMany = Join-Path $WorkDir 'mkod_many.zip'
$manyArchive = [System.IO.Compression.ZipFile]::OpenRead($mkodMany)
try {
    Assert ($manyArchive.Entries.Count -eq 66000) "Zip64 entry count is $($manyArchive.Entries.Count), expected 66000"
    $entry = $manyArchive.GetEntry('f65999.txt')
    Assert ($null -ne $entry) 'Zip64 entry f65999.txt is missing'
    $entryReader = New-Object System.IO.StreamReader($entry.Open())
    $entryText = $entryReader.ReadToEnd()
    $entryReader.Dispose()
    Assert ($entryText -eq 'd65999') "Zip64 entry content is '$entryText'"
} finally {
    $manyArchive.Dispose()
}

# --- 4. gzip written by MKOD, read by .NET GZipStream ------------------------
$plainInput = Join-Path $WorkDir 'plain_input.txt'
[IO.File]::WriteAllText($plainInput, $bigText)
$plainGz = Join-Path $WorkDir 'mkod_plain.gz'
$gzProgram = @(
    'import std.io',
    'import std.compress as compress',
    '',
    'fn main() -> i32:',
    ('    let input = "' + ($plainInput -replace '\\', '/') + '"'),
    ('    let output = "' + ($plainGz -replace '\\', '/') + '"'),
    '    let ok = compress.compress_file(input, output, 2, 6)',
    '    let back = compress.decompress_file(output, output + ".txt", 2, 0)',
    '    print_line("gzip_ok={ok} back={back}")',
    '    if !ok || !back:',
    '        return 1',
    '    return 0'
)
$gzSource = Join-Path $WorkDir 'write_gzip.mkod'
Set-Content -Path $gzSource -Encoding ASCII -Value $gzProgram
$gzExe = Join-Path $WorkDir 'write_gzip.exe'
& $Markk build $gzSource -o $gzExe --cache-dir $cache --force -q
if ($LASTEXITCODE -ne 0) { throw 'build of the gzip writer failed' }
$gzOut = & $gzExe
if ($LASTEXITCODE -ne 0) { throw "gzip writer failed ($LASTEXITCODE): $gzOut" }
Assert (Test-Path -LiteralPath $plainGz) 'MKOD did not write the gzip file'
Assert ([IO.File]::ReadAllText("$plainGz.txt") -eq $bigText) 'MKOD gzip round trip differs'
$gzInput = [System.IO.File]::OpenRead($plainGz)
$gzipStream = New-Object System.IO.Compression.GZipStream($gzInput, [System.IO.Compression.CompressionMode]::Decompress)
$gzReader = New-Object System.IO.StreamReader($gzipStream)
$gzText = $gzReader.ReadToEnd()
$gzReader.Dispose()
$gzipStream.Dispose()
$gzInput.Dispose()
Assert ($gzText -eq $bigText) '.NET GZipStream could not decode the MKOD gzip file'

Write-Output 'zip_interop OK: foreign and MKOD archives/gzip streams read by each other (levels, Zip64, UTF-8 names)'
exit 0

Write-Output 'zip_interop OK: foreign method-8 entries read, MKOD method-8 entries extracted by Expand-Archive'
exit 0
