param(
    [Parameter(Mandatory=$true)][string]$Markk
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$psi = New-Object System.Diagnostics.ProcessStartInfo
$psi.FileName = $Markk
$psi.Arguments = 'lsp'
$psi.UseShellExecute = $false
$psi.RedirectStandardInput = $true
$psi.RedirectStandardOutput = $true
$psi.RedirectStandardError = $true
$psi.CreateNoWindow = $true
$process = [System.Diagnostics.Process]::Start($psi)
$stdin = $process.StandardInput.BaseStream
$stdout = $process.StandardOutput.BaseStream
$utf8 = New-Object System.Text.UTF8Encoding($false)

function Send-Lsp([string]$json) {
    $body = $utf8.GetBytes($json)
    $header = $utf8.GetBytes("Content-Length: $($body.Length)`r`n`r`n")
    $stdin.Write($header, 0, $header.Length)
    $stdin.Write($body, 0, $body.Length)
    $stdin.Flush()
}

# MKOD 1.0.5: a missing message must fail the test instead of blocking it
# forever, so every byte is read with a timeout.
function Read-LspByte([int]$timeoutMs = 20000) {
    $buffer = New-Object byte[] 1
    $task = $stdout.ReadAsync($buffer, 0, 1)
    if (-not $task.Wait($timeoutMs)) { throw 'markk lsp did not answer within the timeout' }
    if ($task.Result -le 0) { return -1 }
    return [int]$buffer[0]
}

function Read-Lsp {
    $length = 0
    $line = ''
    while ($true) {
        $b = Read-LspByte
        if ($b -lt 0) { return $null }

        if ($b -eq 10) {
            if ($line -match 'Content-Length:\s*(\d+)') { $length = [int]$Matches[1] }
            if ($line -eq '') { break }
            $line = ''
        } elseif ($b -ne 13) {
            $line += [char]$b
        }
    }
    if ($length -le 0) { return $null }
    $buffer = New-Object byte[] $length
    $read = 0
    while ($read -lt $length) {
        $n = $stdout.Read($buffer, $read, $length - $read)
        if ($n -le 0) { break }
        $read += $n
    }
    return $utf8.GetString($buffer)
}

try {
    Send-Lsp '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{}}'
    $init = Read-Lsp
    if ($null -eq $init -or $init -notmatch '"capabilities"' -or $init -notmatch '"hoverProvider":true' -or $init -notmatch 'markk-lsp') {
        throw "unexpected initialize response: $init"
    }
    if ($init -notmatch '"definitionProvider":true') { throw "initialize misses definitionProvider: $init" }
    if ($init -notmatch '"referencesProvider":true') { throw "initialize misses referencesProvider: $init" }
    if ($init -notmatch '"renameProvider"') { throw "initialize misses renameProvider: $init" }
    if ($init -notmatch '"prepareProvider":true') { throw "initialize misses prepareProvider: $init" }
    if ($init -notmatch '"signatureHelpProvider"') { throw "initialize misses signatureHelpProvider: $init" }
    if ($init -notmatch '"workspaceSymbolProvider":true') { throw "initialize misses workspaceSymbolProvider: $init" }
    Send-Lsp '{"jsonrpc":"2.0","method":"initialized","params":{}}'

    # --- definition / references / rename on an open document --------------
    $source = @(
        'fn helper(n: i32) -> i32:',
        '    return n + 1',
        '',
        'fn main() -> i32:',
        '    let value = helper(2)',
        '    let other = helper(3)',
        '    return value + other'
    ) -join "`n"
    $docUri = 'file:///C:/mkod-lsp-test/main.mkod'
    $didOpen = '{"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":"' + $docUri + '","languageId":"mkod","version":1,"text":' + (ConvertTo-Json -InputObject $source -Compress) + '}}}'
    Send-Lsp $didOpen
    $diag = Read-Lsp
    if ($null -eq $diag -or $diag -notmatch 'publishDiagnostics') { throw "didOpen did not publish diagnostics: $diag" }

    # definition of `helper` used on line 4 (0-based), column 16 -> declared on line 0
    Send-Lsp ('{"jsonrpc":"2.0","id":2,"method":"textDocument/definition","params":{"textDocument":{"uri":"' + $docUri + '"},"position":{"line":4,"character":16}}}')
    $def = Read-Lsp
    if ($null -eq $def -or $def -notmatch '"id":2') { throw "unexpected definition response: $def" }
    if ($def -notmatch '"line":0') { throw "definition should point to line 0: $def" }
    if ($def -notmatch '"character":3') { throw "definition should point to column 3: $def" }
    if ($def -notmatch '"end":\{"line":0,"character":9\}') { throw "definition range should cover 'helper': $def" }

    # definition of a local binding
    Send-Lsp ('{"jsonrpc":"2.0","id":3,"method":"textDocument/definition","params":{"textDocument":{"uri":"' + $docUri + '"},"position":{"line":6,"character":12}}}')
    $defLocal = Read-Lsp
    if ($null -eq $defLocal -or $defLocal -notmatch '"line":4') { throw "local definition should point to line 4: $defLocal" }

    # definition on whitespace returns null
    Send-Lsp ('{"jsonrpc":"2.0","id":4,"method":"textDocument/definition","params":{"textDocument":{"uri":"' + $docUri + '"},"position":{"line":2,"character":0}}}')
    $defNone = Read-Lsp
    if ($null -eq $defNone -or $defNone -notmatch '"result":null') { throw "definition on whitespace should be null: $defNone" }

    # references of `helper`: 1 declaration + 2 uses
    Send-Lsp ('{"jsonrpc":"2.0","id":5,"method":"textDocument/references","params":{"textDocument":{"uri":"' + $docUri + '"},"position":{"line":0,"character":3},"context":{"includeDeclaration":true}}}')
    $refs = Read-Lsp
    if ($null -eq $refs -or $refs -notmatch '"id":5') { throw "unexpected references response: $refs" }
    $refCount = ([regex]::Matches($refs, '"uri"')).Count
    if ($refCount -ne 3) { throw "expected 3 references to helper, got ${refCount}: $refs" }

    # references without the declaration: 2 uses
    Send-Lsp ('{"jsonrpc":"2.0","id":6,"method":"textDocument/references","params":{"textDocument":{"uri":"' + $docUri + '"},"position":{"line":0,"character":3},"context":{"includeDeclaration":false}}}')
    $refsNoDecl = Read-Lsp
    $refCount2 = ([regex]::Matches($refsNoDecl, '"uri"')).Count
    if ($refCount2 -ne 2) { throw "expected 2 references without declaration, got ${refCount2}: $refsNoDecl" }

    # rename `helper` -> `assist`: 3 edits
    Send-Lsp ('{"jsonrpc":"2.0","id":7,"method":"textDocument/rename","params":{"textDocument":{"uri":"' + $docUri + '"},"position":{"line":4,"character":16},"newName":"assist"}}')
    $rename = Read-Lsp
    if ($null -eq $rename -or $rename -notmatch '"id":7') { throw "unexpected rename response: $rename" }
    if ($rename -notmatch '"changes"') { throw "rename should return a workspace edit: $rename" }
    $editCount = ([regex]::Matches($rename, '"newText":"assist"')).Count
    if ($editCount -ne 3) { throw "expected 3 rename edits, got ${editCount}: $rename" }

    # an invalid new name is rejected
    Send-Lsp ('{"jsonrpc":"2.0","id":8,"method":"textDocument/rename","params":{"textDocument":{"uri":"' + $docUri + '"},"position":{"line":4,"character":16},"newName":"not valid!"}}')
    $renameBad = Read-Lsp
    if ($null -eq $renameBad -or $renameBad -notmatch '"result":null') { throw "invalid rename should be null: $renameBad" }

    # prepareRename returns the identifier range and placeholder
    Send-Lsp ('{"jsonrpc":"2.0","id":9,"method":"textDocument/prepareRename","params":{"textDocument":{"uri":"' + $docUri + '"},"position":{"line":4,"character":16}}}')
    $prepare = Read-Lsp
    if ($null -eq $prepare -or $prepare -notmatch '"id":9') { throw "unexpected prepareRename response: $prepare" }
    if ($prepare -notmatch '"placeholder":"helper"') { throw "prepareRename placeholder should be helper: $prepare" }
    if ($prepare -notmatch '"start":\{"line":4,"character":16\}') { throw "prepareRename range should start at the identifier: $prepare" }

    # prepareRename on whitespace returns null
    Send-Lsp ('{"jsonrpc":"2.0","id":10,"method":"textDocument/prepareRename","params":{"textDocument":{"uri":"' + $docUri + '"},"position":{"line":2,"character":0}}}')
    $prepareNone = Read-Lsp
    if ($null -eq $prepareNone -or $prepareNone -notmatch '"result":null') { throw "prepareRename on whitespace should be null: $prepareNone" }

    # signatureHelp inside `helper(` returns the declaration from the buffer
    Send-Lsp ('{"jsonrpc":"2.0","id":11,"method":"textDocument/signatureHelp","params":{"textDocument":{"uri":"' + $docUri + '"},"position":{"line":4,"character":23}}}')
    $sig = Read-Lsp
    if ($null -eq $sig -or $sig -notmatch '"id":11') { throw "unexpected signatureHelp response: $sig" }
    if ($sig -notmatch '"signatures"') { throw "signatureHelp should return signatures: $sig" }
    if ($sig -notmatch '"label":"helper\(n: i32\) -> i32"') { throw "signatureHelp should offer helper(n: i32) -> i32: $sig" }
    if ($sig -notmatch '"activeParameter":0') { throw "signatureHelp should report the active parameter: $sig" }

    # signatureHelp outside a call returns null
    Send-Lsp ('{"jsonrpc":"2.0","id":12,"method":"textDocument/signatureHelp","params":{"textDocument":{"uri":"' + $docUri + '"},"position":{"line":0,"character":3}}}')
    $sigNone = Read-Lsp
    if ($null -eq $sigNone -or $sigNone -notmatch '"result":null') { throw "signatureHelp outside a call should be null: $sigNone" }

    # workspace/symbol lists the top-level declarations of the open document
    Send-Lsp '{"jsonrpc":"2.0","id":13,"method":"workspace/symbol","params":{"query":""}}'
    $symbols = Read-Lsp
    if ($null -eq $symbols -or $symbols -notmatch '"id":13') { throw "unexpected workspace/symbol response: $symbols" }
    if ($symbols -notmatch '"name":"helper"') { throw "workspace/symbol should list helper: $symbols" }
    if ($symbols -notmatch '"name":"main"') { throw "workspace/symbol should list main: $symbols" }

    # workspace/symbol filters by the query
    Send-Lsp '{"jsonrpc":"2.0","id":14,"method":"workspace/symbol","params":{"query":"help"}}'
    $symbolsFiltered = Read-Lsp
    if ($symbolsFiltered -notmatch '"name":"helper"') { throw "filtered workspace/symbol should list helper: $symbolsFiltered" }
    if ($symbolsFiltered -match '"name":"main"') { throw "filtered workspace/symbol should not list main: $symbolsFiltered" }

    # an unsaved buffer with a type error reports MK3006 from semantic analysis
    $badSource = @(
        'import std.io',
        '',
        'fn main() -> i32:',
        '    let answer: i32 = "not a number"',
        '    print(answer)',
        '    return 0'
    ) -join "`n"
    $badUri = 'file:///C:/mkod-lsp-test/unsaved.mkod'
    $didOpenBad = '{"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":"' + $badUri + '","languageId":"mkod","version":1,"text":' + (ConvertTo-Json -InputObject $badSource -Compress) + '}}}'
    Send-Lsp $didOpenBad
    $badDiag = Read-Lsp
    if ($null -eq $badDiag -or $badDiag -notmatch 'publishDiagnostics') { throw "unsaved didOpen did not publish diagnostics: $badDiag" }
    if ($badDiag -notmatch 'MK3006') { throw "unsaved buffer should report MK3006 from sema: $badDiag" }

    # didChange to valid text clears the semantic diagnostic
    $fixedSource = @(
        'import std.io',
        '',
        'fn main() -> i32:',
        '    let answer: i32 = 42',
        '    print(answer)',
        '    return 0'
    ) -join "`n"
    $didChange = '{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"' + $badUri + '","version":2},"contentChanges":[{"text":' + (ConvertTo-Json -InputObject $fixedSource -Compress) + '}]}}'
    Send-Lsp $didChange
    $fixedDiag = Read-Lsp
    if ($null -eq $fixedDiag -or $fixedDiag -notmatch 'publishDiagnostics') { throw "didChange did not publish diagnostics: $fixedDiag" }
    if ($fixedDiag -notmatch '"diagnostics":\[\]') { throw "fixed buffer should have no diagnostics: $fixedDiag" }

    # MKOD 1.0.3: the diagnostic range must cover the whole identifier, not one
    # character: MK3003 on `unknown_name` (starts at character 17, 12 chars long).
    $rangeSource = @(
        'import std.io',
        '',
        'fn main() -> i32:',
        '    let answer = unknown_name',
        '    return 0'
    ) -join "`n"
    $rangeUri = 'file:///C:/mkod-lsp-test/range.mkod'
    $didOpenRange = '{"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":"' + $rangeUri + '","languageId":"mkod","version":1,"text":' + (ConvertTo-Json -InputObject $rangeSource -Compress) + '}}}'
    Send-Lsp $didOpenRange
    $rangeDiag = Read-Lsp
    if ($null -eq $rangeDiag -or $rangeDiag -notmatch 'MK3003') { throw "expected MK3003 for the unknown identifier: $rangeDiag" }
    if ($rangeDiag -notmatch '"range":\{"start":\{"line":3,"character":17\},"end":\{"line":3,"character":29\}\}') {
        throw "MK3003 range should cover 'unknown_name' (17..29): $rangeDiag"
    }
    Send-Lsp ('{"jsonrpc":"2.0","method":"textDocument/didClose","params":{"textDocument":{"uri":"' + $rangeUri + '"}}}')
    $closeDiag = Read-Lsp
    if ($null -eq $closeDiag -or $closeDiag -notmatch 'publishDiagnostics') { throw "didClose did not publish diagnostics: $closeDiag" }

    # MKOD 1.0.5 stage 6: the ownership / borrow checks (MK3060-MK3062) are off by
    # default in the language server and turn on with `workspace/didChangeConfiguration`
    # (`settings.markk.strict`). Open documents at that point: main.mkod, unsaved.mkod.
    $strictSource = @(
        'fn bad() -> ptr i32:',
        '    let x = 1',
        '    return &x',
        '',
        'fn main() -> i32:',
        '    return 0'
    ) -join "`n"
    $strictUri = 'file:///C:/mkod-lsp-test/strict.mkod'
    $didOpenStrict = '{"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":"' + $strictUri + '","languageId":"mkod","version":1,"text":' + (ConvertTo-Json -InputObject $strictSource -Compress) + '}}}'
    Send-Lsp $didOpenStrict
    $strictOff = Read-Lsp
    if ($null -eq $strictOff -or $strictOff -notmatch 'publishDiagnostics') { throw "strict buffer did not publish diagnostics: $strictOff" }
    if ($strictOff -match 'MK3060') { throw "MK3060 must only be reported in strict mode: $strictOff" }

    Send-Lsp '{"jsonrpc":"2.0","method":"workspace/didChangeConfiguration","params":{"settings":{"markk":{"strict":true}}}}'
    $strictSeen = $false
    for ($i = 0; $i -lt 3; $i++) {
        $msg = Read-Lsp
        if ($null -eq $msg) { throw "didChangeConfiguration published nothing (iteration $i)" }
        if ($msg -match 'publishDiagnostics' -and $msg -match 'MK3060') { $strictSeen = $true }
    }
    if (-not $strictSeen) { throw 'settings.markk.strict=true must publish MK3060 for the open strict buffer' }

    Send-Lsp '{"jsonrpc":"2.0","method":"workspace/didChangeConfiguration","params":{"settings":{"markk":{"strict":false}}}}'
    for ($i = 0; $i -lt 3; $i++) {
        $msg = Read-Lsp
        if ($null -eq $msg) { throw "didChangeConfiguration strict=false published nothing (iteration $i)" }
        if ($msg -match 'MK3060') { throw "MK3060 must disappear after strict=false: $msg" }
    }

    Send-Lsp ('{"jsonrpc":"2.0","method":"textDocument/didClose","params":{"textDocument":{"uri":"' + $strictUri + '"}}}')
    $strictClose = Read-Lsp
    if ($null -eq $strictClose -or $strictClose -notmatch 'publishDiagnostics') { throw "didClose of the strict buffer did not publish: $strictClose" }

    Send-Lsp '{"jsonrpc":"2.0","id":15,"method":"shutdown","params":null}'
    $shutdown = Read-Lsp
    if ($null -eq $shutdown -or $shutdown -notmatch '"id":15' -or $shutdown -notmatch '"result":null') {
        throw "unexpected shutdown response: $shutdown"
    }
    Send-Lsp '{"jsonrpc":"2.0","method":"exit"}'
    $stdin.Close()
    if (-not $process.WaitForExit(5000)) { throw 'markk lsp did not exit' }
    if ($process.ExitCode -ne 0) { throw "markk lsp exit code $($process.ExitCode)" }
    Write-Output 'lsp OK: initialize + diagnostics + definition + references + rename + prepareRename + signatureHelp + workspace/symbol + unsaved sema + strict + shutdown'
    exit 0
} finally {
    if (-not $process.HasExited) { $process.Kill() }
    $process.Dispose()
}
