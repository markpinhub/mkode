'use strict';

// Unit tests for the extension's pure version-selection logic. Run with:
//   node extensions/vscode/test/versioning.test.js
// or through the CTest wrapper (which can also use VS Code's embedded Node).

const assert = require('assert');
const fs = require('fs');
const os = require('os');
const path = require('path');
const versioning = require('../versioning');

let passed = 0;
function check(name, fn) {
  try {
    fn();
    passed += 1;
  } catch (error) {
    console.error('FAIL: ' + name);
    throw error;
  }
}

function makeRoot(versions) {
  const root = fs.mkdtempSync(path.join(os.tmpdir(), 'mkod-ext-versions-'));
  for (const item of versions) {
    const dir = path.join(root, item.folder || item.version);
    fs.mkdirSync(path.join(dir, 'std'), { recursive: true });
    fs.writeFileSync(path.join(dir, 'markk.exe'), 'stub');
    fs.writeFileSync(
      path.join(dir, 'VERSION.txt'),
      'MKOD ' + item.version + ' - test build\n'
    );
  }
  return root;
}

function cleanup(root) {
  try {
    fs.rmSync(root, { recursive: true, force: true });
  } catch (error) {
    // best effort
  }
}

const root = makeRoot([
  { version: '1.0' },
  { version: '1.0.1' },
  { version: '1.0.2' },
  { version: '1.1.0-beta1' }
]);

try {
  check('parse normalises missing components', () => {
    assert.strictEqual(versioning.compareVersionStrings('1.0', '1.0.0'), 0);
    assert.strictEqual(versioning.compareVersionStrings('1.0.1', '1.0.0'), 1);
    assert.strictEqual(versioning.compareVersionStrings('1.0.0-beta1', '1.0.0'), -1);
  });

  check('semver ordering: prerelease sorts below release', () => {
    const versions = versioning.scanRoot(root);
    assert.deepStrictEqual(
      versions.map((record) => record.version),
      ['1.1.0-beta1', '1.0.2', '1.0.1', '1.0']
    );
  });

  check('latest selects the highest semver', () => {
    const versions = versioning.scanRoot(root);
    assert.strictEqual(versioning.findVersion(versions, 'latest').record.version, '1.1.0-beta1');
  });

  check('stable skips prereleases', () => {
    const versions = versioning.scanRoot(root);
    assert.strictEqual(versioning.findVersion(versions, 'stable').record.version, '1.0.2');
  });

  check('exact folder wins over prefix', () => {
    const versions = versioning.scanRoot(root);
    assert.strictEqual(versioning.findVersion(versions, '1.0').record.version, '1.0');
  });

  check('prefix selects newest matching', () => {
    const temp = makeRoot([
      { version: '2.0.1' },
      { version: '2.0.3' },
      { version: '2.1.0' }
    ]);
    try {
      const versions = versioning.scanRoot(temp);
      assert.strictEqual(versioning.findVersion(versions, '2.0').record.version, '2.0.3');
      assert.strictEqual(versioning.findVersion(versions, '2').record.version, '2.1.0');
    } finally {
      cleanup(temp);
    }
  });

  check('missing version returns a clear error', () => {
    const versions = versioning.scanRoot(root);
    const result = versioning.findVersion(versions, '9.9');
    assert.strictEqual(result.record, null);
    assert.ok(result.error.indexOf('not installed') >= 0);
  });

  check('VERSION.txt is read and mismatch flagged', () => {
    const temp = makeRoot([{ folder: '1.0.1', version: '1.0.2' }]);
    try {
      const versions = versioning.scanRoot(temp);
      assert.strictEqual(versions.length, 1);
      assert.strictEqual(versions[0].version, '1.0.2');
      assert.strictEqual(versions[0].mismatch, true);
    } finally {
      cleanup(temp);
    }
  });

  check('.mkod-version walks upwards and ignores comments', () => {
    const temp = makeRoot([{ version: '1.0.1' }]);
    const nested = path.join(temp, 'a b', 'кириллица');
    fs.mkdirSync(nested, { recursive: true });
    fs.writeFileSync(path.join(temp, '.mkod-version'), '# pinned\n\n1.0.1\n');
    try {
      const found = versioning.findVersionFile(nested);
      assert.ok(found);
      assert.strictEqual(found.request, '1.0.1');
    } finally {
      cleanup(temp);
    }
  });

  check('selection priority: setting > file > global > latest', () => {
    const temp = makeRoot([{ version: '1.0.1' }, { version: '1.0.2' }]);
    const child = path.join(temp, 'project', 'src');
    fs.mkdirSync(child, { recursive: true });
    fs.writeFileSync(path.join(temp, 'config.json'), '{"defaultVersion":"1.0.1"}\n');
    try {
      let state = versioning.selectVersion(temp, '', child);
      assert.strictEqual(state.record.version, '1.0.1');
      assert.strictEqual(state.source, 'global');
      fs.writeFileSync(path.join(temp, 'project', '.mkod-version'), '1.0.2\n');
      state = versioning.selectVersion(temp, '', child);
      assert.strictEqual(state.record.version, '1.0.2');
      assert.strictEqual(state.source, 'file');
      state = versioning.selectVersion(temp, '1.0.1', child);
      assert.strictEqual(state.record.version, '1.0.1');
      assert.strictEqual(state.source, 'setting');
    } finally {
      cleanup(temp);
    }
  });


  check('writeVersionFile writes one version line', () => {
    const temp = makeRoot([{ version: '1.0.1' }]);
    try {
      versioning.writeVersionFile(temp, '1.0.1');
      assert.strictEqual(
        fs.readFileSync(path.join(temp, '.mkod-version'), 'utf8').trim(),
        '1.0.1'
      );
    } finally {
      cleanup(temp);
    }
  });

  check('paths with spaces and Cyrillic work', () => {
    const base = fs.mkdtempSync(path.join(os.tmpdir(), 'mkod ext test-'));
    const temp = path.join(base, 'root с пробелом');
    fs.mkdirSync(path.join(temp, '1.0.1', 'std'), { recursive: true });
    fs.writeFileSync(path.join(temp, '1.0.1', 'markk.exe'), 'stub');
    fs.writeFileSync(path.join(temp, '1.0.1', 'VERSION.txt'), 'MKOD 1.0.1 - test\n');
    try {
      const versions = versioning.scanRoot(temp);
      assert.strictEqual(versions.length, 1);
      assert.strictEqual(
        versioning.findVersion(versions, '1.0.1').record.path,
        path.join(temp, '1.0.1')
      );
    } finally {
      cleanup(base);
    }
  });

  check('a missing selected version reports an error', () => {
    const temp = makeRoot([{ version: '1.0.1' }]);
    fs.writeFileSync(path.join(temp, '.mkod-version'), '1.0.9\n');
    try {
      const state = versioning.selectVersion(temp, '', temp);
      assert.strictEqual(state.record, null);
      assert.strictEqual(state.source, 'file');
      assert.ok(state.error.indexOf('not installed') >= 0);
    } finally {
      cleanup(temp);
    }
  });

  console.log('versioning tests OK: ' + passed + ' checks');
} finally {
  cleanup(root);
}
