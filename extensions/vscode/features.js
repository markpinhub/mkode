'use strict';

// MKOD 1.0.3 extension features: settings-driven compiler options, CodeLens,
// quick fixes (CodeActionProvider), terminal links for panic locations, the
// language client lifecycle and Test Explorer refresh hooks. Every vscode API
// is used through a typeof guard so activation keeps working with an older or
// partially mocked host.

const path = require('path');
const fs = require('fs');
const vscode = require('vscode');

function isMkodDocument(document) {
  if (!document) return false;
  if (document.languageId === 'mkod') return true;
  return Boolean(document.uri && document.uri.fsPath && /\.mkod$/i.test(document.uri.fsPath));
}

function readSetting(config, key, fallback) {
  try {
    const value = config.get(key);
    if (value === undefined || value === null) return fallback === undefined ? '' : fallback;
    return value;
  } catch (error) {
    return fallback === undefined ? '' : fallback;
  }
}

// MKOD 1.0.3: `mkod.backend`, `mkod.link`, `mkod.subsystem` and
// `mkod.includeDirs` become command line options for tasks and commands.
function buildOptionArgs(config, options) {
  const opts = options || {};
  const args = [];
  if (opts.backend !== false) {
    const backend = String(readSetting(config, 'backend', '')).trim();
    if (backend.length > 0 && backend.toLowerCase() !== 'auto') args.push('--backend', backend);
  }
  if (opts.link !== false) {
    const link = String(readSetting(config, 'link', '')).trim();
    if (link.length > 0) args.push('--link', link);
    const subsystem = String(readSetting(config, 'subsystem', '')).trim();
    if (subsystem.length > 0) args.push('--subsystem', subsystem);
  }
  const includeDirs = readSetting(config, 'includeDirs', []);
  if (Array.isArray(includeDirs)) {
    for (const entry of includeDirs) {
      const dir = String(entry || '').trim();
      if (dir.length > 0) args.push('-I', dir);
    }
  }
  // MKOD 1.0.5 stage 6: `mkod.strict` passes `--strict` (MK3060-MK3062) to
  // `markk check`, so the Problems panel and the command line agree.
  const strict = readSetting(config, 'strict', false);
  if (strict === true || String(strict).toLowerCase() === 'true') args.push('--strict');
  return args;
}

async function openLocation(file, line, column) {
  const position = { line: Math.max(0, (line || 1) - 1), character: Math.max(0, (column || 1) - 1) };
  const uri = vscode.Uri && typeof vscode.Uri.file === 'function' ? vscode.Uri.file(file) : { fsPath: file };
  const document = await vscode.workspace.openTextDocument(uri);
  const editor = await vscode.window.showTextDocument(document);
  if (!editor) return;
  const range = typeof vscode.Range === 'function' && typeof vscode.Position === 'function'
    ? new vscode.Range(new vscode.Position(position.line, position.character),
        new vscode.Position(position.line, position.character))
    : undefined;
  if (range && typeof vscode.Selection === 'function') {
    try {
      editor.selection = new vscode.Selection(range.start, range.end);
    } catch (error) {
      // read-only editor mock
    }
  }
  if (range && typeof editor.revealRange === 'function') editor.revealRange(range);
}

// MKOD 1.0.3: CodeLens "Run" / "Build" over `fn main` and "Test" over a test
// file (a .mkod below a `tests` folder) or a `fn test_*` function.
function registerCodeLens(context, deps) {
  if (!vscode.languages || typeof vscode.languages.registerCodeLensProvider !== 'function' ||
      typeof vscode.CodeLens !== 'function') {
    return;
  }
  const makeLens = (document, line, title, command, args) => {
    const range = typeof vscode.Range === 'function' && typeof vscode.Position === 'function'
      ? new vscode.Range(new vscode.Position(line, 0), new vscode.Position(line, 0))
      : { start: { line, character: 0 }, end: { line, character: 0 } };
    return new vscode.CodeLens(range, { title, command, arguments: args });
  };
  const provider = {
    provideCodeLenses(document) {
      if (!isMkodDocument(document)) return [];
      const text = typeof document.getText === 'function' ? document.getText() : '';
      const lines = String(text).split(/\r?\n/);
      const lenses = [];
      const file = document.uri && document.uri.fsPath ? document.uri.fsPath : '';
      const inTests = /[\\/]tests[\\/]/i.test(file);
      for (let i = 0; i < lines.length; i += 1) {
        if (/^\s*(?:pub\s+)?fn\s+main\s*\(/.test(lines[i])) {
          lenses.push(makeLens(document, i, 'Run', 'mkod.runFile', [document.uri]));
          lenses.push(makeLens(document, i, 'Build', 'mkod.buildFile', [document.uri]));
          if (inTests) lenses.push(makeLens(document, i, 'Test', 'mkod.testFile', [document.uri]));
        } else if (/^\s*(?:pub\s+)?fn\s+test_\w+\s*\(/.test(lines[i])) {
          lenses.push(makeLens(document, i, 'Test', 'mkod.testFile', [document.uri]));
        }
      }
      return lenses;
    }
  };
  try {
    const disposable = vscode.languages.registerCodeLensProvider({ language: 'mkod' }, provider);
    if (context && context.subscriptions) context.subscriptions.push(disposable);
  } catch (error) {
    deps.log('cannot register the MKOD CodeLens provider: ' + (error && error.message ? error.message : error));
  }
}

// MKOD 1.0.3: quick fixes. MK3003 (add `import std.<module>` when the name is
// declared by a standard module), MK3005 (`let` -> `var`), MK3030 (annotate an
// empty array literal) and the "Did you mean 'x'?" suggestions from the
// diagnostic text.
function registerCodeActions(context, deps) {
  if (!vscode.languages || typeof vscode.languages.registerCodeActionsProvider !== 'function' ||
      typeof vscode.CodeAction !== 'function') {
    return;
  }
  const quickFix = vscode.CodeActionKind && vscode.CodeActionKind.QuickFix
    ? vscode.CodeActionKind.QuickFix
    : 'quickfix';
  const newEdit = () => (typeof vscode.WorkspaceEdit === 'function' ? new vscode.WorkspaceEdit() : undefined);
  const provider = {
    provideCodeActions(document, range, actionContext) {
      const diagnostics = (actionContext && actionContext.diagnostics) || [];
      const actions = [];
      const text = typeof document.getText === 'function' ? document.getText() : '';
      const lines = String(text).split(/\r?\n/);
      const add = (title, edit) => {
        if (!edit) return;
        const action = new vscode.CodeAction(title, quickFix);
        action.edit = edit;
        actions.push(action);
      };
      for (const diagnostic of diagnostics) {
        const message = String(diagnostic.message || '');
        const code = diagnostic.code && diagnostic.code.value !== undefined
          ? diagnostic.code.value
          : String(diagnostic.code || '');
        const lineIndex = diagnostic.range && diagnostic.range.start ? diagnostic.range.start.line : 0;
        const lineText = lines[lineIndex] || '';
        const suggestion = /Did you mean '([^']+)'\?/.exec(message);
        if (suggestion && diagnostic.range) {
          const edit = newEdit();
          if (edit && typeof edit.replace === 'function') {
            edit.replace(document.uri, diagnostic.range, suggestion[1]);
            add("Replace with '" + suggestion[1] + "'", edit);
          }
        }
        if (code === 'MK3005' && /\blet\b/.test(lineText)) {
          const column = lineText.indexOf('let');
          const edit = newEdit();
          if (edit && typeof edit.replace === 'function' && typeof vscode.Range === 'function') {
            edit.replace(document.uri,
              new vscode.Range(new vscode.Position(lineIndex, column), new vscode.Position(lineIndex, column + 3)),
              'var');
            add("Change 'let' to 'var'", edit);
          }
        }
        if (code === 'MK3030') {
          const match = /^(\s*)(?:let|var)\s+([A-Za-z_]\w*)\s*=\s*\[\s*\]/.exec(lineText);
          if (match) {
            const column = match[1].length + match[0].indexOf(match[2]) + match[2].length;
            const edit = newEdit();
            if (edit && typeof edit.insert === 'function' && typeof vscode.Position === 'function') {
              edit.insert(document.uri, new vscode.Position(lineIndex, column), ': [i32]');
              add('Annotate the array as [i32]', edit);
            }
          }
        }
        if (code === 'MK3003' && deps.findStdModule) {
          const name = /Unknown (?:function|identifier|type) '([A-Za-z_]\w*)'/.exec(message);
          if (name) {
            const moduleName = deps.findStdModule(name[1]);
            if (moduleName && !new RegExp('import\\s+std\\.' + moduleName + '\\b').test(text)) {
              const edit = newEdit();
              if (edit && typeof edit.insert === 'function' && typeof vscode.Position === 'function') {
                edit.insert(document.uri, new vscode.Position(0, 0), 'import std.' + moduleName + '\n');
                add("Add 'import std." + moduleName + "'", edit);
              }
            }
          }
        }
      }
      return actions;
    }
  };
  try {
    const disposable = vscode.languages.registerCodeActionsProvider({ language: 'mkod' }, provider, {
      providedCodeActionKinds: [quickFix]
    });
    if (context && context.subscriptions) context.subscriptions.push(disposable);
  } catch (error) {
    deps.log('cannot register the MKOD quick fixes: ' + (error && error.message ? error.message : error));
  }
}

// MKOD 1.0.3: `at file.mkod:12:5 in fn name` panic lines in the terminal open
// the file at that position.
function registerTerminalLinks(context, deps) {
  if (!vscode.window || typeof vscode.window.registerTerminalLinkProvider !== 'function' ||
      typeof vscode.TerminalLink !== 'function') {
    return;
  }
  const provider = {
    provideTerminalLinks(terminalContext) {
      const links = [];
      const line = String((terminalContext && terminalContext.line) || '');
      const pattern = /([^\s'"]+\.mkod):(\d+)(?::(\d+))?/g;
      let match = pattern.exec(line);
      while (match) {
        const link = new vscode.TerminalLink(match.index, match[0].length,
          'Open ' + match[1] + ' at line ' + match[2]);
        link.file = match[1];
        link.line = parseInt(match[2], 10);
        link.column = match[3] ? parseInt(match[3], 10) : 1;
        links.push(link);
        match = pattern.exec(line);
      }
      return links;
    },
    handleTerminalLink(link) {
      if (!link || !link.file) return undefined;
      return openLocation(link.file, link.line, link.column);
    }
  };
  try {
    const disposable = vscode.window.registerTerminalLinkProvider(provider);
    if (context && context.subscriptions) context.subscriptions.push(disposable);
  } catch (error) {
    deps.log('cannot register the MKOD terminal link provider: ' + (error && error.message ? error.message : error));
  }
}

// MKOD 1.0.3: the language client (`markk lsp` of the selected version).
// `mkod.lsp.enabled` turns it off; start() is called at activation and again
// whenever the selected version or the install root changes.
function registerLanguageClient(context, deps) {
  const lsp = require('./lsp');
  let client;
  let collection;
  const ensureCollection = () => {
    if (collection) return collection;
    if (vscode.languages && typeof vscode.languages.createDiagnosticCollection === 'function') {
      try {
        collection = vscode.languages.createDiagnosticCollection('mkod');
        if (context && context.subscriptions) context.subscriptions.push(collection);
      } catch (error) {
        collection = undefined;
      }
    }
    return collection;
  };
  const severity = (value) => {
    const map = vscode.DiagnosticSeverity || { Error: 0, Warning: 1, Information: 2, Hint: 3 };
    if (value === 2) return map.Warning;
    if (value === 3) return map.Information;
    if (value === 4) return map.Hint;
    return map.Error;
  };
  const publish = (params) => {
    const target = ensureCollection();
    if (!target || !params || !params.uri) return;
    const uri = vscode.Uri && typeof vscode.Uri.parse === 'function'
      ? vscode.Uri.parse(params.uri)
      : { fsPath: lsp.uriToFsPath(params.uri) };
    const list = (params.diagnostics || []).map((item) => {
      const diagnostic = new vscode.Diagnostic(
        lsp.lspRange(item.range), String(item.message || ''), severity(item.severity));
      if (item.code !== undefined && item.code !== null) diagnostic.code = item.code;
      diagnostic.source = 'markk';
      return diagnostic;
    });
    try {
      target.set(uri, list);
    } catch (error) {
      deps.log('lsp: cannot publish diagnostics: ' + (error && error.message ? error.message : error));
    }
  };
  const stop = () => {
    if (client) {
      client.stop();
      client = undefined;
    }
  };
  const start = () => {
    stop();
    if (!deps.lspEnabled()) {
      deps.log('lsp: disabled (mkod.lsp.enabled is false)');
      return;
    }
    const invocation = deps.resolveInvocation();
    const unavailable = deps.compilerUnavailableReason(invocation);
    if (unavailable) {
      deps.log('lsp: MKOD compiler is not available: ' + unavailable);
      return;
    }
    client = new lsp.LspClient({
      executable: invocation.executable,
      argsPrefix: invocation.argsPrefix || [],
      cwd: deps.workspaceStartDir(),
      // MKOD 1.0.5 stage 6: `mkod.strict` enables the ownership checks
      // (MK3060-MK3062) in the language server.
      strict: typeof deps.strictEnabled === 'function' ? deps.strictEnabled() === true : false,
      log: deps.log,
      onDiagnostics: publish,
      onError: (message) => deps.log('lsp: ' + message),
      onReady: () => {
        for (const document of vscode.workspace.textDocuments || []) {
          if (isMkodDocument(document)) client.didOpen(document);
        }
      }
    });
    client.start(deps.workspaceStartDir());
    deps.log('lsp: started ' + invocation.display);
  };
  const listeners = [
    vscode.workspace.onDidOpenTextDocument && vscode.workspace.onDidOpenTextDocument((document) => {
      if (client && isMkodDocument(document)) client.didOpen(document);
    }),
    vscode.workspace.onDidChangeTextDocument && vscode.workspace.onDidChangeTextDocument((event) => {
      if (client && event && isMkodDocument(event.document)) client.didChange(event.document);
    }),
    vscode.workspace.onDidCloseTextDocument && vscode.workspace.onDidCloseTextDocument((document) => {
      if (client && isMkodDocument(document)) client.didClose(document);
    })
  ];
  if (context && context.subscriptions) {
    for (const listener of listeners) {
      if (listener) context.subscriptions.push(listener);
    }
    context.subscriptions.push({ dispose() { stop(); } });
  }
  return {
    start,
    stop,
    isRunning: () => Boolean(client && client.isRunning()),
    // MKOD 1.0.5 stage 6: `mkod.strict` toggled while the server runs.
    setStrict: (value) => { if (client && typeof client.setStrict === 'function') client.setStrict(value); }
  };
}

// MKOD 1.0.3: the Test Explorer list follows `.mkod` files as they are created
// or deleted.
function registerTestWatchers(context, deps) {
  if (!vscode.workspace || typeof vscode.workspace.createFileSystemWatcher !== 'function') return;
  try {
    const watcher = vscode.workspace.createFileSystemWatcher(
      new vscode.RelativePattern(deps.workspaceStartDir(), '**/*.mkod'));
    watcher.onDidCreate(deps.refresh);
    watcher.onDidDelete(deps.refresh);
    if (context && context.subscriptions) context.subscriptions.push(watcher);
  } catch (error) {
    deps.log('cannot watch .mkod files for the test explorer: ' +
      (error && error.message ? error.message : error));
  }
}

module.exports = {
  isMkodDocument,
  buildOptionArgs,
  openLocation,
  registerCodeLens,
  registerCodeActions,
  registerTerminalLinks,
  registerLanguageClient,
  registerTestWatchers
};
