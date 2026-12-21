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
    taskProviders: [],
    testControllers: [],
    testRuns: [],
    activeTextEditor: undefined
  };
  const disposable = { dispose() {} };

  function createTestItem(id, label, uri) {
    return {
      id,
      label,
      uri,
      children: new Set(),
      canResolveChildren: false,
      parent: undefined
    };
  }

  const mock = {
    StatusBarAlignment: { Left: 1, Right: 2 },
    ConfigurationTarget: { Global: 1, Workspace: 2 },
    ProgressLocation: { Notification: 15 },
    TaskScope: { Global: 1, Workspace: 2 },
    TestRunProfileKind: { Run: 1, Debug: 2, Coverage: 3 },
    Uri: { file: (fsPath) => ({ fsPath }) },
    RelativePattern: function RelativePattern(base, pattern) {
      this.base = base;
      this.pattern = pattern;
    },
    env: { shell: 'cmd.exe' },
    tests: {
      createTestController(id, label) {
        const controller = {
          id,
          label,
          items: {
            list: [],
            replace(list) { this.list = list.slice(); },
            add(item) { this.list.push(item); },
            get(id) { return this.list.find((item) => item.id === id); }
          },
          createTestItem: createTestItem,
          createRunProfile(profileLabel, kind, handler) {
            controller.profile = { label: profileLabel, kind, handler };
            return { dispose() {} };
          },
          createTestRun(request) {
            const run = {
              request,
              started: [],
              passed: [],
              failed: [],
              ended: false,
              started_(item) { this.started.push(item); },
              start(item) { this.started.push(item); },
              pass(item) { this.passed.push(item); },
              fail(item, message) { this.failed.push({ item, message }); },
              end() { this.ended = true; }
            };
            state.testRuns.push(run);
            return {
              started(item) { run.start(item); },
              passed(item) { run.pass(item); },
              failed(item, message) { run.fail(item, message); },
              end() { run.end(); }
            };
          },
          dispose() {}
        };
        state.testControllers.push(controller);
        return controller;
      }
    },
    tasks: {
      registered: [],
      registerTaskProvider(type, provider) {
        state.taskProviders.push({ type, provider });
        return { dispose() {} };
      }
    },
    Task: function Task(definition, scope, name, source, execution, problemMatchers) {
      this.definition = definition;
      this.scope = scope;
      this.name = name;
      this.source = source;
      this.execution = execution;
      this.problemMatchers = problemMatchers || [];
    },
    ShellExecution: function ShellExecution(commandLine, options) {
      this.commandLine = commandLine;
      this.options = options || {};
    },
    TestMessage: function TestMessage(message) {
      this.message = message;
    },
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

  await check('the mkod task provider runs markk with the msvc diagnostics format', async () => {
    const { mock, state } = createMock();
    const root = makeInstallRoot('1.0.2');
    state.config.installRoot = root;
    state.activeTextEditor = {
      document: {
        languageId: 'mkod',
        uri: { fsPath: path.join(root, 'main.mkod') },
        isDirty: false,
        save() { return Promise.resolve(true); }
      }
    };
    try {
      const { extension } = loadExtension(mock);
      await extension.activate({ subscriptions: [] });
      await wait(50);
      assert.strictEqual(state.taskProviders.length, 1);
      assert.strictEqual(state.taskProviders[0].type, 'mkod');
      const tasks = state.taskProviders[0].provider.provideTasks();
      assert.strictEqual(tasks.length, 4);
      const names = tasks.map((task) => task.name);
      for (const name of ['MKOD: Build', 'MKOD: Run', 'MKOD: Check', 'MKOD: Test']) {
        assert.ok(names.indexOf(name) >= 0, 'task missing: ' + name + ' in ' + names);
      }
      for (const task of tasks) {
        assert.deepStrictEqual(task.problemMatchers, ['$mkod']);
        if (task.definition.command !== 'test') {
          assert.ok(
            task.execution.commandLine.indexOf('--diagnostics-format') >= 0 &&
              task.execution.commandLine.indexOf('colon') >= 0,
            'task does not use the colon diagnostics format: ' + task.execution.commandLine
          );
          assert.ok(task.execution.commandLine.indexOf('main.mkod') >= 0, 'task misses the file');
        } else {
          assert.ok(task.execution.commandLine.indexOf('test') >= 0);
        }
      }
      // resolveTask keeps the matcher and rebuilds the command line
      const resolved = state.taskProviders[0].provider.resolveTask({
        definition: { type: 'mkod', command: 'build', file: 'C:/proj/main.mkod' },
        scope: undefined
      });
      assert.deepStrictEqual(resolved.problemMatchers, ['$mkod']);
      assert.ok(resolved.execution.commandLine.indexOf('"build"') >= 0);
      assert.ok(resolved.execution.commandLine.indexOf('"--diagnostics-format"') >= 0);
      assert.ok(resolved.execution.commandLine.indexOf('"colon"') >= 0);
      assert.ok(resolved.execution.commandLine.indexOf('C:/proj/main.mkod') >= 0);
    } finally {
      cleanup(root);
    }
  });

  await check('package.json contributes the mkod problem matcher and task type', async () => {
    const matchers = packageJson.contributes.problemMatchers || [];
    const matcher = matchers.find((item) => item.name === 'mkod');
    assert.ok(matcher, 'problem matchers are missing the mkod matcher');
    assert.strictEqual(matcher.owner, 'mkod');
    assert.strictEqual(matcher.source, 'markk');
    assert.strictEqual(matcher.pattern.file, 1);
    assert.strictEqual(matcher.pattern.line, 2);
    assert.strictEqual(matcher.pattern.column, 3);
    assert.strictEqual(matcher.pattern.severity, 4);
    assert.strictEqual(matcher.pattern.code, 5);
    assert.strictEqual(matcher.pattern.message, 6);
    // the regex must accept the line markk --diagnostics-format colon prints
    const regexp = new RegExp(matcher.pattern.regexp);
    const match = regexp.exec('C:\\proj\\main.mkod:6:23: error MK3006: Type mismatch in answer.');
    assert.ok(match, 'problem matcher regexp does not match a real diagnostic');
    assert.strictEqual(match[1], 'C:\\proj\\main.mkod');
    assert.strictEqual(match[2], '6');
    assert.strictEqual(match[3], '23');
    assert.strictEqual(match[4], 'error');
    assert.strictEqual(match[5], 'MK3006');
    assert.ok(match[6].indexOf('Type mismatch') === 0);
    const definitions = packageJson.contributes.taskDefinitions || [];
    assert.ok(
      definitions.some((item) => item.type === 'mkod'),
      'package.json has no mkod task definition'
    );
  });

  await check('the test controller discovers and runs mkod test files', async () => {
    const { mock, state } = createMock();
    const root = makeInstallRoot('1.0.2');
    state.config.installRoot = root;
    const workspace = fs.mkdtempSync(path.join(os.tmpdir(), 'mkod-ext-tests-'));
    const testsDir = path.join(workspace, 'tests', 'std');
    fs.mkdirSync(testsDir, { recursive: true });
    fs.writeFileSync(path.join(testsDir, 'sample_test.mkod'), 'fn main() -> i32:\n    return 0\n');
    mock.workspace.workspaceFolders = [{ uri: { fsPath: workspace } }];
    try {
      const { extension } = loadExtension(mock);
      await extension.activate({ subscriptions: [] });
      await wait(50);
      assert.strictEqual(state.testControllers.length, 1);
      const controller = state.testControllers[0];
      assert.strictEqual(controller.id, 'mkod');
      assert.strictEqual(controller.label, 'MKOD');
      assert.ok(controller.profile, 'no run profile registered');
      assert.strictEqual(controller.profile.kind, 1);
      // discovery through resolveHandler
      controller.resolveHandler();
      assert.strictEqual(controller.items.list.length, 1);
      const suite = controller.items.list[0];
      assert.strictEqual(suite.children.size, 1);
      const item = Array.from(suite.children)[0];
      assert.ok(item.label.indexOf('sample_test.mkod') >= 0);
      // running the suite calls markk test <file> with a temp cache and report
      await controller.profile.handler(
        { include: undefined, exclude: undefined },
        suite
      );
      assert.strictEqual(state.testRuns.length, 1);
      const run = state.testRuns[0];
      assert.strictEqual(run.started.length, 1);
      assert.strictEqual(run.ended, true);
      // the stub markk.exe is not executable, so the run fails rather than passes
      assert.strictEqual(run.passed.length + run.failed.length, 1);
    } finally {
      cleanup(root);
      cleanup(workspace);
    }
  });

  console.log('activation tests OK: ' + passed + ' checks');
}

main().catch((error) => {
  console.error(error && error.stack ? error.stack : String(error));
  process.exit(1);
});

