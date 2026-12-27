'use strict';

const vscode = require('vscode');
const path = require('path');
const fs = require('fs');
const os = require('os');
const { execFile } = require('child_process');
const versioning = require('./versioning');
const features = require('./features');

let outputChannel;

function log(message) {
  const text = String(message);
  try {
    if (!outputChannel) {
      outputChannel = vscode.window.createOutputChannel('MKOD');
    }
    outputChannel.appendLine(text);
  } catch (error) {
    // Logging must never prevent command registration or activation.
    console.error('MKOD: ' + text);
  }
}

function showError(message) {
  const text = String(message);
  log(text);
  try {
    vscode.window.showErrorMessage('MKOD: ' + text);
  } catch (error) {
    // The command guard must not throw if the window API is unavailable.
  }
}

// Every registered command is wrapped so an unexpected exception is reported
// in the MKOD output channel instead of surfacing as "command not found" or an
// unhandled rejection. Registration itself happens at the start of activate().
function guardCommand(id, handler) {
  return (...args) =>
    Promise.resolve()
      .then(() => handler(...args))
      .catch((error) => {
        const message = error && error.message ? error.message : String(error);
        showError(id + ' failed: ' + message);
        return undefined;
      });
}

function settings() {
  return vscode.workspace.getConfiguration('mkod');
}

function configuredInstallRoot() {
  const configured = (settings().get('installRoot') || '').trim();
  if (configured.length > 0) return configured;
  if (process.env.MKOD_HOME && process.env.MKOD_HOME.trim().length > 0) {
    return process.env.MKOD_HOME.trim();
  }
  if (process.platform === 'win32' && process.env.LOCALAPPDATA) {
    return path.join(process.env.LOCALAPPDATA, 'mkod');
  }
  return '';
}

function configuredExecutablePath() {
  const value = (settings().get('executablePath') || '').trim();
  // The historical default was literally "mkod"; an empty value or that
  // default means "choose automatically".
  if (value.length === 0 || value.toLowerCase() === 'mkod') return '';
  return value;
}

function workspaceStartDir() {
  const folders = vscode.workspace.workspaceFolders;
  if (folders && folders.length > 0) return folders[0].uri.fsPath;
  return process.cwd();
}

// Decides how commands reach the compiler:
//   explicit path (mkod.executablePath) wins, then the version dispatcher
//   (bin\mkod.exe with --use <version>) and finally the markk.exe of the
//   selected version folder.
function resolveInvocation() {
  const explicitExecutable = configuredExecutablePath();
  if (explicitExecutable.length > 0) {
    return {
      executable: explicitExecutable,
      argsPrefix: [],
      display: explicitExecutable,
      version: '',
      source: 'executablePath',
      error: ''
    };
  }
  const root = configuredInstallRoot();
  const explicitVersion = (settings().get('version') || '').trim();
  const selection = versioning.selectVersion(root, explicitVersion, workspaceStartDir());
  const dispatcher = root ? path.join(root, 'bin', 'mkod.exe') : '';
  const hasDispatcher = dispatcher.length > 0 && fs.existsSync(dispatcher);

  if (selection.record) {
    if (root && hasDispatcher) {
      return {
        executable: dispatcher,
        argsPrefix: ['--use', selection.record.version],
        display: 'MKOD ' + selection.record.version,
        version: selection.record.version,
        source: selection.source,
        root,
        error: ''
      };
    }
    return {
      executable: selection.record.executable,
      argsPrefix: [],
      display: 'MKOD ' + selection.record.version,
      version: selection.record.version,
      source: selection.source,
      root,
      error: ''
    };
  }
  if (hasDispatcher) {
    // The dispatcher can still resolve MKOD_VERSION / MKOD installs even when
    // our directory scan found nothing unusual.
    return {
      executable: dispatcher,
      argsPrefix: [],
      display: 'MKOD',
      version: '',
      source: '',
      root,
      error: selection.error
    };
  }
  return {
    executable: 'mkod',
    argsPrefix: [],
    display: '',
    version: '',
    source: '',
    root,
    error: selection.error
  };
}

function statusText(invocation, hasVersions) {
  if (!invocation.display) {
    return hasVersions ? '$(error) MKOD: no version selected' : '$(error) MKOD: not found';
  }
  return '$(chip) ' + invocation.display;
}

// The integrated terminal may run cmd.exe, Windows PowerShell / pwsh or a
// POSIX shell (Git Bash, WSL). Each shell has its own quoting rules, and a
// quoted executable name such as "mkod" is a syntax error in PowerShell unless
// it is invoked through the call operator (&).
function shellKind() {
  if (process.platform !== 'win32') {
    return 'posix';
  }
  const shell = (vscode.env.shell || process.env.ComSpec || 'cmd.exe').toLowerCase();
  const base = path.basename(shell);
  if (base.indexOf('powershell') >= 0 || base.indexOf('pwsh') >= 0) {
    return 'powershell';
  }
  if (base === 'cmd.exe' || base === 'cmd') {
    return 'cmd';
  }
  return 'posix';
}

function quoteArgument(value, kind) {
  if (kind === 'powershell') {
    return "'" + value.replace(/'/g, "''") + "'";
  }
  if (kind === 'posix') {
    return "'" + value.replace(/'/g, "'\\''") + "'";
  }
  return '"' + value.replace(/"/g, '""') + '"';
}

function isPlainCommandName(executable) {
  return !/[\\/:]/.test(executable) && !/\s/.test(executable);
}

function buildCommandLine(executable, args) {
  const kind = shellKind();
  let command;
  if (isPlainCommandName(executable)) {
    // `mkod run ...` parses identically in cmd.exe, PowerShell and POSIX shells.
    command = executable;
  } else if (kind === 'powershell') {
    // PowerShell needs the call operator to run a quoted executable path.
    command = '& ' + quoteArgument(executable, kind);
  } else {
    command = quoteArgument(executable, kind);
  }
  for (const arg of args) {
    command += ' ' + quoteArgument(arg, kind);
  }
  return command;
}

function activeMkodDocument() {
  const editor = vscode.window.activeTextEditor;
  if (!editor) {
    vscode.window.showWarningMessage('Open a MKOD (.mkod) file first.');
    return undefined;
  }
  const document = editor.document;
  const isMkod =
    document.languageId === 'mkod' || document.uri.fsPath.toLowerCase().endsWith('.mkod');
  if (!isMkod) {
    vscode.window.showWarningMessage('The active editor is not a MKOD (.mkod) file.');
    return undefined;
  }
  return document;
}

function compilerUnavailableReason(invocation) {
  if (!invocation || !invocation.display) {
    return (invocation && invocation.error) || 'no MKOD compiler versions are installed';
  }
  const executable = invocation.executable || '';
  if (/[\\/]/.test(executable) && !fs.existsSync(executable)) {
    return 'compiler not found: ' + executable;
  }
  return '';
}

async function showCompilerMissing(reason) {
  const message =
    'MKOD compiler is not available: ' +
    reason +
    '. Install MKOD or choose an installed version.';
  const choice = await vscode.window.showWarningMessage(
    message,
    'How to install',
    'Select version'
  );
  if (choice === 'How to install') {
    await vscode.commands.executeCommand('mkod.installInstructions');
  } else if (choice === 'Select version') {
    await vscode.commands.executeCommand('mkod.selectVersion');
  }
}

async function saveDocument(document) {
  if (document && document.isDirty) {
    await document.save();
  }
}

function runInTerminal(command, cwd) {
  const options = { name: 'MKOD' };
  if (cwd) {
    options.cwd = cwd;
  }
  const terminal = vscode.window.createTerminal(options);
  terminal.show(true);
  terminal.sendText(command, true);
}

async function runDocument(document, subcommand) {
  if (!document) {
    return;
  }
  await saveDocument(document);
  const invocation = resolveInvocation();
  const unavailable = compilerUnavailableReason(invocation);
  if (unavailable) {
    await showCompilerMissing(unavailable);
    return;
  }
  const file = document.uri.fsPath;
  const args = invocation.argsPrefix.concat([subcommand]);
  // MKOD 1.0.3: `mkod.backend`, `mkod.link`, `mkod.subsystem` and
  // `mkod.includeDirs` apply to build and run (include folders also to check).
  if (subcommand === 'build' || subcommand === 'run') {
    args.push(...features.buildOptionArgs(settings(), { link: subcommand === 'build' }));
  } else {
    args.push(...features.buildOptionArgs(settings(), { link: false, backend: false }));
  }
  args.push(file);
  const command = buildCommandLine(invocation.executable, args);
  runInTerminal(command, path.dirname(file));
}

async function runFile(subcommand) {
  const document = activeMkodDocument();
  if (!document) {
    return;
  }
  await runDocument(document, subcommand);
}

function runMkodTool(invocation, args, cwd) {
  return new Promise((resolve, reject) => {
    const executable = invocation.executable;
    const fullArgs = invocation.argsPrefix.concat(args);
    const useShell = /\.(cmd|bat)$/i.test(executable) || !/[\\/]/.test(executable);
    execFile(
      executable,
      fullArgs,
      { cwd, windowsHide: true, shell: useShell, maxBuffer: 16 * 1024 * 1024 },
      (error, stdout, stderr) => {
        if (error) {
          const detail = (stderr || stdout || error.message || '').trim();
          reject(new Error(detail));
          return;
        }
        resolve((stdout || '').trim());
      }
    );
  });
}

function execDispatcherJson(root) {
  const shim = root ? path.join(root, 'bin', 'mkod.exe') : '';
  if (!shim || !fs.existsSync(shim)) return Promise.resolve(null);
  return new Promise((resolve) => {
    execFile(
      shim,
      ['versions', '--json'],
      {
        windowsHide: true,
        maxBuffer: 16 * 1024 * 1024,
        env: Object.assign({}, process.env, { MKOD_HOME: root })
      },
      (error, stdout) => {
        if (error) {
          resolve(null);
          return;
        }
        try {
          const data = JSON.parse(stdout);
          if (!data || !Array.isArray(data.versions)) {
            resolve(null);
            return;
          }
          const records = [];
          for (const item of data.versions) {
            const parsed = versioning.parseVersion(item.version);
            if (!parsed) continue;
            records.push({
              version: item.version,
              folder: item.folder || item.version,
              path: item.path || path.join(root, item.folder || item.version),
              executable:
                item.executable || path.join(item.path || root, item.folder || item.version, 'markk.exe'),
              parsed,
              mismatch: Boolean(item.mismatch)
            });
          }
          resolve(records);
        } catch (parseError) {
          resolve(null);
        }
      }
    );
  });
}

async function loadVersions(root) {
  if (!root) return [];
  const fromDispatcher = await execDispatcherJson(root);
  if (fromDispatcher) return fromDispatcher;
  return versioning.scanRoot(root);
}

function chooseSelection(root, versions) {
  const explicit = (settings().get('version') || '').trim();
  let request = '';
  let source = '';
  if (explicit.length > 0) {
    request = explicit;
    source = 'setting';
  } else {
    const fromFile = versioning.findVersionFile(workspaceStartDir());
    if (fromFile && fromFile.request.length > 0) {
      request = fromFile.request;
      source = 'file';
    } else {
      const configured = root ? versioning.readConfigDefault(root) : '';
      if (configured.length > 0) {
        request = configured;
        source = 'global';
      } else {
        request = 'latest';
        source = 'latest';
      }
    }
  }
  if (versions.length === 0) {
    return {
      root,
      versions,
      record: null,
      request,
      source,
      error: 'no MKOD compiler versions are installed'
    };
  }
  const resolved = versioning.findVersion(versions, request);
  return {
    root,
    versions,
    record: resolved.record,
    request,
    source,
    error: resolved.error
  };
}

function sourceLabel(source) {
  if (source === 'setting') return 'mkod.version';
  if (source === 'file') return '.mkod-version';
  if (source === 'global') return 'config.json';
  if (source === 'latest') return 'latest';
  return source || '';
}

function updateStatusBar(state) {
  if (!statusBar) return;
  if (!state.versions || state.versions.length === 0) {
    statusBar.text = '$(error) MKOD: not found';
    statusBar.tooltip = 'No MKOD compiler versions are installed.';
    statusBar.command = 'mkod.installInstructions';
    return;
  }
  if (!state.record) {
    statusBar.text = '$(error) MKOD: ' + (state.request || 'no version selected');
    statusBar.tooltip =
      'Selected version ' + state.request + ' is not installed.\n' + (state.error || '');
    statusBar.command = 'mkod.showVersions';
    return;
  }
  statusBar.text = '$(chip) MKOD ' + state.record.version;
  statusBar.tooltip =
    'MKOD ' +
    state.record.version +
    '\n' +
    state.record.path +
    '\nselected by ' +
    sourceLabel(state.source) +
    (state.error ? '\n' + state.error : '');
  statusBar.command = 'mkod.showVersions';
}

let statusBar;
let currentState = { root: '', versions: [], record: null, request: '', source: '', error: '' };
let lastMissingWarning = '';
let refreshToken = 0;
let rootWatcher;
let rootWatcherRoot = '';
let refreshTimer;
let languageClient;
let testRefresh = () => {};

// MKOD 1.0.3: the language client restarts when the selected compiler version
// (or the install root) changes, or when mkod.lsp.enabled is toggled.
function restartLanguageClient(reason) {
  if (!languageClient) return;
  try {
    log('lsp: restart (' + (reason || 'requested') + ')');
    languageClient.start();
  } catch (error) {
    log('cannot restart the MKOD language server: ' + (error && error.message ? error.message : error));
  }
}

async function refreshState() {
  const token = ++refreshToken;
  const root = configuredInstallRoot();
  try {
    const versions = await loadVersions(root);
    if (token !== refreshToken) return currentState;
    const state = chooseSelection(root, versions);
    currentState = state;
    updateStatusBar(state);
    configureRootWatcher(root);
    if (state.record) {
      lastMissingWarning = '';
    } else {
      void showMissingWarning(state).catch((error) => {
        log('cannot show missing-version warning: ' + (error && error.message ? error.message : error));
      });
    }
    return state;
  } catch (error) {
    const detail = error && error.message ? error.message : String(error);
    log('version scan failed: ' + detail);
    if (token !== refreshToken) return currentState;
    const state = {
      root,
      versions: [],
      record: null,
      request: '',
      source: '',
      error: 'version scan failed: ' + detail
    };
    currentState = state;
    try {
      updateStatusBar(state);
    } catch (statusError) {
      log('cannot update status bar: ' + statusError);
    }
    return state;
  }
}

function safeRefresh() {
  Promise.resolve()
    .then(() => refreshState())
    .catch((error) => {
      log('refresh failed: ' + (error && error.message ? error.message : error));
    });
}

function scheduleRefresh() {
  if (refreshTimer) clearTimeout(refreshTimer);
  refreshTimer = setTimeout(() => {
    refreshTimer = undefined;
    safeRefresh();
  }, 150);
}

function configureRootWatcher(root) {
  if (rootWatcher && rootWatcherRoot === root) return;
  if (rootWatcher) {
    rootWatcher.dispose();
    rootWatcher = undefined;
  }
  rootWatcherRoot = root;
  if (!root) return;
  try {
    rootWatcher = vscode.workspace.createFileSystemWatcher(new vscode.RelativePattern(root, '*'));
    rootWatcher.onDidCreate(scheduleRefresh);
    rootWatcher.onDidDelete(scheduleRefresh);
    rootWatcher.onDidChange(scheduleRefresh);
  } catch (error) {
    rootWatcher = undefined;
    log('install-root watcher initialization failed: ' + (error && error.message ? error.message : error));
  }
}
async function showMissingWarning(state) {
  if (!state.error || state.source === 'latest') return;

  const key = String(state.request) + '|' + String(state.root);
  if (lastMissingWarning === key) return;
  lastMissingWarning = key;
  const message =
    'MKOD version ' +
    (state.request || '') +
    ' is not installed' +
    (state.root ? ' in ' + state.root : '') +
    '. Installed: ' +
    (state.versions.length > 0
      ? state.versions.map((record) => record.version).join(', ')
      : 'none') +
    '.';
  const choice = await vscode.window.showWarningMessage(
    message,
    'Select another version',
    'How to install'
  );
  if (choice === 'Select another version') {
    await vscode.commands.executeCommand('mkod.selectVersion');
  } else if (choice === 'How to install') {
    await vscode.commands.executeCommand('mkod.installInstructions');
  }
}

function validateProjectName(value) {
  if (!value || value.trim().length === 0) {
    return 'Enter a project name.';
  }
  if (!/^[A-Za-z_][A-Za-z0-9_.-]*$/.test(value)) {
    return 'Use letters, digits, underscore, dash or dot (start with a letter or underscore).';
  }
  return undefined;
}

async function pickProjectParent() {
  const folders = vscode.workspace.workspaceFolders;
  if (folders && folders.length > 0) {
    return folders[0].uri.fsPath;
  }
  const picked = await vscode.window.showOpenDialog({
    canSelectFiles: false,
    canSelectFolders: true,
    canSelectMany: false,
    openLabel: 'Create project here'
  });
  if (!picked || picked.length === 0) {
    return undefined;
  }
  return picked[0].fsPath;
}

async function newProject(resourceUri) {
  let parent;
  if (resourceUri && resourceUri.fsPath) {
    try {
      parent = fs.statSync(resourceUri.fsPath).isDirectory()
        ? resourceUri.fsPath
        : path.dirname(resourceUri.fsPath);
    } catch (error) {
      parent = undefined;
    }
  }
  if (!parent) {
    parent = await pickProjectParent();
  }
  if (!parent) {
    return;
  }
  const name = await vscode.window.showInputBox({
    prompt: 'New MKOD project name',
    placeHolder: 'hello',
    validateInput: validateProjectName
  });
  if (!name) {
    return;
  }
  const projectDir = path.join(parent, name);
  if (fs.existsSync(projectDir)) {
    vscode.window.showErrorMessage(
      "A folder named '" + name + "' already exists in " + parent + '.'
    );
    return;
  }
  const invocation = resolveInvocation();
  const unavailable = compilerUnavailableReason(invocation);
  if (unavailable) {
    await showCompilerMissing(unavailable);
    return;
  }
  try {
    await vscode.window.withProgress(
      {
        location: vscode.ProgressLocation.Notification,
        title: 'Creating MKOD project ' + name + '...'
      },
      () => runMkodTool(invocation, ['new', name], parent)
    );
  } catch (error) {
    vscode.window.showErrorMessage('MKOD: cannot create the project: ' + error.message);
    return;
  }
  const mainFile = path.join(projectDir, 'src', 'main.mkod');
  let document;
  if (fs.existsSync(mainFile)) {
    document = await vscode.workspace.openTextDocument(vscode.Uri.file(mainFile));
    await vscode.window.showTextDocument(document);
  }
  await refreshState();
  const choice = await vscode.window.showInformationMessage(
    "MKOD project '" + name + "' created in " + projectDir + '.',
    'Build and Run',
    'Open Folder'
  );
  if (choice === 'Build and Run') {
    if (!document) {
      document = await vscode.workspace.openTextDocument(vscode.Uri.file(mainFile));
      await vscode.window.showTextDocument(document);
    }
    await runDocument(document, 'run');
  } else if (choice === 'Open Folder') {
    await vscode.commands.executeCommand('vscode.openFolder', vscode.Uri.file(projectDir), {
      forceNewWindow: false
    });
  }
}


function workspaceVersionFile() {
  const folders = vscode.workspace.workspaceFolders;
  if (!folders || folders.length === 0) return null;
  for (const folder of folders) {
    const file = path.join(folder.uri.fsPath, '.mkod-version');
    if (fs.existsSync(file)) {
      try {
        const lines = fs.readFileSync(file, 'utf8').replace(/^\uFEFF/, '').split(/\r?\n/);
        for (const raw of lines) {
          const line = raw.trim();
          if (line.length === 0 || line.startsWith('#')) continue;
          return { request: line, file };
        }
      } catch (error) {
        // ignore
      }
      return { request: '', file };
    }
  }
  return null;
}

function describeVersionItem(record, state) {
  const selected = state.record && state.record.version === record.version;
  let description = record.path;
  const tags = [];
  if (selected) tags.push('current: ' + sourceLabel(state.source));
  if (state.root && versioning.readConfigDefault(state.root) === record.version) {
    tags.push('default');
  }
  const pinned = workspaceVersionFile();
  if (pinned && pinned.request === record.version) tags.push('workspace');
  if (tags.length > 0) description += '  [' + tags.join(', ') + ']';
  return {
    label: record.version + (selected ? '  $(check)' : ''),
    description,
    detail: record.mismatch
      ? 'Folder name differs from VERSION.txt'
      : 'markk.exe: ' + record.executable,
    record
  };
}

function openInstallInstructions() {
  const root = configuredInstallRoot() || '%LOCALAPPDATA%\\mkod';
  const text = [
    '# How to install MKOD',
    '',
    '1. Run `MKOD-<version>-Setup.exe` (for example `MKOD-1.0.1-Setup.exe`).',
    '2. The version is installed into `' + root + '\\<version>` and the dispatcher into `' + root + '\\bin`.',
    '3. Check with `mkod versions` in a new terminal.',
    '',
    'If MKOD is installed in another folder, set `mkod.installRoot` (or the `MKOD_HOME`',
    'environment variable) to that folder.',
    ''
  ].join('\n');
  const document = vscode.workspace.openTextDocument({ language: 'markdown', content: text });
  return document.then((doc) => vscode.window.showTextDocument(doc, { preview: true }));
}


async function chooseScopeFor(record, state) {
  const scope = await vscode.window.showQuickPick(
    [
      {
        label: 'For this project',
        description: 'Write .mkod-version in the workspace root',
        value: 'workspace'
      },
      { label: 'Globally', description: 'Run mkod use', value: 'global' }
    ],
    { placeHolder: 'Apply MKOD ' + record.version + ' to' }
  );
  if (!scope) return;

  if (scope.value === 'workspace') {
    const folders = vscode.workspace.workspaceFolders;
    if (!folders || folders.length === 0) {
      vscode.window.showWarningMessage('Open a workspace folder first to pin a version.');
      return;
    }
    versioning.writeVersionFile(folders[0].uri.fsPath, record.version);
    await settings().update(
      'version',
      record.version,
      vscode.ConfigurationTarget.Workspace
    );
    await refreshState();
    vscode.window.showInformationMessage('MKOD ' + record.version + ' pinned in .mkod-version.');
    return;
  }

  const root = state.root;
  const shim = root ? path.join(root, 'bin', 'mkod.exe') : '';
  if (!shim || !fs.existsSync(shim)) {
    vscode.window.showErrorMessage(
      'MKOD: the dispatcher ' + (shim || 'mkod.exe') + ' was not found; cannot change the global version.'
    );
    return;
  }
  try {
    await new Promise((resolve, reject) => {
      execFile(
        shim,
        ['use', record.version],
        { windowsHide: true, env: Object.assign({}, process.env, { MKOD_HOME: root }) },
        (error, stdout, stderr) => {
          if (error) reject(new Error((stderr || error.message || '').trim()));
          else resolve(stdout);
        }
      );
    });
  } catch (error) {
    vscode.window.showErrorMessage('MKOD: cannot set the global version: ' + error.message);
    return;
  }
  const config = settings();
  if (config.inspect('version').workspaceValue) {
    await config.update('version', undefined, vscode.ConfigurationTarget.Workspace);
  }
  await refreshState();
  vscode.window.showInformationMessage('Global MKOD version set to ' + record.version + '.');
}

async function selectVersion() {
  const state = await refreshState();
  if (state.versions.length === 0) {
    await openInstallInstructions();
    return;
  }
  const items = state.versions.map((record) => describeVersionItem(record, state));
  const selected = await vscode.window.showQuickPick(items, {
    placeHolder: 'Select the MKOD version for this workspace',
    matchOnDescription: true
  });
  if (!selected || !selected.record) return;
  await chooseScopeFor(selected.record, state);
}


async function showVersions() {
  const state = await refreshState();
  if (state.versions.length === 0) {
    await openInstallInstructions();
    return;
  }
  const items = state.versions.map((record) => describeVersionItem(record, state));
  items.push(
    { label: '$(refresh) Refresh list', action: 'refresh' },
    { label: '$(folder) Set install folder...', action: 'root' },
    { label: '$(clear-all) Reset selection', action: 'reset' },
    { label: '$(info) How to install...', action: 'install' }
  );
  const selected = await vscode.window.showQuickPick(items, {
    placeHolder: 'MKOD versions (current: ' + (state.record ? state.record.version : 'none') + ')'
  });
  if (!selected) return;
  if (!selected.action) {
    await chooseScopeFor(selected.record, state);
    return;
  }
  if (selected.action === 'refresh') {
    await refreshState();
    return;
  }
  if (selected.action === 'install') {
    await openInstallInstructions();
    return;
  }
  if (selected.action === 'root') {
    const picked = await vscode.window.showOpenDialog({
      canSelectFiles: false,
      canSelectFolders: true,
      canSelectMany: false,
      openLabel: 'Use this MKOD install folder'
    });
    if (!picked || picked.length === 0) return;
    await settings().update(
      'installRoot',
      picked[0].fsPath,
      vscode.ConfigurationTarget.Global
    );
    await refreshState();
    return;
  }
  if (selected.action === 'reset') {
    const folders = vscode.workspace.workspaceFolders;
    if (folders && folders.length > 0) {
      const file = path.join(folders[0].uri.fsPath, '.mkod-version');
      if (fs.existsSync(file)) {
        fs.unlinkSync(file);
      }
    }
    const config = settings();
    if (config.inspect('version').workspaceValue !== undefined) {
      await config.update('version', undefined, vscode.ConfigurationTarget.Workspace);
    }
    if (config.inspect('version').globalValue !== undefined) {
      await config.update('version', undefined, vscode.ConfigurationTarget.Global);
    }
    await refreshState();
    vscode.window.showInformationMessage(
      'MKOD selection reset (automatic selection is active).'
    );
  }
}


// ---------------------------------------------------------------------------
// MKOD 1.0.2: VS Code tasks (`type: "mkod"`) for build, run, check and test.
// build/run/check pass `--diagnostics-format colon`, so the `$mkod` problem
// matcher in package.json turns compiler diagnostics into Problems entries
// (file, line, column, severity, MK#### code). `test` runs `markk test` on the
// test folder.
// ---------------------------------------------------------------------------
const MKOD_TASKS = [
  { command: 'build', label: 'MKOD: Build' },
  { command: 'run', label: 'MKOD: Run' },
  { command: 'check', label: 'MKOD: Check' },
  { command: 'test', label: 'MKOD: Test' }
];

function mkodTaskCommandLine(task) {
  const definition = task.definition || {};
  const command = MKOD_TASKS.some((item) => item.command === definition.command)
    ? definition.command
    : 'check';
  const file = definition.file || '';
  const invocation = resolveInvocation();
  const unavailable = compilerUnavailableReason(invocation);
  if (unavailable) {
    return { command: 'echo MKOD compiler is not available: ' + unavailable, unavailable };
  }
  const args = invocation.argsPrefix.concat([command]);
  if (command !== 'test') {
    args.push('--diagnostics-format', 'colon');
  }
  if (command === 'build' || command === 'run') {
    args.push(...features.buildOptionArgs(settings(), { link: command === 'build' }));
  } else if (command === 'check') {
    args.push(...features.buildOptionArgs(settings(), { link: false, backend: false }));
  }
  if (file) {
    args.push(file);
  }
  const line = buildCommandLine(invocation.executable, args);
  return { command: line, unavailable: '' };
}

function registerTaskProvider(context) {
  if (!vscode.tasks || typeof vscode.tasks.registerTaskProvider !== 'function') {
    return;
  }
  const provider = {
    provideTasks() {
      const scope = vscode.workspace.workspaceFolders && vscode.workspace.workspaceFolders[0];
      const folder = scope ? scope.uri.fsPath : (vscode.workspace.rootPath || '');
      const active = vscode.window.activeTextEditor;
      const file = active && active.document && active.document.uri
        ? active.document.uri.fsPath
        : '';
      const tasks = [];
      for (const item of MKOD_TASKS) {
        const task = new vscode.Task(
          { type: 'mkod', command: item.command },
          scope || vscode.TaskScope.Workspace,
          item.label,
          'mkod',
          new vscode.ShellExecution(
            mkodTaskCommandLine({ definition: { command: item.command, file } }).command,
            { cwd: folder || undefined }
          ),
          ['$mkod', '$mkod-panic']
        );
        tasks.push(task);
      }
      return tasks;
    },
    resolveTask(task) {
      const line = mkodTaskCommandLine(task);
      task.execution = new vscode.ShellExecution(line.command, {
        cwd: task.scope && task.scope.uri ? task.scope.uri.fsPath : undefined
      });
      task.problemMatchers = ['$mkod', '$mkod-panic'];
      return task;
    }
  };
  try {
    const disposable = vscode.tasks.registerTaskProvider('mkod', provider);
    if (context && context.subscriptions) {
      context.subscriptions.push(disposable);
    }
  } catch (error) {
    log('cannot register the MKOD task provider: ' + (error && error.message ? error.message : error));
  }
}

// MKOD 1.0.2: Test Explorer integration. Every `.mkod` file below the
// workspace `tests` folder becomes a test item; running it calls
// `markk test <file>` with the cache and the report in a temporary folder so
// the workspace is never polluted by build outputs.
function mkodTestCommandLine(file) {
  const invocation = resolveInvocation();
  const unavailable = compilerUnavailableReason(invocation);
  if (unavailable) return { command: '', unavailable };
  const tempRoot = path.join(os.tmpdir(), 'mkod-test-explorer');
  const cacheDir = path.join(tempRoot, 'cache');
  const reportDir = path.join(tempRoot, 'report');
  const reportFile = path.join(reportDir, path.basename(file).replace(/\.mkod$/i, '') + '.md');
  const args = invocation.argsPrefix.concat([
    'test',
    file,
    '--cache-dir',
    cacheDir,
    '--report',
    reportFile
  ]);
  return { command: buildCommandLine(invocation.executable, args), unavailable: '', reportFile };
}

function discoverMkodTests(root) {
  const found = [];
  const testsDir = path.join(root, 'tests');
  const start = fs.existsSync(testsDir) ? testsDir : root;
  const walk = (directory, depth) => {
    if (depth > 8) return;
    let entries = [];
    try {
      entries = fs.readdirSync(directory, { withFileTypes: true });
    } catch (error) {
      return;
    }
    for (const entry of entries) {
      if (entry.name === 'node_modules' || entry.name === '.git' || entry.name === 'build' ||
          entry.name === 'dist' || entry.name === '.mkod-cache' || entry.name === 'fixtures') {
        continue;
      }
      const full = path.join(directory, entry.name);
      if (entry.isDirectory()) {
        walk(full, depth + 1);
      } else if (entry.isFile() && /\.mkod$/i.test(entry.name)) {
        found.push(full);
      }
    }
  };
  walk(start, 0);
  return found.sort();
}

function registerTestController(context) {
  if (!vscode.tests || typeof vscode.tests.createTestController !== 'function') {
    return;
  }
  let controller;
  try {
    controller = vscode.tests.createTestController('mkod', 'MKOD');
  } catch (error) {
    log('cannot create the MKOD test controller: ' + (error && error.message ? error.message : error));
    return;
  }
  if (context && context.subscriptions) {
    context.subscriptions.push(controller);
  }
  const refresh = () => {
    if (!controller || !controller.items) return;
    controller.items.replace([]);
    const folders = vscode.workspace.workspaceFolders || [];
    for (const folder of folders) {
      const root = folder.uri.fsPath;
      const suite = controller.createTestItem(root, path.basename(root) || root, folder.uri);
      suite.canResolveChildren = false;
      for (const file of discoverMkodTests(root)) {
        const item = controller.createTestItem(file, path.relative(root, file).replace(/\\/g, '/'),
          vscode.Uri.file(file));
        item.canResolveChildren = false;
        suite.children.add(item);
      }
      controller.items.add(suite);
    }
  };
  controller.resolveHandler = () => {
    try {
      refresh();
    } catch (error) {
      log('MKOD test discovery failed: ' + (error && error.message ? error.message : error));
    }
  };
  // MKOD 1.0.3: `.mkod` files created or deleted in the workspace refresh the
  // explorer through this hook.
  testRefresh = () => {
    try {
      refresh();
    } catch (error) {
      log('MKOD test discovery failed: ' + (error && error.message ? error.message : error));
    }
  };
  // MKOD 1.0.3: a failed test links to the first `file.mkod:line:col` in the
  // output (or to the `File:` / `Line:` / `Column:` block of a diagnostic).
  const failureMessage = (text) => {
    const message = new vscode.TestMessage(text);
    try {
      let file = '';
      let lineNumber = 1;
      let column = 1;
      const colon = /([^\s:'"]+\.mkod):(\d+)(?::(\d+))?/.exec(text);
      if (colon) {
        file = colon[1];
        lineNumber = parseInt(colon[2], 10) || 1;
        column = colon[3] ? parseInt(colon[3], 10) || 1 : 1;
      } else {
        const fileMatch = /File:\s*(.+\.mkod)/.exec(text);
        if (fileMatch) {
          file = fileMatch[1].trim();
          const lineMatch = /Line:\s*(\d+)/.exec(text);
          const columnMatch = /Column:\s*(\d+)/.exec(text);
          lineNumber = lineMatch ? parseInt(lineMatch[1], 10) || 1 : 1;
          column = columnMatch ? parseInt(columnMatch[1], 10) || 1 : 1;
        }
      }
      if (file && typeof vscode.Location === 'function' && vscode.Uri &&
          typeof vscode.Uri.file === 'function' && typeof vscode.Position === 'function') {
        message.location = new vscode.Location(
          vscode.Uri.file(file),
          new vscode.Position(Math.max(0, lineNumber - 1), Math.max(0, column - 1))
        );
      }
    } catch (error) {
      // keep the plain message
    }
    return message;
  };
  const runItem = async (request, item) => {
    const run = controller.createTestRun(request);
    const targets = [];
    const collect = (node) => {
      if (!node) return;
      if (node.children && node.children.size > 0) {
        for (const child of node.children) collect(child);
      } else if (node.uri && node.uri.fsPath) {
        targets.push(node);
      }
    };
    collect(item);
    try {
      for (const target of targets) {
        run.started(target);
        const line = mkodTestCommandLine(target.uri.fsPath);
        if (line.unavailable) {
          run.failed(target, new vscode.TestMessage('MKOD compiler is not available: ' + line.unavailable));
          continue;
        }
        try {
          await new Promise((resolve, reject) => {
            execFile(
              'cmd.exe',
              ['/d', '/s', '/c', line.command],
              { cwd: path.dirname(target.uri.fsPath), windowsHide: true, maxBuffer: 16 * 1024 * 1024 },
              (error, stdout, stderr) => {
                if (error) {
                  const failure = new Error((stderr || stdout || error.message || '').trim());
                  failure.exitCode = error.code;
                  reject(failure);
                } else {
                  resolve(stdout);
                }
              }
            );
          });
          run.passed(target);
        } catch (error) {
          const text = error && error.message ? error.message : String(error);
          // MKOD 1.0.3: exit code 77 is a skipped test (see scripts/parity.ps1).
          if (error && error.exitCode === 77 && typeof run.skipped === 'function') {
            run.skipped(target);
          } else {
            run.failed(target, failureMessage(text));
          }
        }
      }
    } finally {
      run.end();
    }
  };
  controller.createRunProfile('Run', vscode.TestRunProfileKind.Run, runItem, true);
}

// MKOD 1.0.3: settings and helpers for the new features.
function lspEnabled() {
  const value = settings().get('lsp.enabled');
  return value !== false && String(value).toLowerCase() !== 'false';
}

function formatOnSaveEnabled() {
  const value = settings().get('formatOnSave');
  return value === true || String(value).toLowerCase() === 'true';
}

// MKOD 1.0.5 stage 6: `mkod.strict` turns the ownership / borrow checks
// (MK3060-MK3062) on in the language server and in `markk check`.
function strictEnabled() {
  const value = settings().get('strict');
  return value === true || String(value).toLowerCase() === 'true';
}

// MKOD 1.0.3: quick fix for MK3003 - which standard module declares `symbol`?
function findStdModule(symbol) {
  if (!symbol) return '';
  const cache = findStdModule.cache || (findStdModule.cache = new Map());
  if (cache.has(symbol)) return cache.get(symbol);
  let found = '';
  try {
    const invocation = resolveInvocation();
    const root = invocation.root || configuredInstallRoot();
    const version = invocation.version || '';
    const candidates = [];
    if (root && version) candidates.push(path.join(root, version, 'std'));
    if (root) candidates.push(path.join(root, 'std'));
    if (process.env.MKOD_STD) candidates.push(process.env.MKOD_STD);
    const needle = 'fn ' + symbol + '(';
    for (const directory of candidates) {
      if (!fs.existsSync(directory)) continue;
      for (const entry of fs.readdirSync(directory)) {
        if (!/\.mkod$/i.test(entry)) continue;
        let text = '';
        try {
          text = fs.readFileSync(path.join(directory, entry), 'utf8');
        } catch (error) {
          continue;
        }
        if (text.indexOf(needle) >= 0) {
          found = entry.replace(/\.mkod$/i, '');
          break;
        }
      }
      if (found) break;
    }
  } catch (error) {
    log('std module lookup failed: ' + (error && error.message ? error.message : error));
  }
  cache.set(symbol, found);
  return found;
}

function compareVersions(left, right) {
  const a = String(left || '').split('.').map((part) => parseInt(part, 10) || 0);
  const b = String(right || '').split('.').map((part) => parseInt(part, 10) || 0);
  for (let i = 0; i < Math.max(a.length, b.length); i += 1) {
    const diff = (a[i] || 0) - (b[i] || 0);
    if (diff !== 0) return diff;
  }
  return 0;
}

// MKOD 1.0.3: `markk doctor` into the MKOD output channel.
async function runDoctor() {
  const invocation = resolveInvocation();
  const unavailable = compilerUnavailableReason(invocation);
  if (unavailable) {
    await showCompilerMissing(unavailable);
    return;
  }
  log('doctor: ' + invocation.display);
  try {
    const output = await runMkodTool(invocation, ['doctor'], workspaceStartDir());
    for (const line of String(output).split(/\r?\n/)) {
      log(line);
    }
    try {
      if (outputChannel && typeof outputChannel.show === 'function') outputChannel.show(true);
      vscode.window.showInformationMessage('MKOD doctor finished; see the MKOD output channel.');
    } catch (error) {
      // ignore UI errors in tests
    }
  } catch (error) {
    const detail = error && error.message ? error.message : String(error);
    log('doctor failed: ' + detail);
    try {
      vscode.window.showWarningMessage('MKOD doctor failed: ' + detail);
    } catch (uiError) {
      // ignore UI errors in tests
    }
  }
}

// MKOD 1.0.3: run one test file from a CodeLens.
async function runTestFile(resourceUri) {
  let file = '';
  if (resourceUri && resourceUri.fsPath) {
    file = resourceUri.fsPath;
  } else {
    const document = activeMkodDocument();
    if (!document) return;
    file = document.uri.fsPath;
  }
  const invocation = resolveInvocation();
  const unavailable = compilerUnavailableReason(invocation);
  if (unavailable) {
    await showCompilerMissing(unavailable);
    return;
  }
  const args = invocation.argsPrefix.concat(['test', file]);
  runInTerminal(buildCommandLine(invocation.executable, args), path.dirname(file));
}

// MKOD 1.0.3: `mkod.formatOnSave` runs `markk fmt` on the saved file.
async function formatDocumentOnSave(document) {
  if (!formatOnSaveEnabled() || !features.isMkodDocument(document)) return;
  const invocation = resolveInvocation();
  if (compilerUnavailableReason(invocation)) return;
  try {
    await runMkodTool(invocation, ['fmt', document.uri.fsPath], path.dirname(document.uri.fsPath));
  } catch (error) {
    log('format on save failed: ' + (error && error.message ? error.message : error));
  }
}

function registerCommands(context) {
  const registrations = [
    () => vscode.commands.registerCommand('mkod.buildFile', guardCommand('mkod.buildFile', () => runFile('build'))),
    () => vscode.commands.registerCommand('mkod.runFile', guardCommand('mkod.runFile', () => runFile('run'))),
    () => vscode.commands.registerCommand('mkod.checkFile', guardCommand('mkod.checkFile', () => runFile('check'))),
    () => vscode.commands.registerCommand('mkod.newProject', guardCommand('mkod.newProject', (resourceUri) => newProject(resourceUri))),
    () => vscode.commands.registerCommand('mkod.selectVersion', guardCommand('mkod.selectVersion', () => selectVersion())),
    () => vscode.commands.registerCommand('mkod.showVersions', guardCommand('mkod.showVersions', () => showVersions())),
    () => vscode.commands.registerCommand('mkod.installInstructions', guardCommand('mkod.installInstructions', () => openInstallInstructions())),
    () => vscode.commands.registerCommand('mkod.testFile', guardCommand('mkod.testFile', (resourceUri) => runTestFile(resourceUri))),
    () => vscode.commands.registerCommand('mkod.runDoctor', guardCommand('mkod.runDoctor', () => runDoctor())),
    () => vscode.commands.registerCommand('mkod.restartLanguageServer', guardCommand('mkod.restartLanguageServer', () => restartLanguageClient('command')))
  ];
  for (const register of registrations) {
    try {
      const disposable = register();
      if (context && context.subscriptions) {
        context.subscriptions.push(disposable);
      }
    } catch (error) {
      log('cannot register command: ' + (error && error.message ? error.message : error));
    }
  }
}

function activate(context) {
  // Register every command first. Scanning versions, creating the status bar
  // and installing watchers must never prevent commands from existing.
  registerCommands(context);
  registerTaskProvider(context);
  registerTestController(context);

  // MKOD 1.0.3: CodeLens, quick fixes, terminal links, the language client and
  // the Test Explorer watcher. Each registration is guarded on its own.
  try {
    features.registerCodeLens(context, { log });
  } catch (error) {
    log('CodeLens registration failed: ' + (error && error.message ? error.message : error));
  }
  try {
    features.registerCodeActions(context, { log, findStdModule });
  } catch (error) {
    log('quick fix registration failed: ' + (error && error.message ? error.message : error));
  }
  try {
    features.registerTerminalLinks(context, { log });
  } catch (error) {
    log('terminal link registration failed: ' + (error && error.message ? error.message : error));
  }
  try {
    features.registerTestWatchers(context, {
      log,
      workspaceStartDir,
      refresh: () => {
        try {
          testRefresh();
        } catch (error) {
          log('test explorer refresh failed: ' + (error && error.message ? error.message : error));
        }
      }
    });
  } catch (error) {
    log('test explorer watcher registration failed: ' + (error && error.message ? error.message : error));
  }
  try {
    languageClient = features.registerLanguageClient(context, {
      log,
      lspEnabled,
      strictEnabled,
      resolveInvocation,
      compilerUnavailableReason,
      workspaceStartDir
    });
    languageClient.start();
  } catch (error) {
    log('language client start failed: ' + (error && error.message ? error.message : error));
  }
  try {
    if (vscode.workspace.onDidSaveTextDocument) {
      const saveListener = vscode.workspace.onDidSaveTextDocument((document) => {
        void formatDocumentOnSave(document).catch((error) => {
          log('format on save failed: ' + (error && error.message ? error.message : error));
        });
      });
      if (context && context.subscriptions) context.subscriptions.push(saveListener);
    }
  } catch (error) {
    log('format on save listener failed: ' + (error && error.message ? error.message : error));
  }

  try {
    statusBar = vscode.window.createStatusBarItem(vscode.StatusBarAlignment.Right, 100);
    statusBar.command = 'mkod.showVersions';
    statusBar.text = '$(sync~spin) MKOD';
    statusBar.tooltip = 'MKOD compiler version';
    statusBar.show();
    if (context && context.subscriptions) {
      context.subscriptions.push(statusBar);
    }
  } catch (error) {
    statusBar = undefined;
    log('status bar initialization failed: ' + (error && error.message ? error.message : error));
  }

  // Any change of selection inputs updates the status bar without a restart.
  try {
    const versionFileWatcher = vscode.workspace.createFileSystemWatcher(
      new vscode.RelativePattern(workspaceStartDir(), '.mkod-version')
    );
    versionFileWatcher.onDidCreate(scheduleRefresh);
    versionFileWatcher.onDidChange(scheduleRefresh);
    versionFileWatcher.onDidDelete(scheduleRefresh);
    if (context && context.subscriptions) {
      context.subscriptions.push(versionFileWatcher);
    }
  } catch (error) {
    log('workspace version watcher initialization failed: ' + (error && error.message ? error.message : error));
  }

  try {
    const workspaceListeners = [
      vscode.workspace.onDidChangeWorkspaceFolders(() => {
        scheduleRefresh();
      }),
      vscode.workspace.onDidChangeConfiguration((event) => {
        if (
          event.affectsConfiguration('mkod.version') ||
          event.affectsConfiguration('mkod.installRoot') ||
          event.affectsConfiguration('mkod.executablePath')
        ) {
          scheduleRefresh();
          restartLanguageClient('version settings changed');
        }
        if (event.affectsConfiguration('mkod.lsp.enabled')) {
          restartLanguageClient('mkod.lsp.enabled changed');
        }
        // MKOD 1.0.5 stage 6: no restart needed, the server re-publishes the
        // diagnostics of every open buffer with the ownership checks on or off.
        if (event.affectsConfiguration('mkod.strict') && languageClient &&
            typeof languageClient.setStrict === 'function') {
          languageClient.setStrict(strictEnabled());
        }
      })
    ];
    if (context && context.subscriptions) {
      for (const listener of workspaceListeners) {
        context.subscriptions.push(listener);
      }
    }
  } catch (error) {
    log('workspace listeners initialization failed: ' + (error && error.message ? error.message : error));
  }

  if (context && context.subscriptions) {
    context.subscriptions.push({
      dispose() {
        if (refreshTimer) clearTimeout(refreshTimer);
        if (rootWatcher) rootWatcher.dispose();
      }
    });
  }

  safeRefresh();
}

function deactivate() {
  if (languageClient) {
    try {
      languageClient.stop();
    } catch (error) {
      // the host is shutting down
    }
    languageClient = undefined;
  }
  if (rootWatcher) {
    rootWatcher.dispose();
    rootWatcher = undefined;
  }
  if (refreshTimer) {
    clearTimeout(refreshTimer);
    refreshTimer = undefined;
  }
}

module.exports = { activate, deactivate };

