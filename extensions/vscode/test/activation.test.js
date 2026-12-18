'use strict';

// Activation tests for the VS Code extension with a mocked vscode API.
// They verify that every command declared in package.json is registered even
// when version scanning or UI initialization fails.

const assert = require('assert');
const fs = require('fs');
const os = require('os');
const path = require('path');
const Module = require('module');

let passed = 0;

async function check(name, fn) {
  try {
    await fn();
    passed += 1;
  } catch (error) {
    console.error('FAIL: ' + name);
    throw error;
  }
}

function createMock() {
  const state = {
    config: {},
    commands: new Map(),
    warnings: [],
    errors: [],
    infos: [],
    terminals: [],
    outputChannels: [],
    statusBarItems: [],
    shownDocuments: [],
    quickPicks: [],
    activeTextEditor: undefined
  };
  const disposable = { dispose() {} };

  const mock = {
    StatusBarAlignment: { Left: 1, Right: 2 },
    ConfigurationTarget: { Global: 1, Workspace: 2 },
    ProgressLocation: { Notification: 15 },
    Uri: { file: (fsPath) => ({ fsPath }) },
    RelativePattern: function RelativePattern(base, pattern) {
      this.base = base;
      this.pattern = pattern;
    },
    env: { shell: 'cmd.exe' },
    commands: {
      registerCommand(id, callback) {
        if (state.commands.has(id)) {
          throw new Error('duplicate command ' + id);
        }
        state.commands.set(id, callback);
        return { dispose() { state.commands.delete(id); } };
      },
      getCommands() {
        return Promise.resolve(Array.from(state.commands.keys()));
      },
      executeCommand(id, ...args) {
        if (!state.commands.has(id)) {
          return Promise.reject(new Error("command '" + id + "' not found"));
        }
        return Promise.resolve(state.commands.get(id)(...args));
      }
    },
    workspace: {
      workspaceFolders: [],
      getConfiguration() {
        return {
          get(key) {
            return state.config[key] === undefined ? '' : state.config[key];
          },
          inspect(key) {
            return {
              workspaceValue: state.config[key],
              globalValue: state.config[key]
            };
          },
          update(key, value) {
            state.config[key] = value;
            return Promise.resolve();
          }
        };
      },
      createFileSystemWatcher() {
        return {
          onDidCreate() { return disposable; },
          onDidChange() { return disposable; },
          onDidDelete() { return disposable; },
          dispose() {}
        };
      },
      onDidChangeWorkspaceFolders() {
        return disposable;
      },
      onDidChangeConfiguration() {
        return disposable;
      },
      openTextDocument(arg) {
        if (arg && typeof arg === 'object' && typeof arg.content === 'string') {
          return Promise.resolve({ uri: { fsPath: '' }, content: arg.content });
        }
        return Promise.resolve({ uri: { fsPath: String(arg) } });
      }
    },
    window: {
      get activeTextEditor() {
        return state.activeTextEditor;
      },
      createStatusBarItem() {
        const item = {
          command: '',
          text: '',
          tooltip: '',
          shown: false,
          show() { this.shown = true; },
          dispose() {}
        };
        state.statusBarItems.push(item);
        return item;
      },
      showWarningMessage(message, ...items) {
        state.warnings.push({ message, items });
        return Promise.resolve(undefined);
      },
      showErrorMessage(message) {
        state.errors.push(message);
        return Promise.resolve(undefined);
      },
      showInformationMessage(message, ...items) {
        state.infos.push({ message, items });
        return Promise.resolve(undefined);
      },
      showQuickPick(items, options) {
        state.quickPicks.push({ items, options });
        return Promise.resolve(undefined);
      },
      showOpenDialog() {
        return Promise.resolve(undefined);
      },
      showInputBox() {
        return Promise.resolve(undefined);
      },
      createTerminal(options) {
        const terminal = {
          options,
          shown: false,
          texts: [],
          show() { this.shown = true; },
          sendText(text) { this.texts.push(text); },
          dispose() {}
        };
        state.terminals.push(terminal);
        return terminal;
      },
      createOutputChannel(name) {
        const channel = {
          name,
          lines: [],
          appendLine(line) { this.lines.push(line); },
          show() {},
          dispose() {}
        };
        state.outputChannels.push(channel);
        return channel;
      },
      withProgress(options, task) {
        return Promise.resolve().then(task);
      },
      showTextDocument(document) {
        state.shownDocuments.push(document);
        return Promise.resolve(document);
      }
    }
  };
  return { mock, state };
}

function loadExtension(mock) {
  const originalLoad = Module._load;
  Module._load = function patchedLoad(request, parent, isMain) {
    if (request === 'vscode') return mock;
    return originalLoad.apply(this, arguments);
  };
  try {
    delete require.cache[require.resolve('../extension')];
    delete require.cache[require.resolve('../versioning')];
    const extension = require('../extension');
    const versioning = require('../versioning');
    return { extension, versioning };
  } finally {
    Module._load = originalLoad;
  }
}

function makeInstallRoot(version) {
  const root = fs.mkdtempSync(path.join(os.tmpdir(), 'mkod-ext-activation-'));
  const dir = path.join(root, version);
  fs.mkdirSync(path.join(dir, 'std'), { recursive: true });
  fs.writeFileSync(path.join(dir, 'markk.exe'), 'stub');
  fs.writeFileSync(path.join(dir, 'VERSION.txt'), 'MKOD ' + version + ' - test\n');
  return root;
}

function cleanup(directory) {
  try {
    fs.rmSync(directory, { recursive: true, force: true });
  } catch (error) {
    // best effort
  }
}

function wait(ms) {
  return new Promise((resolve) => setTimeout(resolve, ms));
}

const packageJson = JSON.parse(
  fs.readFileSync(path.join(__dirname, '..', 'package.json'), 'utf8').replace(/^\uFEFF/, '')
);
const declaredCommands = packageJson.contributes.commands.map((item) => item.command);

async function assertCommandsRegistered(state) {
  const registered = Array.from(state.commands.keys());
  for (const command of declaredCommands) {
    assert.ok(registered.includes(command), 'not registered: ' + command);
  }
}

async function main() {
  await check('all contributed commands are registered and callable', async () => {
    const { mock, state } = createMock();
    const root = makeInstallRoot('1.0.1');
    state.config.installRoot = root;
    try {
      const { extension } = loadExtension(mock);
      await extension.activate({ subscriptions: [] });
      await wait(50);
      await assertCommandsRegistered(state);
      for (const command of declaredCommands) {
        await mock.commands.executeCommand(command);
      }
      assert.strictEqual(state.statusBarItems.length, 1);
      assert.strictEqual(state.statusBarItems[0].shown, true);
      assert.deepStrictEqual(state.errors, []);
    } finally {
      cleanup(root);
    }
  });

  await check('activation survives a version-scan exception', async () => {
    const { mock, state } = createMock();
    const root = makeInstallRoot('1.0.1');
    state.config.installRoot = root;
    try {
      const { extension, versioning } = loadExtension(mock);
      versioning.scanRoot = () => {
        throw new Error('simulated scan failure');
      };
      extension.activate({ subscriptions: [] });
      await wait(50);
      await assertCommandsRegistered(state);
      const output = state.outputChannels
        .reduce((lines, channel) => lines.concat(channel.lines), [])
        .join('\n');
      assert.ok(output.indexOf('simulated scan failure') >= 0);
      await mock.commands.executeCommand('mkod.showVersions');
    } finally {
      cleanup(root);
    }
  });

  await check('activation registers commands when UI setup throws', async () => {
    const { mock, state } = createMock();
    mock.window.createStatusBarItem = () => {
      throw new Error('simulated status bar failure');
    };
    mock.workspace.createFileSystemWatcher = () => {
      throw new Error('simulated watcher failure');
    };
    mock.workspace.onDidChangeWorkspaceFolders = () => {
      throw new Error('simulated workspace listener failure');
    };
    const { extension } = loadExtension(mock);
    extension.activate({ subscriptions: [] });
    await wait(50);
    await assertCommandsRegistered(state);
  });

  await check('runFile reports a missing compiler instead of crashing', async () => {
    const { mock, state } = createMock();
    const root = fs.mkdtempSync(path.join(os.tmpdir(), 'mkod-ext-empty-'));
    state.config.installRoot = root;
    const source = path.join(root, 'hello.mkod');
    fs.writeFileSync(source, 'fn main() {}\n');
    state.activeTextEditor = {
      document: {
        languageId: 'mkod',
        uri: { fsPath: source },
        isDirty: false,
        save() { return Promise.resolve(true); }
      }
    };
    try {
      const { extension } = loadExtension(mock);
      await extension.activate({ subscriptions: [] });
      await wait(50);
      await mock.commands.executeCommand('mkod.runFile');
      assert.strictEqual(state.terminals.length, 0);
      assert.ok(
        state.warnings.some(
          (warning) =>
            warning.message.indexOf('MKOD compiler is not available') >= 0 &&
            warning.items.indexOf('How to install') >= 0
        )
      );
    } finally {
      cleanup(root);
    }
  });

  console.log('activation tests OK: ' + passed + ' checks');
}

main().catch((error) => {
  console.error(error && error.stack ? error.stack : String(error));
  process.exit(1);
});

