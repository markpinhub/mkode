'use strict';

const vscode = require('vscode');
const path = require('path');
const fs = require('fs');
const { exec } = require('child_process');

function getExecutable() {
  const config = vscode.workspace.getConfiguration('mkod');
  const configured = (config.get('executablePath') || '').trim();
  if (configured.length > 0) {
    return configured;
  }
  // Prefer the default per-user installation folder so the commands also work
  // in a terminal that was opened before PATH was updated.
  if (process.platform === 'win32' && process.env.LOCALAPPDATA) {
    const defaultLauncher = path.join(process.env.LOCALAPPDATA, 'mkod', '1.0', 'mkod.cmd');
    if (fs.existsSync(defaultLauncher)) {
      return defaultLauncher;
    }
  }
  return 'mkod';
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
  const file = document.uri.fsPath;
  const command = buildCommandLine(getExecutable(), [subcommand, file]);
  runInTerminal(command, path.dirname(file));
}

async function runFile(subcommand) {
  const document = activeMkodDocument();
  if (!document) {
    return;
  }
  await runDocument(document, subcommand);
}

function runMkodTool(args, cwd) {
  return new Promise((resolve, reject) => {
    const executable = getExecutable();
    const quote =
      process.platform === 'win32'
        ? (value) => '"' + value.replace(/"/g, '') + '"'
        : (value) => "'" + value.replace(/'/g, "'\\''") + "'";
    const commandLine = [executable].concat(args).map(quote).join(' ');
    exec(commandLine, { cwd, windowsHide: true }, (error, stdout, stderr) => {
      if (error) {
        const detail = (stderr || stdout || error.message || '').trim();
        reject(new Error(detail));
        return;
      }
      resolve((stdout || '').trim());
    });
  });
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
  try {
    await vscode.window.withProgress(
      {
        location: vscode.ProgressLocation.Notification,
        title: 'Creating MKOD project ' + name + '...'
      },
      () => runMkodTool(['new', name], parent)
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

function activate(context) {
  context.subscriptions.push(
    vscode.commands.registerCommand('mkod.buildFile', () => runFile('build')),
    vscode.commands.registerCommand('mkod.runFile', () => runFile('run')),
    vscode.commands.registerCommand('mkod.checkFile', () => runFile('check')),
    vscode.commands.registerCommand('mkod.newProject', (resourceUri) => newProject(resourceUri))
  );
}

function deactivate() {}

module.exports = { activate, deactivate };
