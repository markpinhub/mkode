'use strict';

// Validates the VS Code extension package before/after VSIX creation.
// Run with:
//   node extensions/vscode/scripts/check-package.js --vsix <path>
// or through extensions/build_extensions.ps1 (which uses VS Code's Node when
// node.exe is not installed).

const fs = require('fs');
const path = require('path');

function parseArgs(argv) {
  const result = {
    packageDir: path.resolve(__dirname, '..'),
    vsix: '',
    expectedVersion: '1.0.1'
  };
  for (let i = 0; i < argv.length; i++) {
    const arg = argv[i];
    if (arg === '--package-dir' && i + 1 < argv.length) {
      result.packageDir = path.resolve(argv[++i]);
    } else if (arg === '--vsix' && i + 1 < argv.length) {
      result.vsix = path.resolve(argv[++i]);
    } else if (arg === '--expected-version' && i + 1 < argv.length) {
      result.expectedVersion = argv[++i];
    }
  }
  return result;
}

function readJson(file) {
  return JSON.parse(fs.readFileSync(file, 'utf8').replace(/^\uFEFF/, ''));
}

function commandIdsFromPackage(pkg) {
  const commands = pkg.contributes && Array.isArray(pkg.contributes.commands)
    ? pkg.contributes.commands
    : [];
  const ids = [];
  for (const item of commands) {
    if (item && typeof item.command === 'string') {
      ids.push(item.command);
    }
  }
  return ids;
}

function registeredCommandIds(source) {
  const ids = [];
  const pattern = /registerCommand\s*\(\s*['"]([^'"]+)['"]/g;
  let match;
  while ((match = pattern.exec(source)) !== null) {
    ids.push(match[1]);
  }
  return ids;
}

function checkUnique(list, label, failures) {
  const seen = new Set();
  for (const value of list) {
    if (seen.has(value)) failures.push(label + ' contains duplicate id: ' + value);
    seen.add(value);
  }
}

function checkMenus(pkg, commands, failures) {
  const menus = (pkg.contributes && pkg.contributes.menus) || {};
  for (const menuName of Object.keys(menus)) {
    const entries = menus[menuName];
    if (!Array.isArray(entries)) continue;
    for (const entry of entries) {
      if (entry && entry.command && commands.indexOf(entry.command) < 0) {
        failures.push('menu ' + menuName + ' references unknown command: ' + entry.command);
      }
    }
  }
  const keybindings = Array.isArray(pkg.contributes && pkg.contributes.keybindings)
    ? pkg.contributes.keybindings
    : [];
  for (const binding of keybindings) {
    if (binding && binding.command && commands.indexOf(binding.command) < 0) {
      failures.push('keybinding references unknown command: ' + binding.command);
    }
  }
}

function checkActivationEvents(pkg, commands, failures) {
  const events = Array.isArray(pkg.activationEvents) ? pkg.activationEvents : [];
  if (events.indexOf('onLanguage:mkod') < 0) {
    failures.push('activationEvents is missing onLanguage:mkod');
  }
  if (events.indexOf('onStartupFinished') < 0) {
    failures.push('activationEvents is missing onStartupFinished');
  }
  for (const command of commands) {
    if (events.indexOf('onCommand:' + command) < 0) {
      failures.push('activationEvents is missing onCommand:' + command);
    }
  }
}

function readZipEntries(file) {
  const data = fs.readFileSync(file);
  let eocd = -1;
  const minOffset = Math.max(0, data.length - 65557);
  for (let i = data.length - 22; i >= minOffset; i--) {
    if (data.readUInt32LE(i) === 0x06054b50) {
      eocd = i;
      break;
    }
  }
  if (eocd < 0) throw new Error('not a ZIP/VSIX file: ' + file);
  const count = data.readUInt16LE(eocd + 10);
  const centralOffset = data.readUInt32LE(eocd + 16);
  let position = centralOffset;
  const names = [];
  for (let i = 0; i < count; i++) {
    if (position + 46 > data.length || data.readUInt32LE(position) !== 0x02014b50) {
      throw new Error('corrupt ZIP central directory in ' + file);
    }
    const nameLength = data.readUInt16LE(position + 28);
    const extraLength = data.readUInt16LE(position + 30);
    const commentLength = data.readUInt16LE(position + 32);
    const nameStart = position + 46;
    const name = data
      .toString('utf8', nameStart, nameStart + nameLength)
      .replace(/\\/g, '/');
    names.push(name);
    position = nameStart + nameLength + extraLength + commentLength;
  }
  return names;
}

function checkVsix(vsix, pkg, mainRelative, failures) {
  if (!fs.existsSync(vsix)) {
    failures.push('VSIX does not exist: ' + vsix);
    return;
  }
  let entries;
  try {
    entries = readZipEntries(vsix);
  } catch (error) {
    failures.push(error.message);
    return;
  }
  const normalizedMain = mainRelative.replace(/^\.\//, '').replace(/\\/g, '/');
  const required = [
    'extension.vsixmanifest',
    'extension/package.json',
    'extension/' + normalizedMain,
    'extension/versioning.js'
  ];
  for (const entry of required) {
    if (entries.indexOf(entry) < 0) {
      failures.push('VSIX is missing required file: ' + entry);
    }
  }
  const dependencies = pkg.dependencies && typeof pkg.dependencies === 'object'
    ? Object.keys(pkg.dependencies)
    : [];
  for (const dependency of dependencies) {
    const packageEntry = 'extension/node_modules/' + dependency + '/package.json';
    if (entries.indexOf(packageEntry) < 0) {
      failures.push('VSIX is missing dependency: ' + dependency + ' (' + packageEntry + ')');
    }
  }
}

function checkIgnoreFile(packageDir, mainRelative, failures) {
  const ignoreFile = path.join(packageDir, '.vscodeignore');
  if (!fs.existsSync(ignoreFile)) return;
  const normalizedMain = mainRelative.replace(/^\.\//, '').replace(/\\/g, '/');
  const lines = fs
    .readFileSync(ignoreFile, 'utf8')
    .replace(/^\uFEFF/, '')
    .split(/\r?\n/)
    .map((line) => line.trim())
    .filter((line) => line.length > 0 && !line.startsWith('#'));
  if (lines.indexOf(normalizedMain) >= 0 || lines.indexOf('*.js') >= 0) {
    failures.push('.vscodeignore excludes the extension entry point or JavaScript sources');
  }
}


function main() {
  const options = parseArgs(process.argv.slice(2));
  const packageDir = options.packageDir;
  const packageFile = path.join(packageDir, 'package.json');
  const failures = [];
  let pkg;
  try {
    pkg = readJson(packageFile);
  } catch (error) {
    console.error('check-package: cannot read ' + packageFile + ': ' + error.message);
    process.exit(1);
  }

  if (pkg.version !== options.expectedVersion) {
    failures.push(
      'package.json version is ' + String(pkg.version) + ', expected ' + options.expectedVersion
    );
  }

  const mainRelative = typeof pkg.main === 'string' ? pkg.main : '';
  if (!mainRelative) {
    failures.push('package.json has no "main" entry');
  } else {
    const mainFile = path.resolve(packageDir, mainRelative);
    if (!fs.existsSync(mainFile)) {
      failures.push('main file does not exist: ' + mainFile);
    }
    if (!/\.js$/i.test(mainRelative)) {
      failures.push('main file should be JavaScript in this package: ' + mainRelative);
    }
  }

  const engine = pkg.engines && pkg.engines.vscode;
  if (!engine) {
    failures.push('package.json has no engines.vscode');
  } else if (/^\^?(\d+)\.(\d+)\.(\d+)/.test(engine)) {
    const match = /^\^?(\d+)\.(\d+)\.(\d+)/.exec(engine);
    const engineVersion = [Number(match[1]), Number(match[2]), Number(match[3])];
    if (engineVersion[0] > 1 || (engineVersion[0] === 1 && engineVersion[1] > 75)) {
      failures.push('engines.vscode is higher than the supported test baseline ^1.75.0: ' + engine);
    }
  } else {
    failures.push('engines.vscode has an unsupported range: ' + String(engine));
  }

  const commands = commandIdsFromPackage(pkg);
  checkUnique(commands, 'contributes.commands', failures);
  checkMenus(pkg, commands, failures);
  checkActivationEvents(pkg, commands, failures);

  const mainFile = mainRelative ? path.resolve(packageDir, mainRelative) : '';
  if (mainFile && fs.existsSync(mainFile)) {
    const source = fs.readFileSync(mainFile, 'utf8').replace(/^\uFEFF/, '');
    const registered = registeredCommandIds(source);
    checkUnique(registered, 'registerCommand calls', failures);
    for (const command of commands) {
      if (registered.indexOf(command) < 0) {
        failures.push('command declared in package.json but not registered: ' + command);
      }
    }
    for (const command of registered) {
      if (commands.indexOf(command) < 0) {
        failures.push('command registered in code but not declared in package.json: ' + command);
      }
    }
  }

  if (mainRelative) {
    checkIgnoreFile(packageDir, mainRelative, failures);
  }

  if (options.vsix) {
    checkVsix(options.vsix, pkg, mainRelative, failures);
  }

  if (failures.length > 0) {
    for (const failure of failures) {
      console.error('check-package: FAIL: ' + failure);
    }
    process.exit(1);
  }

  const registeredCount = mainFile && fs.existsSync(mainFile)
    ? registeredCommandIds(fs.readFileSync(mainFile, 'utf8')).length
    : 0;
  console.log(
    'check-package OK: version ' +
      pkg.version +
      ', commands ' +
      commands.length +
      ' declared / ' +
      registeredCount +
      ' registered' +
      (options.vsix ? ', VSIX checked' : '')
  );
}

main();

