'use strict';

// Pure version-selection logic for the MKOD extension (no vscode dependency,
// so it can be unit-tested with node). Mirrors common/version.hpp: the same
// rules decide which folders are versions, how they are sorted and how a
// request ("1.0", "latest", "stable") is resolved.

const fs = require('fs');
const path = require('path');

function isIdentifierChar(ch) {
  return /[0-9A-Za-z.-]/.test(ch);
}

function parseVersion(raw) {
  let text = String(raw === undefined || raw === null ? '' : raw).trim();
  if ((text.startsWith('v') || text.startsWith('V')) && text.length > 1 && /[0-9]/.test(text[1])) {
    text = text.slice(1);
  }
  if (text.length === 0) return null;
  const plus = text.indexOf('+');
  if (plus >= 0) text = text.slice(0, plus);

  let core = text;
  let prerelease = '';
  const dash = text.indexOf('-');
  if (dash >= 0) {
    core = text.slice(0, dash);
    prerelease = text.slice(dash + 1);
    if (prerelease.length === 0) return null;
    for (const ch of prerelease) {
      if (!isIdentifierChar(ch)) return null;
    }
    if (prerelease.startsWith('.') || prerelease.endsWith('.')) return null;
  }
  const parts = core.split('.');
  if (parts.length === 0 || parts.length > 3) return null;
  const numbers = [0, 0, 0];
  for (let i = 0; i < parts.length; i++) {
    if (!/^[0-9]+$/.test(parts[i])) return null;
    numbers[i] = parseInt(parts[i], 10);
  }
  return {
    major: numbers[0],
    minor: numbers[1],
    patch: numbers[2],
    components: parts.length,
    prerelease,
    text,
    valid: true
  };
}

function comparePrerelease(left, right) {
  if (left === right) return 0;
  if (left.length === 0) return 1;
  if (right.length === 0) return -1;
  const a = left.split('.');
  const b = right.split('.');
  const count = Math.min(a.length, b.length);
  for (let i = 0; i < count; i++) {
    const aNum = /^[0-9]+$/.test(a[i]);
    const bNum = /^[0-9]+$/.test(b[i]);
    if (aNum && bNum) {
      const av = parseInt(a[i], 10);
      const bv = parseInt(b[i], 10);
      if (av !== bv) return av < bv ? -1 : 1;
    } else if (aNum !== bNum) {
      return aNum ? -1 : 1;
    } else if (a[i] !== b[i]) {
      return a[i] < b[i] ? -1 : 1;
    }
  }
  if (a.length !== b.length) return a.length < b.length ? -1 : 1;
  return 0;
}

function compareVersions(left, right) {
  if (left.major !== right.major) return left.major < right.major ? -1 : 1;
  if (left.minor !== right.minor) return left.minor < right.minor ? -1 : 1;
  if (left.patch !== right.patch) return left.patch < right.patch ? -1 : 1;
  return comparePrerelease(left.prerelease, right.prerelease);
}

function compareVersionStrings(left, right) {
  return compareVersions(parseVersion(left), parseVersion(right));
}

function normalizedKey(version) {
  const base = version.major + '.' + version.minor + '.' + version.patch;
  return version.prerelease ? base + '-' + version.prerelease : base;
}

function readVersionTxt(directory) {
  try {
    const file = path.join(directory, 'VERSION.txt');
    if (!fs.existsSync(file)) return '';
    const text = fs.readFileSync(file, 'utf8').replace(/^\uFEFF/, '');
    const line = text.split(/\r?\n/)[0].trim();
    let token = '';
    if (line.startsWith('MKOD ')) {
      const rest = line.slice(5).trim();
      token = rest.split(/\s+/)[0] || '';
    } else {
      token = line.split(/\s+/)[0] || '';
    }
    return parseVersion(token) ? token : '';
  } catch (error) {
    return '';
  }
}

// Scans an installation root (<root>\1.0, <root>\1.0.1, ...), newest first.
function scanRoot(root) {
  const found = [];
  if (!root) return found;
  let entries;
  try {
    entries = fs.readdirSync(root, { withFileTypes: true });
  } catch (error) {
    return found;
  }
  for (const entry of entries) {
    if (!entry.isDirectory()) continue;
    const folder = entry.name;
    if (folder.toLowerCase() === 'bin') continue;
    const dir = path.join(root, folder);
    try {
      if (!fs.existsSync(path.join(dir, 'markk.exe'))) continue;
      const stdDir = path.join(dir, 'std');
      if (!fs.existsSync(stdDir) || !fs.statSync(stdDir).isDirectory()) continue;
    } catch (error) {
      continue;
    }
    const effective = readVersionTxt(dir) || folder;
    const parsed = parseVersion(effective);
    if (!parsed) continue;
    const folderParsed = parseVersion(folder);
    found.push({
      version: effective,
      folder,
      path: dir,
      executable: path.join(dir, 'markk.exe'),
      parsed,
      mismatch: !folderParsed || compareVersions(folderParsed, parsed) !== 0
    });
  }
  found.sort((a, b) => {
    const cmp = compareVersions(a.parsed, b.parsed);
    if (cmp !== 0) return cmp > 0 ? -1 : 1;
    return a.folder < b.folder ? -1 : a.folder > b.folder ? 1 : 0;
  });
  const unique = [];
  for (const record of found) {
    const key = normalizedKey(record.parsed);
    const existing = unique.find((candidate) => normalizedKey(candidate.parsed) === key);
    if (!existing) {
      unique.push(record);
    } else if (existing.mismatch && !record.mismatch) {
      unique[unique.indexOf(existing)] = record;
    }
  }
  return unique;
}

// Resolves "1.0.1", "1.0", "latest", "stable" against an installed list.
function findVersion(versions, request) {
  const text = String(request === undefined || request === null ? '' : request).trim().toLowerCase();
  if (!versions || versions.length === 0) {
    return { record: null, error: 'no MKOD compiler versions are installed' };
  }
  if (text.length === 0 || text === 'latest') return { record: versions[0], error: '' };
  if (text === 'stable') {
    const stable = versions.find((record) => !record.parsed.prerelease);
    if (stable) return { record: stable, error: '' };
    return {
      record: null,
      error: 'no stable MKOD version is installed (only pre-release builds were found)'
    };
  }
  const exactFolder = versions.find((record) => record.folder.toLowerCase() === text);
  if (exactFolder) return { record: exactFolder, error: '' };
  const wanted = parseVersion(text);
  if (!wanted) {
    return { record: null, error: "invalid version request '" + request + "'" };
  }
  const exact = versions.find((record) => compareVersions(record.parsed, wanted) === 0);
  if (exact) return { record: exact, error: '' };
  if (wanted.prerelease.length === 0 && wanted.components < 3) {
    const prefix = versions.find((record) => {
      if (wanted.components >= 1 && record.parsed.major !== wanted.major) return false;
      if (wanted.components >= 2 && record.parsed.minor !== wanted.minor) return false;
      return true;
    });
    if (prefix) return { record: prefix, error: '' };
  }
  return { record: null, error: "MKOD version '" + String(request).trim() + "' is not installed" };
}

function readConfigDefault(root) {
  try {
    const file = path.join(root, 'config.json');
    if (!fs.existsSync(file)) return '';
    const text = fs.readFileSync(file, 'utf8');
    const match = /"defaultVersion"\s*:\s*"([^"]*)"/.exec(text);
    return match ? match[1].trim() : '';
  } catch (error) {
    return '';
  }
}

// Walks from startDir upwards looking for .mkod-version. Empty lines and lines
// starting with '#' are ignored. Returns { request, file } or null.
function findVersionFile(startDir) {
  let dir = path.resolve(startDir);
  for (;;) {
    const candidate = path.join(dir, '.mkod-version');
    try {
      if (fs.existsSync(candidate) && fs.statSync(candidate).isFile()) {
        const lines = fs.readFileSync(candidate, 'utf8').replace(/^\uFEFF/, '').split(/\r?\n/);
        for (const raw of lines) {
          const line = raw.trim();
          if (line.length === 0 || line.startsWith('#')) continue;
          return { request: line, file: candidate };
        }
        return { request: '', file: candidate };
      }
    } catch (error) {
      // ignore unreadable files and keep walking
    }
    const parent = path.dirname(dir);
    if (parent === dir) return null;
    dir = parent;
  }
}

function writeVersionFile(directory, version) {
  fs.writeFileSync(path.join(directory, '.mkod-version'), version + '\n', 'utf8');
}

// Priority: explicit selection > workspace .mkod-version > config.json default
// > latest. (MKOD_VERSION / dispatcher --use are applied by the dispatcher.)
function selectVersion(root, explicitRequest, startDir) {
  const versions = scanRoot(root);
  if (versions.length === 0) {
    return { versions, record: null, source: '', error: 'no MKOD compiler versions are installed' };
  }
  let request = '';
  let source = '';
  if (explicitRequest && String(explicitRequest).trim().length > 0) {
    request = String(explicitRequest).trim();
    source = 'setting';
  } else {
    const fromFile = findVersionFile(startDir || process.cwd());
    if (fromFile && fromFile.request.length > 0) {
      request = fromFile.request;
      source = 'file';
    } else {
      const configured = readConfigDefault(root);
      if (configured.length > 0) {
        request = configured;
        source = 'global';
      } else {
        request = 'latest';
        source = 'latest';
      }
    }
  }
  const resolved = findVersion(versions, request);
  if (!resolved.record) {
    return { versions, record: null, source, request, error: resolved.error };
  }
  return { versions, record: resolved.record, source, request, error: '' };
}

module.exports = {
  parseVersion,
  compareVersions,
  compareVersionStrings,
  normalizedKey,
  readVersionTxt,
  scanRoot,
  findVersion,
  readConfigDefault,
  findVersionFile,
  writeVersionFile,
  selectVersion
};
