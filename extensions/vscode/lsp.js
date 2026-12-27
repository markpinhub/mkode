'use strict';

// MKOD 1.0.3: a minimal Language Server Protocol client for `markk lsp`.
//
// The extension ships without node_modules (the VSIX is built from source), so
// this is a small stdio JSON-RPC client instead of the `vscode-languageclient`
// package. It starts the language server of the selected compiler version
// through the same dispatcher invocation the build commands use, forwards
// open/change/close notifications, publishes the diagnostics it receives and
// answers definition / references / rename / signature help requests.

const cp = require('child_process');
const path = require('path');
const vscode = require('vscode');

function fileUri(fsPath) {
  if (vscode.Uri && typeof vscode.Uri.file === 'function') {
    const uri = vscode.Uri.file(fsPath);
    if (uri && typeof uri.toString === 'function') {
      const text = uri.toString();
      if (text && text !== '[object Object]') return text;
    }
  }
  return 'file:///' + String(fsPath).replace(/\\/g, '/');
}

function uriToFsPath(value) {
  if (!value) return '';
  if (typeof value === 'object' && value.fsPath) return value.fsPath;
  let text = String(value);
  if (text.startsWith('file:///')) {
    text = text.slice('file:///'.length);
    try {
      text = decodeURIComponent(text);
    } catch (error) {
      // keep the raw text
    }
    if (process.platform === 'win32') text = text.replace(/\//g, '\\');
    return text;
  }
  return text;
}

function lspRange(range) {
  const start = (range && range.start) || { line: 0, character: 0 };
  const end = (range && range.end) || start;
  if (typeof vscode.Range === 'function' && typeof vscode.Position === 'function') {
    return new vscode.Range(
      new vscode.Position(start.line || 0, start.character || 0),
      new vscode.Position(end.line || 0, end.character || 0)
    );
  }
  return { start, end };
}

class LspClient {
  constructor(options) {
    this.options = options || {};
    this.child = undefined;
    this.buffer = Buffer.alloc(0);
    this.pending = new Map();
    this.nextId = 1;
    this.ready = false;
  }

  log(message) {
    if (this.options.log) this.options.log(message);
  }

  isRunning() {
    return Boolean(this.child && this.ready);
  }

  send(message) {
    if (!this.child || !this.child.stdin || this.child.stdin.destroyed) return;
    const body = Buffer.from(JSON.stringify(message), 'utf8');
    const header = Buffer.from('Content-Length: ' + body.length + '\r\n\r\n', 'utf8');
    try {
      this.child.stdin.write(Buffer.concat([header, body]));
    } catch (error) {
      this.log('lsp: write failed: ' + (error && error.message ? error.message : error));
    }
  }

  notify(method, params) {
    this.send({ jsonrpc: '2.0', method, params });
  }

  request(method, params) {
    const id = this.nextId++;
    return new Promise((resolve) => {
      let settled = false;
      const finish = (value) => {
        if (settled) return;
        settled = true;
        this.pending.delete(id);
        resolve(value);
      };
      this.pending.set(id, finish);
      this.send({ jsonrpc: '2.0', id, method, params });
      const timer = setTimeout(() => finish(null), 15000);
      if (timer && typeof timer.unref === 'function') timer.unref();
    });
  }

  handleMessage(message) {
    if (message.id !== undefined && this.pending.has(message.id)) {
      const finish = this.pending.get(message.id);
      if (message.error) {
        this.log('lsp: ' + (message.error.message || 'request failed'));
        finish(null);
      } else {
        finish(message.result === undefined ? null : message.result);
      }
      return;
    }
    if (message.method === 'textDocument/publishDiagnostics' && this.options.onDiagnostics) {
      this.options.onDiagnostics(message.params || {});
      return;
    }
    if (message.method === 'window/logMessage' || message.method === 'window/showMessage') {
      const text = message.params && message.params.message;
      if (text) this.log('lsp: ' + text);
    }
  }

  consume(chunk) {
    this.buffer = Buffer.concat([this.buffer, chunk]);
    for (;;) {
      const headerEnd = this.buffer.indexOf('\r\n\r\n');
      if (headerEnd < 0) return;
      const header = this.buffer.slice(0, headerEnd).toString('utf8');
      const match = /Content-Length:\s*(\d+)/i.exec(header);
      const start = headerEnd + 4;
      if (!match) {
        this.buffer = this.buffer.slice(start);
        continue;
      }
      const length = parseInt(match[1], 10);
      if (this.buffer.length < start + length) return;
      const body = this.buffer.slice(start, start + length).toString('utf8');
      this.buffer = this.buffer.slice(start + length);
      let message;
      try {
        message = JSON.parse(body);
      } catch (error) {
        continue;
      }
      this.handleMessage(message);
    }
  }

  start(rootPath) {
    if (this.child) return;
    const args = (this.options.argsPrefix || []).concat(['lsp']);
    try {
      this.child = cp.spawn(this.options.executable, args, {
        cwd: this.options.cwd || rootPath || process.cwd(),
        windowsHide: true,
        stdio: ['pipe', 'pipe', 'pipe']
      });
    } catch (error) {
      this.child = undefined;
      if (this.options.onError) this.options.onError(error && error.message ? error.message : String(error));
      return;
    }
    this.child.stdout.on('data', (chunk) => this.consume(chunk));
    this.child.stderr.on('data', (chunk) => this.log('lsp stderr: ' + String(chunk).trim()));
    // A server that dies immediately (missing file, wrong version) turns later
    // writes into EPIPE; swallow those so the extension host stays alive.
    for (const stream of [this.child.stdin, this.child.stdout, this.child.stderr]) {
      if (stream && typeof stream.on === 'function') {
        stream.on('error', (error) => this.log('lsp: ' + (error && error.message ? error.message : error)));
      }
    }
    this.child.on('error', (error) => {
      if (this.options.onError) this.options.onError(error && error.message ? error.message : String(error));
    });
    this.child.on('exit', (code) => {
      this.log('lsp: server exited with code ' + code);
      this.child = undefined;
      this.ready = false;
    });
    const params = {
      // MKOD 1.0.5 stage 6: `mkod.strict` turns the ownership / borrow checks
      // (MK3060-MK3062) on in the language server, exactly like `markk --strict`.
      initializationOptions: { strict: this.options.strict === true },
      processId: process.pid,
      rootUri: rootPath ? fileUri(rootPath) : null,
      rootPath: rootPath || null,
      workspaceFolders: rootPath ? [{ uri: fileUri(rootPath), name: path.basename(rootPath) }] : null,
      capabilities: {
        textDocument: {
          synchronization: { didSave: true, dynamicRegistration: false },
          definition: {},
          references: {},
          rename: { prepareRename: true },
          signatureHelp: {}
        },
        workspace: { workspaceFolders: false }
      }
    };
    this.request('initialize', params).then(() => {
      this.ready = true;
      this.notify('initialized', {});
      if (this.options.onReady) this.options.onReady();
    });
  }

  didOpen(document) {
    if (!this.child || !document) return;
    this.notify('textDocument/didOpen', {
      textDocument: {
        uri: fileUri(document.uri.fsPath),
        languageId: 'mkod',
        version: document.version || 1,
        text: typeof document.getText === 'function' ? document.getText() : (document.text || '')
      }
    });
  }

  didChange(document) {
    if (!this.child || !document) return;
    this.notify('textDocument/didChange', {
      textDocument: { uri: fileUri(document.uri.fsPath), version: document.version || 1 },
      contentChanges: [
        { text: typeof document.getText === 'function' ? document.getText() : (document.text || '') }
      ]
    });
  }

  didClose(document) {
    if (!this.child || !document) return;
    this.notify('textDocument/didClose', { textDocument: { uri: fileUri(document.uri.fsPath) } });
  }

  // MKOD 1.0.5 stage 6: `mkod.strict` changed - the server re-publishes the
  // diagnostics of every open buffer with the ownership checks on or off.
  setStrict(value) {
    this.options.strict = value === true;
    if (!this.child || !this.ready) return;
    this.notify('workspace/didChangeConfiguration', {
      settings: { markk: { strict: this.options.strict } }
    });
  }

  stop() {
    const child = this.child;
    this.child = undefined;
    this.ready = false;
    if (!child) return;
    try {
      this.notify('shutdown', null);
      this.notify('exit', null);
    } catch (error) {
      // the process is going away anyway
    }
    try {
      child.stdin.end();
    } catch (error) {
      // ignore
    }
    try {
      child.kill();
    } catch (error) {
      // ignore
    }
  }
}

module.exports = { LspClient, fileUri, uriToFsPath, lspRange };
