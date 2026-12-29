param(
    [Parameter(Mandatory = $true)][string]$Markk,
    [Parameter(Mandatory = $true)][string]$WorkDir,
    [string]$RepoRoot = ''
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8

# MKOD 1.0.6: `markk editors list|install|remove` for every supported editor.
# The test builds fake editor folders and launchers under a temporary tree:
#   * the VS Code family (Visual Studio Code, Insiders, Cursor, VSCodium,
#     Windsurf) with fake launchers that record their arguments;
#   * the drop-in editors (JetBrains IDEs, Neovim, Vim, Sublime Text,
#     Notepad++, Kate, Zed, Helix, Emacs) with fake configuration folders;
#   * Visual Studio, which is VSIX-only: no configuration file is written and an
#     obsolete mkod-lsp.json left by an earlier build is deleted.
# LOCALAPPDATA, APPDATA, USERPROFILE, HOME and PATH are redirected to the fake
# tree, so nothing on the real machine is touched.

$Markk = (Resolve-Path -LiteralPath $Markk).Path
$versionText = (& $Markk --version | Out-String)
if ($versionText -notmatch 'MarkK\s+(\d+\.\d+\.\d+)') { Write-Error "cannot read the version: $versionText"; exit 1 }
$mkodVersion = $Matches[1]

# Repository root: -RepoRoot (the build tree may live outside the repository),
# then the script's own location (<repo>\tests\integration\..\..), then the
# folder above the build tree that holds markk.exe.
$repoRoot = ''
foreach ($candidate in @($RepoRoot, (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)))) {
    if ($candidate -and (Test-Path -LiteralPath (Join-Path $candidate 'extensions\neovim\lsp\mkod.lua'))) {
        $repoRoot = (Resolve-Path -LiteralPath $candidate).Path
        break
    }
}
if (-not $repoRoot) {
    $probe = Split-Path -Parent $Markk
    while ($probe -and -not (Test-Path -LiteralPath (Join-Path $probe 'extensions\neovim\lsp\mkod.lua'))) {
        $probe = Split-Path -Parent $probe
    }
    if (-not $probe) { Write-Error "cannot locate the repository extensions folder from $Markk (pass -RepoRoot)"; exit 1 }
    $repoRoot = (Resolve-Path -LiteralPath $probe).Path
}

$script:checks = 0
$script:failures = @()
function Assert-True {
    param([string]$Name, [bool]$Condition, [string]$Detail = '')
    $script:checks++
    if (-not $Condition) {
        $script:failures += "$Name" + $(if ($Detail -ne '') { ": $Detail" } else { '' })
    }
}

function Invoke-Markk {
    param([string]$Exe, [string[]]$Arguments, [hashtable]$Env = @{})
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $Exe
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.CreateNoWindow = $true
    $psi.StandardOutputEncoding = [System.Text.Encoding]::UTF8
    $psi.StandardErrorEncoding = [System.Text.Encoding]::UTF8
    $psi.Arguments = ($Arguments | ForEach-Object { if ($_ -match '\s') { '"' + $_ + '"' } else { $_ } }) -join ' '
    foreach ($key in $Env.Keys) {
        if ($null -eq $Env[$key]) { $psi.EnvironmentVariables.Remove($key) }
        else { $psi.EnvironmentVariables[$key] = [string]$Env[$key] }
    }
    $process = New-Object System.Diagnostics.Process
    $process.StartInfo = $psi
    $null = $process.Start()
    $outTask = $process.StandardOutput.ReadToEndAsync()
    $errTask = $process.StandardError.ReadToEndAsync()
    if (-not $process.WaitForExit(120000)) {
        $process.Kill()
        throw "markk did not exit: $($psi.Arguments)"
    }
    return [pscustomobject]@{ Code = $process.ExitCode; Text = ($outTask.Result + $errTask.Result) }
}

function New-FakeLauncher {
    param([string]$Path, [string]$Log, [string]$Marker, [string]$Fail, [string]$Version)
    $folder = Split-Path -Parent $Path
    New-Item -ItemType Directory -Force -Path $folder | Out-Null
    $lines = @(
        '@echo off',
        'setlocal',
        ('echo %*>>"' + $Log + '"'),
        'if "%~1"=="--version" (',
        ('  echo ' + $Version),
        '  echo 5f2e1c0a9b8d7e6f5a4b3c2d1e0f9a8b7c6d5e4f',
        '  echo x64',
        '  exit /b 0',
        ')',
        'if "%~1"=="--list-extensions" (',
        ('  if exist "' + $Marker + '" echo mkod.mkod'),
        '  exit /b 0',
        ')',
        'if "%~1"=="--install-extension" (',
        ('  if exist "' + $Fail + '" ('),
        '    echo extension install failed',
        '    exit /b 1',
        '  )',
        ('  echo %~2>"' + $Marker + '"'),
        "  echo Extension 'mkod.mkod' was successfully installed.",
        '  exit /b 0',
        ')',
        'if "%~1"=="--uninstall-extension" (',
        ('  if exist "' + $Marker + '" del "' + $Marker + '"'),
        "  echo Extension 'mkod.mkod' was successfully uninstalled.",
        '  exit /b 0',
        ')',
        'exit /b 0')
    Set-Content -LiteralPath $Path -Encoding ASCII -Value $lines
}

function Read-Text([string]$Path) {
    if (-not (Test-Path -LiteralPath $Path)) { return '' }
    return (Get-Content -LiteralPath $Path -Raw)
}

$base = Join-Path $WorkDir 'fake'
if (Test-Path -LiteralPath $base) { Remove-Item -LiteralPath $base -Recurse -Force }
New-Item -ItemType Directory -Force -Path $base | Out-Null
$localAppData = Join-Path $base 'LocalAppData'
$appData = Join-Path $base 'AppData'
$profile = Join-Path $base 'UserProfile'
$logs = Join-Path $base 'logs'
$markers = Join-Path $base 'markers'
$empty = Join-Path $base 'empty'
foreach ($folder in @($localAppData, $appData, $profile, $logs, $markers, $empty)) {
    New-Item -ItemType Directory -Force -Path $folder | Out-Null
}

# The VS Code family: one fake launcher per editor.
$launchers = @{
    vscode   = Join-Path $localAppData 'Programs\Microsoft VS Code\bin\code.cmd'
    insiders = Join-Path $localAppData 'Programs\Microsoft VS Code Insiders\bin\code-insiders.cmd'
    cursor   = Join-Path $localAppData 'Programs\Cursor\resources\app\bin\cursor.cmd'
    codium   = Join-Path $localAppData 'Programs\VSCodium\bin\codium.cmd'
    windsurf = Join-Path $localAppData 'Programs\Windsurf\bin\windsurf.cmd'
}
$versions = @{ vscode = '1.95.0'; insiders = '1.96.0-insider'; cursor = '0.42.0'; codium = '1.94.2'; windsurf = '1.20.1' }
$failFiles = @{}
foreach ($id in @('vscode', 'insiders', 'cursor', 'codium', 'windsurf')) {
    $failFiles[$id] = Join-Path $markers ($id + '.fail')
    New-FakeLauncher -Path $launchers[$id] -Log (Join-Path $logs ($id + '.log')) `
        -Marker (Join-Path $markers ($id + '.installed')) -Fail $failFiles[$id] -Version $versions[$id]
}

# The drop-in editors: one fake configuration folder per editor.
$configRoots = @{
    jetbrains    = Join-Path $appData 'JetBrains'
    visualstudio = Join-Path $appData 'Microsoft\VisualStudio'
    neovim       = Join-Path $localAppData 'nvim'
    vim          = Join-Path $profile 'vimfiles'
    sublime      = Join-Path $appData 'Sublime Text'
    notepadpp    = Join-Path $appData 'Notepad++'
    kate         = Join-Path $localAppData 'kate'
    zed          = Join-Path $appData 'Zed'
    helix        = Join-Path $appData 'helix'
    emacs        = Join-Path $appData '.emacs.d'
}
New-Item -ItemType Directory -Force -Path (Join-Path $configRoots.jetbrains 'IntelliJIdea2025.1') | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $configRoots.visualstudio '17.0_mkodtest') | Out-Null
foreach ($id in @('neovim', 'vim', 'sublime', 'notepadpp', 'kate', 'zed', 'helix', 'emacs')) {
    New-Item -ItemType Directory -Force -Path $configRoots[$id] | Out-Null
}

$dropIns = @{
    jetbrains    = @((Join-Path $configRoots.jetbrains 'IntelliJIdea2025.1\lsp4ij\mkod.json'))
    neovim       = @((Join-Path $configRoots.neovim 'lsp\mkod.lua'), (Join-Path $configRoots.neovim 'ftdetect\mkod.lua'))
    vim          = @((Join-Path $configRoots.vim 'plugin\mkod_lsp.vim'), (Join-Path $configRoots.vim 'ftdetect\mkod.vim'))
    sublime      = @((Join-Path $configRoots.sublime 'Packages\User\mkod.sublime-syntax'), (Join-Path $configRoots.sublime 'Packages\User\LSP-mkod.sublime-settings'))
    notepadpp    = @((Join-Path $configRoots.notepadpp 'userDefineLangs\mkod.xml'), (Join-Path $configRoots.notepadpp 'plugins\Config\mkod-lsp.xml'))
    kate         = @((Join-Path $configRoots.kate 'lspclient\mkod.json'), (Join-Path $configRoots.kate 'syntax\mkod.xml'))
    zed          = @((Join-Path $configRoots.zed 'settings.json'))
    helix        = @((Join-Path $configRoots.helix 'languages.toml'))
    emacs        = @((Join-Path $configRoots.emacs 'mkod-lsp.el'), (Join-Path $configRoots.emacs 'init.el'))
}
$filesEditors = @('jetbrains', 'neovim', 'vim', 'sublime', 'notepadpp', 'kate', 'zed', 'helix', 'emacs')
$vsixEditors = @('vscode', 'insiders', 'cursor', 'codium', 'windsurf')
# Visual Studio is VSIX-only: the descriptor an earlier 1.0.6 build wrote is
# obsolete and must never be written again.
$vsDescriptor = Join-Path $configRoots.visualstudio 'mkod-lsp\mkod-lsp.json'

# The installed layout: markk.exe next to extensions\<editor>\ and the VSIX.
$appDir = Join-Path $base 'app'
$appExtensions = Join-Path $appDir 'extensions'
New-Item -ItemType Directory -Force -Path (Join-Path $appExtensions 'vscode') | Out-Null
Copy-Item -LiteralPath $Markk -Destination (Join-Path $appDir 'markk.exe')
$appVsix = Join-Path $appExtensions ('vscode\mkod-' + $mkodVersion + '.vsix')
Set-Content -LiteralPath $appVsix -Encoding ASCII -Value 'fake package'
foreach ($editor in $filesEditors + @('windsurf')) {
    $source = Join-Path $repoRoot ('extensions\' + $editor)
    if (-not (Test-Path -LiteralPath $source)) { Write-Error "repository extension folder missing: $source"; exit 1 }
    Copy-Item -LiteralPath $source -Destination (Join-Path $appExtensions $editor) -Recurse -Force
}
$appMarkk = Join-Path $appDir 'markk.exe'

function Fake-Env {
    param([switch]$NoEditors)
    if ($NoEditors) {
        return @{
            LOCALAPPDATA = $empty; APPDATA = $empty; USERPROFILE = $empty; HOME = $empty
            ProgramFiles = $empty; 'ProgramFiles(x86)' = $empty
            PATH = "$env:SystemRoot\System32;$env:SystemRoot"
            VSCODE_EXTENSIONS = $null
        }
    }
    return @{
        LOCALAPPDATA = $localAppData; APPDATA = $appData; USERPROFILE = $profile; HOME = $profile
        ProgramFiles = $empty; 'ProgramFiles(x86)' = $empty
        PATH = "$env:SystemRoot\System32;$env:SystemRoot"
        VSCODE_EXTENSIONS = $null
    }
}

function Editor-Log([string]$id) {
    $path = Join-Path $logs ($id + '.log')
    if (-not (Test-Path -LiteralPath $path)) { return '' }
    return (Get-Content -LiteralPath $path -Raw)
}

# 1. `list` shows every supported editor and whether the MKOD support is present.
$envAll = Fake-Env
$list = Invoke-Markk -Exe $appMarkk -Arguments @('editors', 'list') -Env $envAll
Assert-True 'list succeeds' ($list.Code -eq 0) $list.Text
Assert-True 'list header' ($list.Text -like '*MKOD editors (MarkK *') $list.Text
foreach ($id in $vsixEditors) {
    Assert-True "list shows the $id launcher" ($list.Text -like ('*' + $launchers[$id] + '*')) $list.Text
}
foreach ($id in $filesEditors) {
    Assert-True "list shows the $id folder" ($list.Text -like ('*' + $configRoots[$id] + '*')) $list.Text
}
Assert-True 'list: extension not installed' ($list.Text -like '*MKOD extension not installed*') $list.Text
Assert-True 'list: LSP not installed' ($list.Text -like '*MKOD LSP not installed*') $list.Text
Assert-True 'list shows the vscode version' ($list.Text -like '*Visual Studio Code 1.95.0*') $list.Text
Assert-True 'list shows the windsurf version' ($list.Text -like '*Windsurf 1.20.1*') $list.Text
Assert-True 'list shows the insiders label' ($list.Text -like '*Visual Studio Code Insiders*') $list.Text
Assert-True 'list shows Notepad++' ($list.Text -like '*Notepad++*') $list.Text
Assert-True 'list shows the visualstudio folder' ($list.Text -like ('*' + $configRoots.visualstudio + '*')) $list.Text
Assert-True 'list: visualstudio is VSIX-only' ($list.Text -like '*VSIX package, no configuration files*') $list.Text
Assert-True 'list: visualstudio has no obsolete descriptor' ($list.Text -notlike '*obsolete*') $list.Text

# 2. `--editors` narrows the list; `none` selects nothing.
$onlyVscode = Invoke-Markk -Exe $appMarkk -Arguments @('editors', 'list', '--editors', 'vscode') -Env $envAll
Assert-True 'list --editors vscode succeeds' ($onlyVscode.Code -eq 0) $onlyVscode.Text
Assert-True 'list --editors vscode has vscode' ($onlyVscode.Text -like '*Visual Studio Code 1.95.0*') $onlyVscode.Text
Assert-True 'list --editors vscode hides insiders' ($onlyVscode.Text -notlike '*Insiders*') $onlyVscode.Text
Assert-True 'list --editors vscode hides neovim' ($onlyVscode.Text -notlike '*Neovim*') $onlyVscode.Text
$none = Invoke-Markk -Exe $appMarkk -Arguments @('editors', 'list', '--editors=none') -Env $envAll
Assert-True 'editors none succeeds' ($none.Code -eq 0) $none.Text
Assert-True 'editors none says so' ($none.Text -like '*no editor selected*') $none.Text

# 3. `install` for one VS Code family editor runs `<launcher> --install-extension <vsix> --force`.
$install = Invoke-Markk -Exe $appMarkk -Arguments @('editors', 'install', '--editors', 'vscode', '--vsix', $appVsix) -Env $envAll
Assert-True 'install vscode succeeds' ($install.Code -eq 0) $install.Text
Assert-True 'install vscode reports the package' ($install.Text -like "*package: $appVsix*") $install.Text
Assert-True 'install vscode reports the editor' ($install.Text -like '*installed the MKOD extension*') $install.Text
$log = Editor-Log 'vscode'
Assert-True 'install vscode passed the package' ($log -like "*--install-extension `"$appVsix`" --force*") $log
Assert-True 'install vscode created the marker' (Test-Path -LiteralPath (Join-Path $markers 'vscode.installed'))
Assert-True 'install vscode left insiders alone' (-not (Test-Path -LiteralPath (Join-Path $markers 'insiders.installed')))

# Windsurf is part of the VS Code family: it installs the same package.
$windsurfInstall = Invoke-Markk -Exe $appMarkk -Arguments @('editors', 'install', '--editors', 'windsurf') -Env $envAll
Assert-True 'install windsurf succeeds' ($windsurfInstall.Code -eq 0) $windsurfInstall.Text
Assert-True 'install windsurf reports the editor' ($windsurfInstall.Text -like '*installed the MKOD extension*') $windsurfInstall.Text
Assert-True 'install windsurf created the marker' (Test-Path -LiteralPath (Join-Path $markers 'windsurf.installed'))
Assert-True 'install windsurf ran the launcher' ((Editor-Log 'windsurf') -like ('*--install-extension*mkod-' + $mkodVersion + '.vsix*--force*')) (Editor-Log 'windsurf')
$windsurfList = Invoke-Markk -Exe $appMarkk -Arguments @('editors', 'list', '--editors', 'windsurf') -Env $envAll
Assert-True 'list shows the windsurf extension' ($windsurfList.Text -like '*windsurf.cmd, MKOD extension installed*') $windsurfList.Text
$windsurfRemove = Invoke-Markk -Exe $appMarkk -Arguments @('editors', 'remove', '--editors', 'windsurf') -Env $envAll
Assert-True 'remove windsurf succeeds' ($windsurfRemove.Code -eq 0) $windsurfRemove.Text
Assert-True 'remove windsurf ran the launcher' ((Editor-Log 'windsurf') -like '*--uninstall-extension mkod.mkod*') (Editor-Log 'windsurf')
Assert-True 'remove windsurf removed the marker' (-not (Test-Path -LiteralPath (Join-Path $markers 'windsurf.installed')))

# 4. `list` now reports the extension for vscode and not for insiders.
$afterInstall = Invoke-Markk -Exe $appMarkk -Arguments @('editors', 'list', '--editors', 'vscode,insiders') -Env $envAll
Assert-True 'list after install succeeds' ($afterInstall.Code -eq 0) $afterInstall.Text
Assert-True 'list shows the installed extension' ($afterInstall.Text -like '*code.cmd, MKOD extension installed*') $afterInstall.Text
Assert-True 'list keeps insiders uninstalled' ($afterInstall.Text -like '*code-insiders.cmd, MKOD extension not installed*') $afterInstall.Text

# 5. A drop-in editor: `install --editors neovim` writes only the Neovim files.
$neovimInstall = Invoke-Markk -Exe $appMarkk -Arguments @('editors', 'install', '--editors', 'neovim') -Env $envAll
Assert-True 'install neovim succeeds' ($neovimInstall.Code -eq 0) $neovimInstall.Text
Assert-True 'install neovim reports the LSP configuration' ($neovimInstall.Text -like '*installed the MKOD LSP configuration*') $neovimInstall.Text
Assert-True 'install neovim reports the written file' ($neovimInstall.Text -like '*wrote *mkod.lua*') $neovimInstall.Text
foreach ($path in $dropIns.neovim) {
    Assert-True "install neovim wrote $path" (Test-Path -LiteralPath $path)
}
$neovimLsp = Read-Text $dropIns.neovim[0]
Assert-True 'neovim lsp.lua starts markk lsp' (($neovimLsp -like "*'markk'*") -and ($neovimLsp -like "*'lsp'*")) $neovimLsp
Assert-True 'install neovim left zed alone' (-not (Test-Path -LiteralPath $dropIns.zed[0]))
$neovimList = Invoke-Markk -Exe $appMarkk -Arguments @('editors', 'list', '--editors', 'neovim') -Env $envAll
Assert-True 'list shows the neovim LSP installed' ($neovimList.Text -like '*MKOD LSP installed*') $neovimList.Text
$neovimRemove = Invoke-Markk -Exe $appMarkk -Arguments @('editors', 'remove', '--editors', 'neovim') -Env $envAll
Assert-True 'remove neovim succeeds' ($neovimRemove.Code -eq 0) $neovimRemove.Text
Assert-True 'remove neovim reports the removal' ($neovimRemove.Text -like '*removed the MKOD LSP configuration*') $neovimRemove.Text
foreach ($path in $dropIns.neovim) {
    Assert-True "remove neovim removed $path" (-not (Test-Path -LiteralPath $path))
}
Assert-True 'remove neovim removed the empty lsp folder' (-not (Test-Path -LiteralPath (Join-Path $configRoots.neovim 'lsp')))
Assert-True 'remove neovim removed the empty ftdetect folder' (-not (Test-Path -LiteralPath (Join-Path $configRoots.neovim 'ftdetect')))
$neovimAfter = Invoke-Markk -Exe $appMarkk -Arguments @('editors', 'list', '--editors', 'neovim') -Env $envAll
Assert-True 'list shows the neovim LSP removed' ($neovimAfter.Text -like '*MKOD LSP not installed*') $neovimAfter.Text

# 6. Foreign settings are preserved: they are backed up as *.mkod-backup, the
#    MKOD part is merged next to them, and remove deletes only what MKOD wrote.
New-Item -ItemType Directory -Force -Path (Join-Path $configRoots.neovim 'lsp') | Out-Null
Set-Content -LiteralPath $dropIns.neovim[0] -Encoding ASCII -Value '-- my own mkod lua'
Set-Content -LiteralPath $dropIns.zed[0] -Encoding ASCII -Value '{"theme": "One Dark", "lsp": {"other": {"binary": {"path": "other-ls"}}}}'
Set-Content -LiteralPath $dropIns.helix[0] -Encoding ASCII -Value "[editor]`nline-number = `"relative`""
Set-Content -LiteralPath $dropIns.emacs[1] -Encoding ASCII -Value '(setq inhibit-startup-screen t)'
$foreign = Invoke-Markk -Exe $appMarkk -Arguments @('editors', 'install', '--editors', 'zed,helix,emacs,neovim') -Env $envAll
Assert-True 'install with foreign settings succeeds' ($foreign.Code -eq 0) $foreign.Text
foreach ($path in @($dropIns.zed[0], $dropIns.helix[0], $dropIns.emacs[1], $dropIns.neovim[0])) {
    Assert-True "backup of $path exists" (Test-Path -LiteralPath ($path + '.mkod-backup'))
    Assert-True "backup of $path is reported" ($foreign.Text -like ('*backup *' + $path + '.mkod-backup*')) $foreign.Text
}
$zedText = Read-Text $dropIns.zed[0]
Assert-True 'zed keeps the foreign theme' ($zedText -like '*One Dark*') $zedText
Assert-True 'zed keeps the foreign lsp entry' ($zedText -like '*other-ls*') $zedText
Assert-True 'zed merges the MKOD lsp entry' (($zedText -like '*"mkod"*') -and ($zedText -like '*"markk"*') -and ($zedText -like '*"lsp"*')) $zedText
$helixText = Read-Text $dropIns.helix[0]
Assert-True 'helix keeps the foreign table' (($helixText.Contains('[editor]')) -and ($helixText.Contains('line-number = "relative"'))) $helixText
Assert-True 'helix appends the MKOD block' (($helixText.Contains('>>> MKOD')) -and ($helixText.Contains('command = "markk"')) -and ($helixText.Contains('args = ["lsp"]'))) $helixText
$emacsInit = Read-Text $dropIns.emacs[1]
Assert-True 'emacs keeps the foreign init.el' ($emacsInit -like '*inhibit-startup-screen*') $emacsInit
Assert-True 'emacs appends the MKOD block' (($emacsInit -like '*>>> MKOD*') -and ($emacsInit -like '*mkod-lsp.el*')) $emacsInit
$emacsLsp = Read-Text $dropIns.emacs[0]
Assert-True 'emacs mkod-lsp.el starts markk lsp' (($emacsLsp -like '*"markk"*') -and ($emacsLsp -like '*"lsp"*')) $emacsLsp
$neovimText = Read-Text $dropIns.neovim[0]
Assert-True 'neovim replaces the foreign lsp/mkod.lua' (($neovimText -like "*'markk'*") -and ($neovimText -notlike '*my own mkod lua*')) $neovimText
Assert-True 'neovim backup holds the foreign file' ((Read-Text ($dropIns.neovim[0] + '.mkod-backup')) -like '*my own mkod lua*')
# A second install keeps the first backup (it is the pristine foreign file).
$again = Invoke-Markk -Exe $appMarkk -Arguments @('editors', 'install', '--editors', 'zed') -Env $envAll
Assert-True 'second zed install succeeds' ($again.Code -eq 0) $again.Text
$zedBackup = Read-Text ($dropIns.zed[0] + '.mkod-backup')
Assert-True 'zed backup is still the original' (($zedBackup -like '*One Dark*') -and ($zedBackup -notlike '*mkod*')) $zedBackup

$foreignRemove = Invoke-Markk -Exe $appMarkk -Arguments @('editors', 'remove', '--editors', 'zed,helix,emacs,neovim') -Env $envAll
Assert-True 'remove with foreign settings succeeds' ($foreignRemove.Code -eq 0) $foreignRemove.Text
$zedAfter = Read-Text $dropIns.zed[0]
Assert-True 'zed keeps the foreign settings after remove' (($zedAfter -like '*One Dark*') -and ($zedAfter -like '*other-ls*')) $zedAfter
Assert-True 'zed drops the MKOD entry' ($zedAfter -notlike '*mkod*') $zedAfter
Assert-True 'zed backup is gone' (-not (Test-Path -LiteralPath ($dropIns.zed[0] + '.mkod-backup')))
$helixAfter = Read-Text $dropIns.helix[0]
Assert-True 'helix keeps the foreign table after remove' (($helixAfter.Contains('[editor]')) -and ($helixAfter.Contains('line-number = "relative"'))) $helixAfter
Assert-True 'helix drops the MKOD block' ($helixAfter -notlike '*>>> MKOD*') $helixAfter
Assert-True 'helix backup is gone' (-not (Test-Path -LiteralPath ($dropIns.helix[0] + '.mkod-backup')))
$emacsAfter = Read-Text $dropIns.emacs[1]
Assert-True 'emacs keeps the foreign init.el after remove' ($emacsAfter -like '*inhibit-startup-screen*') $emacsAfter
Assert-True 'emacs drops the MKOD block' ($emacsAfter -notlike '*>>> MKOD*') $emacsAfter
Assert-True 'emacs mkod-lsp.el is gone' (-not (Test-Path -LiteralPath $dropIns.emacs[0]))
Assert-True 'emacs backup is gone' (-not (Test-Path -LiteralPath ($dropIns.emacs[1] + '.mkod-backup')))
Assert-True 'neovim foreign lsp/mkod.lua is restored' ((Read-Text $dropIns.neovim[0]) -like '*my own mkod lua*')
Assert-True 'neovim ftdetect is gone' (-not (Test-Path -LiteralPath $dropIns.neovim[1]))
Assert-True 'neovim backup is gone' (-not (Test-Path -LiteralPath ($dropIns.neovim[0] + '.mkod-backup')))

# 7. `install` with the default selection configures every detected editor;
#    `remove` takes all of it away again and leaves foreign files alone.
foreach ($path in @($dropIns.neovim[0], $dropIns.zed[0], $dropIns.helix[0], $dropIns.emacs[1])) {
    Remove-Item -LiteralPath $path -Force -ErrorAction SilentlyContinue
}
$foreignNote = Join-Path $configRoots.kate 'notes.txt'
Set-Content -LiteralPath $foreignNote -Encoding ASCII -Value 'keep me'
$installAll = Invoke-Markk -Exe $appMarkk -Arguments @('editors', 'install') -Env $envAll
Assert-True 'install all succeeds' ($installAll.Code -eq 0) $installAll.Text
Assert-True 'install all finds the package' ($installAll.Text -like "*package: *mkod-$mkodVersion.vsix*") $installAll.Text
foreach ($id in $vsixEditors) {
    Assert-True "install all installed $id" (Test-Path -LiteralPath (Join-Path $markers ($id + '.installed')))
    Assert-True "install all ran the $id launcher" ((Editor-Log $id) -like '*--install-extension*') (Editor-Log $id)
}
foreach ($id in $filesEditors) {
    foreach ($path in $dropIns[$id]) {
        Assert-True "install all wrote $id ($path)" (Test-Path -LiteralPath $path)
    }
}
$allList = Invoke-Markk -Exe $appMarkk -Arguments @('editors', 'list') -Env $envAll
Assert-True 'list shows every editor installed' (($allList.Text -notlike '*not installed*') -and ($allList.Text -like '*MKOD LSP installed*') -and ($allList.Text -like '*MKOD extension installed*')) $allList.Text
$removeAll = Invoke-Markk -Exe $appMarkk -Arguments @('editors', 'remove') -Env $envAll
Assert-True 'remove all succeeds' ($removeAll.Code -eq 0) $removeAll.Text
foreach ($id in $vsixEditors) {
    Assert-True "remove all removed $id" (-not (Test-Path -LiteralPath (Join-Path $markers ($id + '.installed'))))
}
foreach ($id in $filesEditors) {
    foreach ($path in $dropIns[$id]) {
        Assert-True "remove all removed $id ($path)" (-not (Test-Path -LiteralPath $path))
    }
}
Assert-True 'remove all kept the foreign file' ((Read-Text $foreignNote) -like '*keep me*')

# 8. A launcher that fails is reported and makes the command fail.
Set-Content -LiteralPath $failFiles['codium'] -Encoding ASCII -Value 'fail'
$failed = Invoke-Markk -Exe $appMarkk -Arguments @('editors', 'install', '--editors', 'codium', '--vsix', $appVsix) -Env $envAll
Assert-True 'a failing install exits non-zero' ($failed.Code -ne 0) $failed.Text
Assert-True 'a failing install is reported' ($failed.Text -like '*could not be installed (exit code 1)*') $failed.Text
Remove-Item -LiteralPath $failFiles['codium'] -Force

# 9. An installed extension folder left by an older version is removed first.
$staleDir = Join-Path $profile '.vscode\extensions\mkod.mkod-1.0.5'
New-Item -ItemType Directory -Force -Path $staleDir | Out-Null
Set-Content -LiteralPath (Join-Path $staleDir 'package.json') -Encoding ASCII -Value '{}'
$reinstall = Invoke-Markk -Exe $appMarkk -Arguments @('editors', 'install', '--editors', 'vscode', '--vsix', $appVsix) -Env $envAll
Assert-True 'reinstall succeeds' ($reinstall.Code -eq 0) $reinstall.Text
Assert-True 'reinstall removed the stale extension folder' (-not (Test-Path -LiteralPath $staleDir))

# 10. Usage errors: an unknown editor, an unknown action, a missing package and
#     a compiler installed without the editor files.
$badEditor = Invoke-Markk -Exe $appMarkk -Arguments @('editors', 'install', '--editors', 'notepad') -Env $envAll
Assert-True 'unknown editor fails' ($badEditor.Code -eq 2) $badEditor.Text
Assert-True 'unknown editor message' ($badEditor.Text -like "*unknown editor 'notepad'*") $badEditor.Text
$badAction = Invoke-Markk -Exe $appMarkk -Arguments @('editors', 'bogus') -Env $envAll
Assert-True 'unknown action fails' ($badAction.Code -eq 2) $badAction.Text
Assert-True 'unknown action message' ($badAction.Text -like "*unknown editors action 'bogus'*") $badAction.Text
$noPackage = Invoke-Markk -Exe $appMarkk -Arguments @('editors', 'install', '--editors', 'vscode', '--vsix', (Join-Path $base 'missing.vsix')) -Env $envAll
Assert-True 'missing package fails' ($noPackage.Code -eq 2) $noPackage.Text
Assert-True 'missing package message' ($noPackage.Text -like '*MK6010*') $noPackage.Text
$bareDir = Join-Path $base 'bare'
New-Item -ItemType Directory -Force -Path $bareDir | Out-Null
Copy-Item -LiteralPath $Markk -Destination (Join-Path $bareDir 'markk.exe')
$noFiles = Invoke-Markk -Exe (Join-Path $bareDir 'markk.exe') -Arguments @('editors', 'install', '--editors', 'neovim') -Env $envAll
Assert-True 'missing integration files fail' ($noFiles.Code -eq 2) $noFiles.Text
Assert-True 'missing integration files message' (($noFiles.Text -like '*MK6012*') -and ($noFiles.Text -like '*extensions\neovim*')) $noFiles.Text
Assert-True 'missing integration files wrote nothing' (-not (Test-Path -LiteralPath $dropIns.neovim[0]))

# 11. A machine without an editor: the default selection does nothing, naming
#     an editor that is not installed is an error.
$envNone = Fake-Env -NoEditors
$listNone = Invoke-Markk -Exe $appMarkk -Arguments @('editors', 'list') -Env $envNone
Assert-True 'list without editors succeeds' ($listNone.Code -eq 0) $listNone.Text
Assert-True 'list without editors says so' ($listNone.Text -like '*no supported editor was found*') $listNone.Text
$installNone = Invoke-Markk -Exe $appMarkk -Arguments @('editors', 'install') -Env $envNone
Assert-True 'install without editors succeeds' ($installNone.Code -eq 0) $installNone.Text
$named = Invoke-Markk -Exe $appMarkk -Arguments @('editors', 'install', '--editors', 'insiders', '--vsix', $appVsix) -Env $envNone
Assert-True 'a named editor that is missing fails' ($named.Code -eq 1) $named.Text
Assert-True 'a named editor that is missing is reported' ($named.Text -like '*MK6011*') $named.Text

# 12. `markk --help` documents the command and every editor.
$help = Invoke-Markk -Exe $appMarkk -Arguments @('--help') -Env $envAll
Assert-True 'help lists editors' ($help.Text -like '*editors <action>*') $help.Text
Assert-True 'help lists --editors' ($help.Text -like '*--editors <list>*') $help.Text
Assert-True 'help lists --vsix' ($help.Text -like '*--vsix <file>*') $help.Text
foreach ($name in @('vscode', 'windsurf', 'jetbrains', 'visualstudio', 'neovim', 'vim', 'sublime', 'notepadpp', 'kate', 'zed', 'helix', 'emacs')) {
    Assert-True "help names $name" ($help.Text -like ('*' + $name + '*')) $help.Text
}

# 13. Every editor has its drop-in folder in the repository and the drop-ins
#     start `markk lsp`.
foreach ($editor in $filesEditors) {
    $folder = Join-Path $repoRoot ('extensions\' + $editor)
    $files = @(Get-ChildItem -LiteralPath $folder -Recurse -File)
    Assert-True "repository extensions\$editor has files" ($files.Count -ge 1)
    $mentions = $false
    foreach ($file in $files) {
        if ($file.Extension -eq '.md') { continue }
        $text = Get-Content -LiteralPath $file.FullName -Raw
        if (($text -like '*markk*') -and ($text -like '*lsp*')) { $mentions = $true }
    }
    Assert-True "repository extensions\$editor starts markk lsp" $mentions
}
Assert-True 'repository extensions\windsurf has a README' (Test-Path -LiteralPath (Join-Path $repoRoot 'extensions\windsurf\README.md'))

# 14. The Visual Studio extension: the manifest version matches the MKOD
#     version, the project template is there and build_extensions.ps1 names the
#     package it stages into the payload.
$vsManifest = Join-Path $repoRoot 'extensions\visualstudio\MKOD.VisualStudio\source.extension.vsixmanifest'
Assert-True 'repository has the Visual Studio extension manifest' (Test-Path -LiteralPath $vsManifest)
if (Test-Path -LiteralPath $vsManifest) {
    $vsManifestText = Get-Content -LiteralPath $vsManifest -Raw
    Assert-True 'the Visual Studio manifest version matches MKOD' `
        ($vsManifestText -match ('Id="mkod\.visualstudio" Version="' + [regex]::Escape($mkodVersion) + '"')) $vsManifestText
    Assert-True 'the Visual Studio manifest ships the project template' `
        ($vsManifestText -match 'Microsoft\.VisualStudio\.ProjectTemplate') $vsManifestText
}
$vsTemplate = Join-Path $repoRoot 'extensions\visualstudio\templates\MKODProject\MKODProject.vstemplate'
Assert-True 'repository has the MKOD project template' (Test-Path -LiteralPath $vsTemplate)
$buildExtensions = Get-Content -LiteralPath (Join-Path $repoRoot 'extensions\build_extensions.ps1') -Raw
Assert-True 'build_extensions.ps1 names the Visual Studio VSIX' `
    ($buildExtensions -match 'mkod-visualstudio-" \+ \$vsixVersion \+ "\.vsix')

# 15. Visual Studio is VSIX-only (MKOD 1.0.6): the repository ships no
#     descriptor, `install` writes none, and a stale mkod-lsp.json of an earlier
#     build is deleted (with its empty folder) instead of being kept.
Assert-True 'repository extensions\visualstudio has no mkod-lsp.json' `
    (-not (Test-Path -LiteralPath (Join-Path $repoRoot 'extensions\visualstudio\mkod-lsp.json')))
$vsInstall = Invoke-Markk -Exe $appMarkk -Arguments @('editors', 'install', '--editors', 'visualstudio') -Env $envAll
Assert-True 'install visualstudio succeeds' ($vsInstall.Code -eq 0) $vsInstall.Text
Assert-True 'install visualstudio writes no descriptor' (-not (Test-Path -LiteralPath $vsDescriptor)) $vsInstall.Text
Assert-True 'install visualstudio says VSIX-only' ($vsInstall.Text -like '*VSIX-only*') $vsInstall.Text
Assert-True 'install visualstudio names the package' ($vsInstall.Text -like '*mkod-visualstudio-*') $vsInstall.Text
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $vsDescriptor) | Out-Null
Set-Content -LiteralPath $vsDescriptor -Encoding ASCII -Value '{"markk": true}'
$vsListStale = Invoke-Markk -Exe $appMarkk -Arguments @('editors', 'list', '--editors', 'visualstudio') -Env $envAll
Assert-True 'list visualstudio reports the obsolete descriptor' ($vsListStale.Text -like '*obsolete mkod-lsp.json found*') $vsListStale.Text
$vsClean = Invoke-Markk -Exe $appMarkk -Arguments @('editors', 'install', '--editors', 'visualstudio') -Env $envAll
Assert-True 'install visualstudio cleans up a stale descriptor' ($vsClean.Code -eq 0) $vsClean.Text
Assert-True 'install visualstudio removed the stale descriptor' (-not (Test-Path -LiteralPath $vsDescriptor)) $vsClean.Text
Assert-True 'install visualstudio reports the removal' ($vsClean.Text -like '*removed *mkod-lsp.json*') $vsClean.Text
Assert-True 'install visualstudio pruned the empty mkod-lsp folder' `
    (-not (Test-Path -LiteralPath (Join-Path $configRoots.visualstudio 'mkod-lsp')))
$vsListClean = Invoke-Markk -Exe $appMarkk -Arguments @('editors', 'list', '--editors', 'visualstudio') -Env $envAll
Assert-True 'list visualstudio is VSIX-only after the cleanup' ($vsListClean.Text -like '*VSIX package, no configuration files*') $vsListClean.Text
Assert-True 'list visualstudio has no obsolete descriptor after the cleanup' ($vsListClean.Text -notlike '*obsolete*') $vsListClean.Text
$vsRemove = Invoke-Markk -Exe $appMarkk -Arguments @('editors', 'remove', '--editors', 'visualstudio') -Env $envAll
Assert-True 'remove visualstudio succeeds' ($vsRemove.Code -eq 0) $vsRemove.Text
Assert-True 'remove visualstudio says VSIX-only' ($vsRemove.Text -like '*VSIX-only, no configuration file to remove*') $vsRemove.Text
Assert-True 'remove visualstudio wrote nothing' (-not (Test-Path -LiteralPath $vsDescriptor)) $vsRemove.Text

if ($script:failures.Count -gt 0) {
    foreach ($failure in $script:failures) { Write-Host "FAIL: $failure" }
    Write-Host "editors FAILED ($($script:failures.Count) of $($script:checks) checks)"
    exit 1
}
Write-Host "editors OK ($($script:checks) checks)"