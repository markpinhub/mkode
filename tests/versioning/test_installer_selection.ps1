param(
    [Parameter(Mandatory = $true)][string]$Setup
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8

# MKOD 1.0.6: the installer lets the user choose which optional components are
# installed (`--components examples,docs,editors`) and which VS Code family
# editors are configured (`--editors vscode,insiders,cursor,codium`).
if (-not (Test-Path -LiteralPath $Setup)) {
    Write-Host "SKIP: installer not found: $Setup"
    exit 77
}
$Setup = (Resolve-Path -LiteralPath $Setup).Path

# The version under test follows the installer itself (MKOD 1.0.7): the
# installer creates <root>\<version> and names the VSIX packages after it, so
# every expected path is built from the setup's own version string instead of
# a version written into this test.
$versionText = (& $Setup --version 2>&1 | Out-String)
$versionMatch = [regex]::Match($versionText, 'MKOD ([0-9]+\.[0-9]+\.[0-9]+) Setup')
if (-not $versionMatch.Success) { throw "cannot read the installer version: $versionText" }
$version = $versionMatch.Groups[1].Value

$script:checks = 0
$script:failures = @()
function Assert-True {
    param([string]$Name, [bool]$Condition, [string]$Detail = '')
    $script:checks++
    if (-not $Condition) {
        $script:failures += "$Name" + $(if ($Detail -ne '') { ": $Detail" } else { '' })
    }
}

function Invoke-Setup {
    param([string[]]$Arguments, [hashtable]$Env = @{})
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $Setup
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.CreateNoWindow = $true
    $psi.StandardOutputEncoding = [System.Text.Encoding]::UTF8
    $psi.StandardErrorEncoding = [System.Text.Encoding]::UTF8
    $psi.Arguments = ($Arguments | ForEach-Object { if ($_ -match '\s') { '"' + $_ + '"' } else { $_ } }) -join ' '
    # MKOD 1.0.6: never touch the editors of the machine that runs the test -
    # LOCALAPPDATA, USERPROFILE and PATH point at the fake tree below.
    $merged = @{}
    foreach ($key in $script:safeEnv.Keys) { $merged[$key] = $script:safeEnv[$key] }
    foreach ($key in $Env.Keys) { $merged[$key] = $Env[$key] }
    foreach ($key in $merged.Keys) {
        if ($null -eq $merged[$key]) { $psi.EnvironmentVariables.Remove($key) }
        else { $psi.EnvironmentVariables[$key] = [string]$merged[$key] }
    }
    $process = New-Object System.Diagnostics.Process
    $process.StartInfo = $psi
    $null = $process.Start()
    $outTask = $process.StandardOutput.ReadToEndAsync()
    $errTask = $process.StandardError.ReadToEndAsync()
    if (-not $process.WaitForExit(300000)) {
        $process.Kill()
        throw "setup did not exit: $($psi.Arguments)"
    }
    return [pscustomobject]@{ Code = $process.ExitCode; Text = ($outTask.Result + $errTask.Result) }
}

$tempBase = Join-Path ([IO.Path]::GetTempPath()) ('mkod-selection-' + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force -Path $tempBase | Out-Null
$script:safeEnv = @{
    LOCALAPPDATA = (Join-Path $tempBase 'env-local')
    APPDATA = (Join-Path $tempBase 'env-appdata')
    USERPROFILE = (Join-Path $tempBase 'env-profile')
    HOME = (Join-Path $tempBase 'env-home')
    PATH = "$env:SystemRoot\System32;$env:SystemRoot"
    VSCODE_EXTENSIONS = $null
}
New-Item -ItemType Directory -Force -Path $script:safeEnv.LOCALAPPDATA, $script:safeEnv.APPDATA, $script:safeEnv.USERPROFILE, $script:safeEnv.HOME | Out-Null
$roots = @()

try {
    $help = Invoke-Setup @('--help')
    Assert-True 'help lists --components' ($help.Text -like '*--components*') $help.Text
    Assert-True 'help lists --editors' ($help.Text -like '*--editors*') $help.Text
    Assert-True 'help lists windsurf' ($help.Text -like '*windsurf*') $help.Text
    Assert-True 'help lists emacs' ($help.Text -like '*emacs*') $help.Text

    # 1. Only the required components: no examples, no documents, no editors.
    $rootA = Join-Path $tempBase 'a'
    $roots += $rootA
    $dirA = Join-Path $rootA $version
    $a = Invoke-Setup @('--yes', '--no-path', '--root', $rootA, '--components', 'compiler,std,runtime')
    Assert-True 'minimal install succeeds' ($a.Code -eq 0) $a.Text
    Assert-True 'minimal install: markk.exe' (Test-Path -LiteralPath (Join-Path $dirA 'markk.exe'))
    Assert-True 'minimal install: std\core.mkod' (Test-Path -LiteralPath (Join-Path $dirA 'std\core.mkod'))
    Assert-True 'minimal install: mkod_rt.dll' (Test-Path -LiteralPath (Join-Path $dirA 'mkod_rt.dll'))
    Assert-True 'minimal install: runtime\lib\mkod_rtlib.lib' (Test-Path -LiteralPath (Join-Path $dirA 'runtime\lib\mkod_rtlib.lib'))
    Assert-True 'minimal install: no examples' (-not (Test-Path -LiteralPath (Join-Path $dirA 'examples')))
    Assert-True 'minimal install: no extensions' (-not (Test-Path -LiteralPath (Join-Path $dirA 'extensions')))
    Assert-True 'minimal install: no README' (-not (Test-Path -LiteralPath (Join-Path $dirA 'README.md')))
    Assert-True 'minimal install: components line' ($a.Text -like '*components: compiler, std, runtime*') $a.Text
    Assert-True 'minimal install: extensions skipped' ($a.Text -like '*IDE extensions: skipped*') $a.Text

    # 2. Default installation carries every component.
    $rootB = Join-Path $tempBase 'b'
    $roots += $rootB
    $dirB = Join-Path $rootB $version
    $b = Invoke-Setup @('--yes', '--no-path', '--no-extensions', '--root', $rootB)
    Assert-True 'full install succeeds' ($b.Code -eq 0) $b.Text
    Assert-True 'full install: examples' (Test-Path -LiteralPath (Join-Path $dirB 'examples\hello.mkod'))
    Assert-True 'full install: README' (Test-Path -LiteralPath (Join-Path $dirB 'README.md'))
    Assert-True 'full install: extensions' (Test-Path -LiteralPath (Join-Path $dirB 'extensions\vscode'))
    Assert-True 'full install: components line' ($b.Text -like '*components: compiler, std, runtime, examples, docs, editors*') $b.Text

    # 3. A single optional component: documents only.
    $rootC = Join-Path $tempBase 'c'
    $roots += $rootC
    $dirC = Join-Path $rootC $version
    $c = Invoke-Setup @('--yes', '--no-path', '--no-extensions', '--root', $rootC, '--components=docs')
    Assert-True 'docs-only install succeeds' ($c.Code -eq 0) $c.Text
    Assert-True 'docs-only install: README' (Test-Path -LiteralPath (Join-Path $dirC 'README.md'))
    Assert-True 'docs-only install: CHANGELOG' (Test-Path -LiteralPath (Join-Path $dirC 'CHANGELOG.md'))
    Assert-True 'docs-only install: no examples' (-not (Test-Path -LiteralPath (Join-Path $dirC 'examples')))
    Assert-True 'docs-only install: no extensions' (-not (Test-Path -LiteralPath (Join-Path $dirC 'extensions')))

    # 4. Unknown component and unknown editor are rejected before installing.
    $rootD = Join-Path $tempBase 'd'
    $badComponent = Invoke-Setup @('--yes', '--no-path', '--root', $rootD, '--components', 'compiler,bogus')
    Assert-True 'unknown component fails' ($badComponent.Code -ne 0) $badComponent.Text
    Assert-True 'unknown component message' ($badComponent.Text -like "*unknown component 'bogus'*") $badComponent.Text
    Assert-True 'unknown component installs nothing' (-not (Test-Path -LiteralPath (Join-Path $rootD $version)))
    $badEditor = Invoke-Setup @('--yes', '--no-path', '--root', $rootD, '--editors', 'notepad')
    Assert-True 'unknown editor fails' ($badEditor.Code -ne 0) $badEditor.Text
    Assert-True 'unknown editor message' ($badEditor.Text -like "*unknown editor 'notepad'*") $badEditor.Text

    # 5. Editor selection: `none` skips the IDE step, a named editor is accepted.
    $rootE = Join-Path $tempBase 'e'
    $roots += $rootE
    $noneEditors = Invoke-Setup @('--yes', '--no-path', '--root', $rootE, '--editors', 'none')
    Assert-True 'editors none succeeds' ($noneEditors.Code -eq 0) $noneEditors.Text
    Assert-True 'editors none skips' ($noneEditors.Text -like '*IDE extensions: skipped*') $noneEditors.Text

    $rootF = Join-Path $tempBase 'f'
    $roots += $rootF
    $namedEditor = Invoke-Setup @('--yes', '--no-path', '--root', $rootF, '--editors', 'vscode')
    Assert-True 'editors vscode succeeds' ($namedEditor.Code -eq 0) $namedEditor.Text
    Assert-True 'editors vscode reports the step' ($namedEditor.Text -like '*IDE extensions*') $namedEditor.Text
    Assert-True 'editors vscode installs the payload' (Test-Path -LiteralPath (Join-Path $rootF "$version\extensions\vscode"))
    Assert-True 'installed payload carries the Visual Studio VSIX' `
        (Test-Path -LiteralPath (Join-Path $rootF "$version\extensions\visualstudio\mkod-visualstudio-$version.vsix"))
    Assert-True 'installed payload has no Visual Studio descriptor' `
        (-not (Test-Path -LiteralPath (Join-Path $rootF "$version\extensions\visualstudio\mkod-lsp.json")))

    # 6. A component list can also name `none` / `all`.
    $rootG = Join-Path $tempBase 'g'
    $roots += $rootG
    $all = Invoke-Setup @('--yes', '--no-path', '--no-extensions', '--root', $rootG, '--components', 'none', '--editors', 'all')
    Assert-True 'components none succeeds' ($all.Code -eq 0) $all.Text
    Assert-True 'components none: no examples' (-not (Test-Path -LiteralPath (Join-Path $rootG "$version\examples")))
    Assert-True 'components none: no docs' (-not (Test-Path -LiteralPath (Join-Path $rootG "$version\README.md")))
    Assert-True 'components none: compiler installed' (Test-Path -LiteralPath (Join-Path $rootG "$version\markk.exe"))

    # 7. Editor detection on fake folders: the installer configures every
    #    selected editor that is installed and leaves the others alone.
    $fakeLocal = $script:safeEnv.LOCALAPPDATA
    $fakeMarkers = Join-Path $tempBase 'fake-markers'
    New-Item -ItemType Directory -Force -Path $fakeMarkers | Out-Null
    $fakeEditors = @{
        vscode   = Join-Path $fakeLocal 'Programs\Microsoft VS Code\bin\code.cmd'
        insiders = Join-Path $fakeLocal 'Programs\Microsoft VS Code Insiders\bin\code-insiders.cmd'
    }
    foreach ($id in $fakeEditors.Keys) {
        $path = $fakeEditors[$id]
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $path) | Out-Null
        $marker = Join-Path $fakeMarkers ($id + '.installed')
        $log = Join-Path $fakeMarkers ($id + '.log')
        $lines = @(
            '@echo off',
            'setlocal',
            ('echo %*>>"' + $log + '"'),
            'if "%~1"=="--version" (',
            '  echo 1.95.0',
            '  exit /b 0',
            ')',
            'if "%~1"=="--list-extensions" (',
            ('  if exist "' + $marker + '" echo mkod.mkod'),
            '  exit /b 0',
            ')',
            'if "%~1"=="--install-extension" (',
            ('  echo %~2>"' + $marker + '"'),
            '  exit /b 0',
            ')',
            'if "%~1"=="--uninstall-extension" (',
            ('  if exist "' + $marker + '" del "' + $marker + '"'),
            '  exit /b 0',
            ')',
            'exit /b 0')
        Set-Content -LiteralPath $path -Encoding ASCII -Value $lines
    }
    $rootH = Join-Path $tempBase 'h'
    $roots += $rootH
    $h = Invoke-Setup @('--yes', '--no-path', '--root', $rootH, '--editors', 'vscode,insiders')
    Assert-True 'fake editors install succeeds' ($h.Code -eq 0) $h.Text
    Assert-True 'fake editors: vscode detected' ($h.Text -like '*detected Visual Studio Code 1.95.0*') $h.Text
    Assert-True 'fake editors: insiders detected' ($h.Text -like '*detected Visual Studio Code Insiders 1.95.0*') $h.Text
    Assert-True 'fake editors: vscode installed' (Test-Path -LiteralPath (Join-Path $fakeMarkers 'vscode.installed'))
    Assert-True 'fake editors: insiders installed' (Test-Path -LiteralPath (Join-Path $fakeMarkers 'insiders.installed'))
    $vscodeLog = Get-Content -LiteralPath (Join-Path $fakeMarkers 'vscode.log') -Raw
    Assert-True 'fake editors: install command line' ($vscodeLog -like "*--install-extension*mkod-$version.vsix*--force*") $vscodeLog

    # Only the named editor is configured.
    $rootI = Join-Path $tempBase 'i'
    $roots += $rootI
    Remove-Item -LiteralPath (Join-Path $fakeMarkers 'insiders.installed') -Force
    $i = Invoke-Setup @('--yes', '--no-path', '--root', $rootI, '--editors', 'vscode')
    Assert-True 'one editor install succeeds' ($i.Code -eq 0) $i.Text
    Assert-True 'one editor: insiders not configured' ($i.Text -notlike '*Insiders*') $i.Text
    Assert-True 'one editor: insiders untouched' (-not (Test-Path -LiteralPath (Join-Path $fakeMarkers 'insiders.installed')))

    # 8. Drop-in editors on fake configuration folders: the installer writes
    #    the files that start `markk lsp` and backs up foreign settings.
    $fakeApp = $script:safeEnv.APPDATA
    $fakeProfile = $script:safeEnv.USERPROFILE
    $fakeNvim = Join-Path $fakeLocal 'nvim'
    $fakeZed = Join-Path $fakeApp 'Zed'
    $fakeHelix = Join-Path $fakeApp 'helix'
    $fakeEmacs = Join-Path $fakeApp '.emacs.d'
    $fakeJetBrains = Join-Path $fakeApp 'JetBrains\IntelliJIdea2025.1'
    $fakeVs = Join-Path $fakeApp 'Microsoft\VisualStudio\17.0_mkodtest'
    $fakeVim = Join-Path $fakeProfile 'vimfiles'
    $fakeSublime = Join-Path $fakeApp 'Sublime Text'
    $fakeNpp = Join-Path $fakeApp 'Notepad++'
    $fakeKate = Join-Path $fakeLocal 'kate'
    foreach ($folder in @($fakeNvim, $fakeZed, $fakeHelix, $fakeEmacs, $fakeJetBrains, $fakeVs, $fakeVim, $fakeSublime, $fakeNpp, $fakeKate)) {
        New-Item -ItemType Directory -Force -Path $folder | Out-Null
    }
    Set-Content -LiteralPath (Join-Path $fakeZed 'settings.json') -Encoding ASCII -Value '{"theme": "One Dark"}'
    Set-Content -LiteralPath (Join-Path $fakeHelix 'languages.toml') -Encoding ASCII -Value "[editor]`nline-number = `"relative`""
    Set-Content -LiteralPath (Join-Path $fakeEmacs 'init.el') -Encoding ASCII -Value '(setq inhibit-startup-screen t)'
    # Visual Studio is VSIX-only since 1.0.6: a stale mkod-lsp.json written by an
    # earlier build must be deleted and no new one may appear.
    $vsDescriptor = Join-Path $fakeApp 'Microsoft\VisualStudio\mkod-lsp\mkod-lsp.json'
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $vsDescriptor) | Out-Null
    Set-Content -LiteralPath $vsDescriptor -Encoding ASCII -Value '{"markk": true}'

    $rootJ = Join-Path $tempBase 'j'
    $roots += $rootJ
    $j = Invoke-Setup @('--yes', '--no-path', '--root', $rootJ, '--editors', 'neovim,zed,helix,emacs,jetbrains,visualstudio')
    Assert-True 'drop-in install succeeds' ($j.Code -eq 0) $j.Text
    Assert-True 'drop-in install reports Neovim' ($j.Text -like '*detected Neovim*') $j.Text
    Assert-True 'drop-in install reports the LSP configuration' ($j.Text -like '*installed the MKOD LSP configuration for Neovim*') $j.Text
    $nvimLsp = Join-Path $fakeNvim 'lsp\mkod.lua'
    $nvimFt = Join-Path $fakeNvim 'ftdetect\mkod.lua'
    Assert-True 'drop-in install wrote nvim lsp/mkod.lua' (Test-Path -LiteralPath $nvimLsp)
    Assert-True 'drop-in install wrote nvim ftdetect/mkod.lua' (Test-Path -LiteralPath $nvimFt)
    Assert-True 'nvim lsp starts markk lsp' ((Get-Content -LiteralPath $nvimLsp -Raw) -like "*'markk'*") (Get-Content -LiteralPath $nvimLsp -Raw)
    Assert-True 'drop-in install wrote the JetBrains descriptor' (Test-Path -LiteralPath (Join-Path $fakeJetBrains 'lsp4ij\mkod.json'))
    Assert-True 'drop-in install reports Visual Studio as VSIX-only' `
        ($j.Text -like '*Visual Studio is VSIX-only: no configuration file was written*') $j.Text
    Assert-True 'drop-in install removed the stale Visual Studio descriptor' `
        (-not (Test-Path -LiteralPath $vsDescriptor)) $j.Text
    Assert-True 'drop-in install pruned the empty Visual Studio mkod-lsp folder' `
        (-not (Test-Path -LiteralPath (Join-Path $fakeApp 'Microsoft\VisualStudio\mkod-lsp')))
    $zedText = Get-Content -LiteralPath (Join-Path $fakeZed 'settings.json') -Raw
    Assert-True 'zed keeps the foreign theme' ($zedText -like '*One Dark*') $zedText
    Assert-True 'zed merges the MKOD lsp entry' (($zedText -like '*"mkod"*') -and ($zedText -like '*"markk"*')) $zedText
    Assert-True 'zed backup exists' (Test-Path -LiteralPath (Join-Path $fakeZed 'settings.json.mkod-backup'))
    $helixText = Get-Content -LiteralPath (Join-Path $fakeHelix 'languages.toml') -Raw
    Assert-True 'helix keeps the foreign table' ($helixText.Contains('[editor]')) $helixText
    Assert-True 'helix appends the MKOD block' ($helixText.Contains('>>> MKOD')) $helixText
    Assert-True 'helix backup exists' (Test-Path -LiteralPath (Join-Path $fakeHelix 'languages.toml.mkod-backup'))
    $emacsInit = Get-Content -LiteralPath (Join-Path $fakeEmacs 'init.el') -Raw
    Assert-True 'emacs keeps the foreign init.el' ($emacsInit.Contains('inhibit-startup-screen')) $emacsInit
    Assert-True 'emacs appends the MKOD block' ($emacsInit.Contains('>>> MKOD')) $emacsInit
    Assert-True 'emacs mkod-lsp.el exists' (Test-Path -LiteralPath (Join-Path $fakeEmacs 'mkod-lsp.el'))
    Assert-True 'drop-in selection left vim alone' (-not (Test-Path -LiteralPath (Join-Path $fakeVim 'plugin\mkod_lsp.vim')))
    Assert-True 'drop-in selection left sublime alone' (-not (Test-Path -LiteralPath (Join-Path $fakeSublime 'Packages\User\mkod.sublime-syntax')))
    Assert-True 'drop-in selection left notepad++ alone' (-not (Test-Path -LiteralPath (Join-Path $fakeNpp 'userDefineLangs\mkod.xml')))
    Assert-True 'drop-in selection left kate alone' (-not (Test-Path -LiteralPath (Join-Path $fakeKate 'lspclient\mkod.json')))

    # The uninstall path removes the extension from the editors it configured.
    $uninstall = Invoke-Setup @('--root', $rootI, '--uninstall-all', '--yes')
    Assert-True 'uninstall succeeds' ($uninstall.Code -eq 0) $uninstall.Text
    Assert-True 'uninstall removed the vscode extension' (-not (Test-Path -LiteralPath (Join-Path $fakeMarkers 'vscode.installed')))
    Assert-True 'uninstall removed the nvim LSP file' (-not (Test-Path -LiteralPath $nvimLsp))
    Assert-True 'uninstall removed the nvim filetype file' (-not (Test-Path -LiteralPath $nvimFt))
    Assert-True 'uninstall kept the foreign nvim folder' (Test-Path -LiteralPath $fakeNvim)
    $zedAfter = Get-Content -LiteralPath (Join-Path $fakeZed 'settings.json') -Raw
    Assert-True 'uninstall keeps the zed theme' ($zedAfter -like '*One Dark*') $zedAfter
    Assert-True 'uninstall removes the zed MKOD entry' ($zedAfter -notlike '*mkod*') $zedAfter
    $helixAfter = Get-Content -LiteralPath (Join-Path $fakeHelix 'languages.toml') -Raw
    Assert-True 'uninstall keeps the helix table' ($helixAfter.Contains('[editor]')) $helixAfter
    Assert-True 'uninstall removes the helix MKOD block' (-not $helixAfter.Contains('>>> MKOD')) $helixAfter
    $emacsAfter = Get-Content -LiteralPath (Join-Path $fakeEmacs 'init.el') -Raw
    Assert-True 'uninstall keeps the emacs init.el' ($emacsAfter.Contains('inhibit-startup-screen')) $emacsAfter
    Assert-True 'uninstall removes the emacs MKOD block' (-not $emacsAfter.Contains('>>> MKOD')) $emacsAfter
    Assert-True 'uninstall removed emacs mkod-lsp.el' (-not (Test-Path -LiteralPath (Join-Path $fakeEmacs 'mkod-lsp.el')))
    Assert-True 'uninstall removed the JetBrains descriptor' (-not (Test-Path -LiteralPath (Join-Path $fakeJetBrains 'lsp4ij\mkod.json')))
    Assert-True 'uninstall reports Visual Studio as VSIX-only' `
        ($uninstall.Text -like '*is VSIX-only: no configuration file to remove*') $uninstall.Text
    Assert-True 'uninstall wrote no Visual Studio descriptor' (-not (Test-Path -LiteralPath $vsDescriptor))
} finally {
    foreach ($root in $roots) {
        if (Test-Path -LiteralPath $root) {
            Invoke-Setup @('--root', $root, '--uninstall-all', '--yes', '--no-extensions') | Out-Null
        }
    }
    if (Test-Path -LiteralPath $tempBase) {
        Remove-Item -LiteralPath $tempBase -Recurse -Force -ErrorAction SilentlyContinue
    }
}

if ($script:failures.Count -gt 0) {
    foreach ($failure in $script:failures) { Write-Host "FAIL: $failure" }
    Write-Host "installer selection FAILED ($($script:failures.Count) of $($script:checks) checks)"
    exit 1
}
Write-Host "installer selection OK ($($script:checks) checks)"
