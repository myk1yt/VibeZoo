// VibeZoo extension unit tests — zero-dependency Node assert runner (npm test).
// Covers: AtomicFs, McpConfigService (B3), ErrorCollection (B12),
//         ErrorDashboard escapeHtml (S-SEC3), VisualVibePanels 7-file IPC (B13/S-SEC3).
// Runs against compiled output in ../out — run `npm run compile` first.

'use strict';

const assert = require('assert');
const fs = require('fs');
const path = require('path');
const os = require('os');
const Module = require('module');

// ── Sandbox home (MUST precede any extension module require) ──────────
const SANDBOX = fs.mkdtempSync(path.join(os.tmpdir(), 'vibezoo-test-'));
process.env.USERPROFILE = SANDBOX;
process.env.HOME = SANDBOX;
process.env.VIBEZOO_HOME = path.join(SANDBOX, '.vibezoo');
process.env.APPDATA = path.join(SANDBOX, 'AppData', 'Roaming');

// ── vscode mock (extension modules are compiled against 'vscode') ─────
let openDialogResult = undefined;

let lastWebviewPanel = null;
let lastWebviewOptions = null;
const workspaceFolderChangeListeners = [];

// Captured vscode mock hooks for extension lifecycle / safety tests
const saveDocumentListeners = [];
const commandHandlers = new Map();
const createdStatusBarItems = [];
const fsWatcherCreateListeners = [];

function makeStatusBarItem() {
  const item = {
    text: '', tooltip: '', command: undefined, backgroundColor: undefined,
    show() {}, dispose() {},
  };
  createdStatusBarItems.push(item);
  return item;
}

function mockGetWorkspaceFolder(uri) {
  const folders = vscodeMock.workspace.workspaceFolders;
  if (!folders || !uri || typeof uri.fsPath !== 'string') return undefined;
  const target = uri.fsPath;
  for (const folder of folders) {
    const root = folder.uri.fsPath;
    if (target === root || target.startsWith(root + path.sep)) return folder;
  }
  return undefined;
}

function mockAsRelativePath(target) {
  const fsPath = typeof target === 'string' ? target : (target && target.fsPath) || '';
  const folders = vscodeMock.workspace.workspaceFolders;
  if (folders) {
    for (const folder of folders) {
      const root = folder.uri.fsPath;
      if (fsPath === root || fsPath.startsWith(root + path.sep)) {
        return path.relative(root, fsPath).split(path.sep).join('/');
      }
    }
  }
  return fsPath;
}

function makeWebviewPanel() {
  const messages = [];
  const handlers = [];
  const disposeHandlers = [];
  const panel = {
    messages,
    handlers,
    disposeHandlers,
    webview: {
      html: '',
      postMessage: (m) => { messages.push(m); return Promise.resolve(true); },
      asWebviewUri: (u) => ({ toString: () => `vscode-webview:${u.fsPath}` }),
      onDidReceiveMessage: (cb) => { handlers.push(cb); return { dispose() {} }; },
    },
    reveal: () => {},
    dispose: () => { for (const cb of disposeHandlers) cb(); },
    onDidDispose: (cb) => { disposeHandlers.push(cb); return { dispose() {} }; },
  };
  lastWebviewPanel = panel;
  return panel;
}

const vscodeMock = {
  l10n: {
    t: (msg, ...args) => {
      let r = String(msg);
      args.forEach((a, i) => { r = r.split('{' + i + '}').join(String(a)); });
      return r;
    },
  },
  window: {
    showInformationMessage: async () => undefined,
    showWarningMessage: async () => undefined,
    showErrorMessage: async () => undefined,
    showQuickPick: async () => undefined,
    showOpenDialog: async () => openDialogResult,
    setStatusBarMessage: () => {},
    createStatusBarItem: () => makeStatusBarItem(),
    createWebviewPanel: (_viewType, _title, _showOptions, options) => {
      lastWebviewOptions = options;
      return makeWebviewPanel();
    },
    registerTreeDataProvider: () => ({ dispose() {} }),
    showTextDocument: async (doc) => doc,
  },
  workspace: {
    getConfiguration: () => ({ get: (_k, def) => def, update: async () => {} }),
    workspaceFolders: undefined,
    openTextDocument: async (o) => o,
    onWillSaveTextDocument: (listener) => {
      saveDocumentListeners.push(listener);
      return { dispose() {} };
    },
    onDidChangeWorkspaceFolders: (cb) => {
      workspaceFolderChangeListeners.push(cb);
      return { dispose() {} };
    },
    getWorkspaceFolder: (uri) => mockGetWorkspaceFolder(uri),
    asRelativePath: (target) => mockAsRelativePath(target),
    createFileSystemWatcher: () => ({
      onDidCreate: (cb) => { fsWatcherCreateListeners.push(cb); return { dispose() {} }; },
      onDidChange: () => ({ dispose() {} }),
      onDidDelete: () => ({ dispose() {} }),
      dispose() {},
    }),
  },
  commands: {
    executeCommand: async () => undefined,
    registerCommand: (command, handler) => {
      commandHandlers.set(command, handler);
      return { dispose() {} };
    },
  },
  tasks: {
    registerTaskProvider: () => ({ dispose() {} }),
  },
  RelativePattern: class {
    constructor(base, pattern) {
      this.base = base;
      this.pattern = pattern;
    }
  },
  extensions: { getExtension: () => undefined },
  env: {
    appRoot: 'C:\\VSCode\\resources\\app',
    clipboard: { writeText: async () => {} },
    language: 'en',
  },
  Uri: { file: (p) => ({ fsPath: p, path: p, scheme: 'file' }) },
  ViewColumn: { One: 1, Two: 2 },
  StatusBarAlignment: { Left: 0, Right: 1 },
  ThemeColor: class { constructor(id) { this.id = id; } },
  TreeItemCollapsibleState: { None: 0, Collapsed: 1, Expanded: 2 },
  TreeItem: class {
    constructor(label, collapsibleState) {
      this.label = label;
      this.collapsibleState = collapsibleState;
    }
  },
  MarkdownString: class {
    constructor(value) { this.value = value; }
    appendMarkdown() { return this; }
    appendText() { return this; }
  },
  EventEmitter: class {
    constructor() { this.event = () => ({ dispose() {} }); }
    fire() {}
    dispose() {}
  },
  ExtensionMode: { Development: 1, Production: 2, Test: 3 },
  ConfigurationTarget: { Global: 1, Workspace: 2, WorkspaceFolder: 3 },
};

const originalLoad = Module._load;
Module._load = function (request, parent, isMain) {
  if (request === 'vscode') {
    return vscodeMock;
  }
  return originalLoad.call(this, request, parent, isMain);
};

// ── Module under test (compiled JS) ──────────────────────────────────
const AtomicFs = require('../out/platform/AtomicFs');
const { McpConfigService, VZ_CANONICAL_TOOLS } = require('../out/mcp/McpConfigService');
const { getGlobalMcpSettingsPath } = require('../out/platform/VscodePaths');
const ErrorCollection = require('../out/flow/ErrorCollection');
const { escapeHtml, ErrorDashboard } = require('../out/visual/ErrorDashboard');
const { VisualVibePanels } = require('../out/visual/VisualVibePanels');

const EXE_NAME = process.platform === 'win32' ? 'vibezoo.exe' : 'vibezoo';
const VIBEZOO_HOME = process.env.VIBEZOO_HOME;

// ── Tiny test harness ────────────────────────────────────────────────
let passed = 0;
const failures = [];

async function test(name, fn) {
  try {
    await fn();
    passed++;
    console.log(`  ✓ ${name}`);
  } catch (err) {
    failures.push({ name, err });
    console.log(`  ✗ ${name}`);
    console.log(`      ${err.message}`);
  }
}

function noTempLeftovers(dir) {
  if (!fs.existsSync(dir)) return true;
  return fs.readdirSync(dir).every((f) => !f.includes('.tmp.'));
}

async function withPlatform(platform, fn) {
  const descriptor = Object.getOwnPropertyDescriptor(process, 'platform');
  Object.defineProperty(process, 'platform', { ...descriptor, value: platform });
  try {
    return await fn();
  } finally {
    Object.defineProperty(process, 'platform', descriptor);
  }
}

function readJson(p) {
  return JSON.parse(fs.readFileSync(p, 'utf-8'));
}

// ── Webview HTML test helpers ────────────────────────────────────────
function extractCsp(html) {
  const m = html.match(/<meta http-equiv="Content-Security-Policy" content="([^"]*)"/);
  assert.ok(m, 'CSP meta tag present');
  return m[1];
}

function extractNonce(csp) {
  const m = csp.match(/'nonce-([A-Za-z0-9+/=]+)'/);
  assert.ok(m, `CSP nonce present: ${csp}`);
  return m[1];
}

// Extracts the pure geometry helper block from the whiteboard webview script
// and evaluates it in isolation, so the tests exercise the exact renderer code.
function extractGeometryHelpers(html) {
  const start = html.indexOf('function vzLineGeometry');
  const end = html.indexOf('function initWhiteboard');
  assert.ok(start > 0 && end > start, 'pure geometry helper block present in whiteboard html');
  const code = html.slice(start, end);
  return new Function(
    code + '\nreturn { vzLineGeometry, vzArrowHeadPoints, vzRectGeometry, vzCircleGeometry, vzTextGeometry, vzPolygonPoints, vzImageSource, vzFreehandPath };',
  )();
}

function todayDirName() {
  const d = new Date();
  return `${d.getFullYear()}-${String(d.getMonth() + 1).padStart(2, '0')}-${String(d.getDate()).padStart(2, '0')}`;
}

// ── Tests ────────────────────────────────────────────────────────────
async function main() {
  console.log(`\nVibeZoo extension tests (sandbox: ${SANDBOX})\n`);

  // ── AtomicFs ──────────────────────────────────────────────────────
  await test('AtomicFs: writeJsonAtomicSync writes valid JSON, no temp leftovers', () => {
    const dir = path.join(SANDBOX, 'atomic');
    const target = path.join(dir, 'a.json');
    AtomicFs.writeJsonAtomicSync(target, { hello: 'world', n: 42 });
    assert.deepStrictEqual(readJson(target), { hello: 'world', n: 42 });
    assert.ok(noTempLeftovers(dir), 'temp file must be renamed away');
  });

  await test('AtomicFs: writeJsonAtomic (async) + readJsonSafeSync strips BOM', async () => {
    const dir = path.join(SANDBOX, 'atomic-async');
    const target = path.join(dir, 'b.json');
    await AtomicFs.writeJsonAtomic(target, [1, 2, 3]);
    assert.deepStrictEqual(readJson(target), [1, 2, 3]);
    assert.ok(noTempLeftovers(dir), 'temp file must be renamed away');

    const bomFile = path.join(dir, 'bom.json');
    fs.writeFileSync(bomFile, '﻿' + JSON.stringify({ ok: true }), 'utf-8');
    assert.deepStrictEqual(AtomicFs.readJsonSafeSync(bomFile), { ok: true });
    assert.strictEqual(AtomicFs.readJsonSafeSync(path.join(dir, 'missing.json')), null);
  });

  await test('shared/nativeBinary: selects the native binary name per platform', () => {
    const { nativeBinaryName } = require('../out/shared/nativeBinary');
    assert.strictEqual(nativeBinaryName('win32'), 'vibezoo.exe');
    assert.strictEqual(nativeBinaryName('linux'), 'vibezoo');
    assert.strictEqual(nativeBinaryName('darwin'), 'vibezoo');
  });

  await test('BuildTaskProvider: selects the Python command per platform', () => {
    const { pythonCommand } = require('../out/flow/BuildTaskProvider');
    assert.strictEqual(pythonCommand('win32'), 'python');
    assert.strictEqual(pythonCommand('linux'), 'python3');
    assert.strictEqual(pythonCommand('darwin'), 'python3');
  });

  // ── McpConfigService (B3) ─────────────────────────────────────────
  await test('McpConfigService: emits canonical 6-tool stdio entry (B3)', () => {
    const svc = new McpConfigService();
    svc.writeGlobalMcp();

    const written = AtomicFs.readJsonSafeSync(getGlobalMcpSettingsPath());
    assert.ok(written && written.mcpServers, 'mcp_settings.json must exist');

    const entry = written.mcpServers.vibezoo;
    assert.ok(entry, 'vibezoo entry must exist');
    assert.strictEqual(entry.command, path.join(VIBEZOO_HOME, 'bin', EXE_NAME));
    assert.deepStrictEqual(entry.args, ['serve-stdio']);
    assert.strictEqual(entry.env.VIBEZOO_HOME, VIBEZOO_HOME);
    assert.strictEqual(entry.env.VIBEZOO_LANG, 'en');
    assert.strictEqual(entry.timeout, 120);
    // FIX-001/070: 신규 엔트리의 최소 권한 기본 alwaysAllow는 vz_code_graph만 포함한다
    assert.deepStrictEqual(entry.alwaysAllow, ['vz_code_graph']);

    // stdio 엔트리 필수 생략 검증: cwd/type 없음, legacy 키 없음
    for (const legacy of ['url', 'type', 'headers', 'oauth', 'transport', 'global', 'autoStart', 'autoStartCommand', 'autoApprove', 'cwd']) {
      assert.ok(!(legacy in entry), `legacy key "${legacy}" must be purged`);
    }
  });

  await test('McpConfigService: legacy key purge + alwaysAllow canonicalized (B3)', () => {
    const svc = new McpConfigService();
    const globalPath = getGlobalMcpSettingsPath();
    fs.mkdirSync(path.dirname(globalPath), { recursive: true });

    // 레거시 SSE 엔트리 + 퇴역 도구 + 보존 대상(disabled/custom env/disabledTools) + foreign 서버
    const seeded = {
      mcpServers: {
        vibezoo: {
          url: 'http://127.0.0.1:8080/sse',
          type: 'sse',
          transport: 'sse',
          global: true,
          autoStart: true,
          autoStartCommand: 'start_vibezoo_bridge.bat',
          autoApprove: ['search_codebase'],
          alwaysAllow: ['search_codebase', 'apply_patch', 'retry_build', 'recall_project'],
          disabled: true,
          disabledTools: ['vz_web'],
          env: { EXA_API_KEY: 'exa-key-123', VIBEZOO_LANG: 'ko', VIBEZOO_VISION_URL: 'http://localhost:9000' },
        },
        'crow-memory': { command: path.join(SANDBOX, 'bin', process.platform === 'win32' ? 'crow.exe' : 'crow'), args: ['serve-stdio'] },
      },
    };
    fs.writeFileSync(globalPath, JSON.stringify(seeded, null, 2), 'utf-8');

    svc.writeGlobalMcp();

    const written = readJson(globalPath);
    const entry = written.mcpServers.vibezoo;

    // legacy 키 전부 제거
    for (const legacy of ['url', 'type', 'transport', 'global', 'autoStart', 'autoStartCommand', 'autoApprove']) {
      assert.ok(!(legacy in entry), `legacy key "${legacy}" must be purged`);
    }
    // 퇴역 도구 제거 + vz_code_graph 보장 (시드의 alwaysAllow는 전부 retired)
    assert.deepStrictEqual(entry.alwaysAllow, ['vz_code_graph']);
    // 사용자 설정 보존
    assert.strictEqual(entry.disabled, true, 'disabled preserved');
    assert.deepStrictEqual(entry.disabledTools, ['vz_web'], 'disabledTools preserved');
    assert.strictEqual(entry.env.EXA_API_KEY, 'exa-key-123', 'custom env preserved');
    assert.strictEqual(entry.env.VIBEZOO_LANG, 'ko', 'user VIBEZOO_LANG override preserved');
    assert.strictEqual(entry.env.VIBEZOO_VISION_URL, 'http://localhost:9000', 'custom env preserved');
    assert.strictEqual(entry.env.VIBEZOO_HOME, VIBEZOO_HOME, 'canonical env kept');
    // foreign 서버 무손상
    assert.deepStrictEqual(written.mcpServers['crow-memory'], seeded.mcpServers['crow-memory']);
  });

  await test('McpConfigService: cleanProjectMcp removes vibezoo, keeps others + empty mcpServers', () => {
    const svc = new McpConfigService();
    const root = path.join(SANDBOX, 'project');
    const mcpDir = path.join(root, '.roo');
    fs.mkdirSync(mcpDir, { recursive: true });
    fs.writeFileSync(path.join(mcpDir, 'mcp.json'), JSON.stringify({
      mcpServers: {
        vibezoo: { url: 'http://127.0.0.1:8080/sse' },
        other: { command: 'other.exe' },
      },
    }), 'utf-8');

    svc.cleanProjectMcp(root, 'vibezoo');

    const cleaned = readJson(path.join(mcpDir, 'mcp.json'));
    assert.ok(!('vibezoo' in cleaned.mcpServers), 'vibezoo key removed');
    assert.deepStrictEqual(cleaned.mcpServers.other, { command: 'other.exe' }, 'foreign project server kept');

    // 모두 제거돼도 mcpServers 키 유지
    svc.cleanProjectMcp(root, 'other');
    const emptied = readJson(path.join(mcpDir, 'mcp.json'));
    assert.deepStrictEqual(emptied.mcpServers, {}, 'mcpServers stays as empty object');
  });

  // ── ErrorCollection (B12) ─────────────────────────────────────────
  await test('ErrorCollection: normalizeTimestamp accepts epoch-ms, legacy epoch-s, ISO string (B12)', () => {
    const { normalizeTimestamp } = ErrorCollection;
    // epoch-ms
    assert.strictEqual(normalizeTimestamp(1700000000000), 1700000000000);
    // legacy epoch-s (< 1e11) → ms
    assert.strictEqual(normalizeTimestamp(1700000000), 1700000000000);
    // ISO string
    assert.strictEqual(normalizeTimestamp('2023-11-14T22:13:20.000Z'), Date.parse('2023-11-14T22:13:20.000Z'));
    // invalid → 0
    assert.strictEqual(normalizeTimestamp('not-a-date'), 0);
    assert.strictEqual(normalizeTimestamp(undefined), 0);
    assert.strictEqual(normalizeTimestamp(null), 0);
  });

  await test('ErrorCollection: resetErrorRegistry writes [] atomically (B12)', () => {
    const registryDir = path.join(process.env.VIBEZOO_HOME, '.vibezoo-errors');
    fs.mkdirSync(registryDir, { recursive: true });
    fs.writeFileSync(path.join(registryDir, 'registry.json'), JSON.stringify([{ id: 'abc' }]), 'utf-8');

    ErrorCollection.resetErrorRegistry();

    const raw = fs.readFileSync(path.join(registryDir, 'registry.json'), 'utf-8');
    assert.deepStrictEqual(JSON.parse(raw), []);
    assert.ok(noTempLeftovers(registryDir), 'no .tmp leftovers');
  });

  // ── ErrorDashboard (S-SEC3) ───────────────────────────────────────
  await test('ErrorDashboard: escapeHtml escapes all 5 entities (S-SEC3)', () => {
    assert.strictEqual(escapeHtml('&'), '&amp;');
    assert.strictEqual(escapeHtml('<'), '&lt;');
    assert.strictEqual(escapeHtml('>'), '&gt;');
    assert.strictEqual(escapeHtml('"'), '&quot;');
    assert.strictEqual(escapeHtml("'"), '&#39;');
    assert.strictEqual(escapeHtml('&<>"\''), '&amp;&lt;&gt;&quot;&#39;');
    assert.strictEqual(escapeHtml(null), '');
    assert.strictEqual(escapeHtml(undefined), '');
  });

  await test('ErrorDashboard: escapeHtml neutralizes <script> (S-SEC3)', () => {
    const malicious = '<script>alert("x")</script>';
    const escaped = escapeHtml(malicious);
    assert.ok(!escaped.includes('<'), 'no raw < after escaping');
    assert.ok(!escaped.includes('>'), 'no raw > after escaping');
    assert.ok(escaped.includes('&lt;script&gt;'));

    // 웹뷰 낸부 인라인 복사본도 수정되었는지 확인
    const dashboard = new ErrorDashboard();
    const html = dashboard.getHtml();
    assert.ok(html.includes(".replace(/&/g, '&amp;')"), 'webview inline escapeHtml must use full &amp; escaping');
    assert.ok(html.includes('&#39;'), 'webview inline escapeHtml must escape single quotes');
  });

  // ── VisualVibePanels (B13 / S-SEC3) ───────────────────────────────
  const uploadsDir = path.join(SANDBOX, '.vibezoo-uploads');
  const dzSessionPath = path.join(uploadsDir, 'dz_session.json');
  const latestPath = path.join(uploadsDir, 'latest.json');

  function assertDualUploadRecorded(fileName) {
    assert.ok(fs.existsSync(dzSessionPath), 'dz_session.json must be written');
    assert.ok(fs.existsSync(latestPath), 'latest.json must be written');

    const session = readJson(dzSessionPath);
    assert.strictEqual(session.action, 'upload');
    assert.ok(typeof session.started_at === 'number', 'started_at present');
    assert.ok(session.last_upload, 'last_upload present');
    assert.strictEqual(session.last_upload.file_name, fileName);
    assert.ok(Array.isArray(session.history) && session.history.length >= 1, 'history tracked');

    const latest = readJson(latestPath);
    assert.strictEqual(latest.file_name, fileName, 'latest.json mirrors last_upload.file_name');
    assert.ok(typeof latest.file_path === 'string' && latest.file_path.length > 0);
    assert.ok(typeof latest.timestamp === 'number');
    assert.ok(noTempLeftovers(uploadsDir), 'no .tmp leftovers in uploads dir');
  }

  await test('VisualVibePanels: handleDropzoneUpload writes BOTH dz_session.json and latest.json (B13)', async () => {
    const panels = new VisualVibePanels();
    const pngBase64 = 'data:image/png;base64,aGVsbG8=';
    await panels.handleDropzoneUpload('test.png', pngBase64, 'image/png');

    // file_name은 디스크에 저장된 안전한 이름(사본)을 기록 (원본 파일명 아님)
    const session = readJson(dzSessionPath);
    const recordedName = session.last_upload.file_name;
    assert.ok(/^upload_\d+\.png$/.test(recordedName), `unexpected recorded name: ${recordedName}`);

    assertDualUploadRecorded(recordedName);
    const latest = readJson(latestPath);
    assert.strictEqual(latest.mime_type, 'image/png');
    assert.ok(latest.size > 0);
  });

  await test('VisualVibePanels: handleLocalFileDrop writes BOTH json files and appends history (B13)', async () => {
    const panels = new VisualVibePanels();

    const before = fs.existsSync(dzSessionPath) ? readJson(dzSessionPath).history.length : 0;

    const srcFile = path.join(SANDBOX, 'source-drop.png');
    fs.writeFileSync(srcFile, 'fake-png-bytes');

    await panels.handleLocalFileDrop(srcFile, 'source-drop.png');

    const session = readJson(dzSessionPath);
    assert.strictEqual(session.history.length, before + 1, 'history grows by one');
    assertDualUploadRecorded(session.last_upload.file_name);
    assert.ok(fs.existsSync(session.last_upload.file_path), 'dropped file copied to cache dir');
    assert.strictEqual(readJson(latestPath).file_name, session.last_upload.file_name);
  });

  await test('VisualVibePanels: open_file_picker saves picker_<ts>_<name> with extension MIME (FIX-082)', async () => {
    const panels = new VisualVibePanels();
    const today = new Date();
    const dateDir = `${today.getFullYear()}-${String(today.getMonth() + 1).padStart(2, '0')}-${String(today.getDate()).padStart(2, '0')}`;

    const srcFile = path.join(SANDBOX, 'picked.png');
    fs.writeFileSync(srcFile, 'picked-image-bytes');
    openDialogResult = [vscodeMock.Uri.file(srcFile)];
    try {
      await panels.handleOpenFilePicker();
    } finally {
      openDialogResult = undefined;
    }

    const first = readJson(dzSessionPath).last_upload;
    assert.ok(/^picker_\d+_picked\.png$/.test(first.file_name), `unexpected picker name: ${first.file_name}`);
    assert.strictEqual(first.mime_type, 'image/png');
    assert.ok(fs.existsSync(first.file_path), `expected ${first.file_path}`);
    assert.strictEqual(path.dirname(first.file_path), path.join(uploadsDir, dateDir), 'saved under uploads/<date>/');
    assert.strictEqual(readJson(latestPath).file_name, first.file_name);

    // 두 번째 선택은 고유 이름을 받고, 확장자에 맞는 실제 MIME을 기록한다 (image/png 고정 금지)
    const jpgFile = path.join(SANDBOX, 'PHOTO.JPG');
    fs.writeFileSync(jpgFile, 'jpeg-bytes');
    openDialogResult = [vscodeMock.Uri.file(jpgFile)];
    try {
      await panels.handleOpenFilePicker();
    } finally {
      openDialogResult = undefined;
    }
    const second = readJson(dzSessionPath).last_upload;
    assert.ok(/^picker_\d+_PHOTO\.JPG$/.test(second.file_name), `unexpected picker name: ${second.file_name}`);
    assert.notStrictEqual(second.file_name, first.file_name, 'picker names are unique');
    assert.strictEqual(second.mime_type, 'image/jpeg');
    assert.ok(fs.existsSync(second.file_path));
  });

  await test('VisualVibePanels: screenshot render branch posts loadLatestScreenshot; canvasState ignored (B13)', () => {
    const panels = new VisualVibePanels();
    try {
      panels.openWhiteboard();
      const panel = lastWebviewPanel;
      const onMessage = panel.handlers[0];
      onMessage({ type: 'ready' });

      // 스크린샷 렌더 분기
      panels.handleWhiteboardFileChange({
        _source: 'mcp',
        type: 'screenshot',
        image: 'data:image/png;base64,QUJD',
        width: 100,
        height: 100,
      });
      assert.strictEqual(panel.messages.length, 1);
      assert.strictEqual(panel.messages[0].type, 'loadLatestScreenshot');
      assert.strictEqual(panel.messages[0].dataUrl, 'data:image/png;base64,QUJD');

      // canvasState 에코는 무시
      panels.handleWhiteboardFileChange({
        _source: 'canvasState',
        type: 'screenshot',
        image: 'data:image/png;base64,RUZH',
      });
      assert.strictEqual(panel.messages.length, 1, 'canvasState must be ignored');

      // 드로잉 명령은 draw 메시지로 전달
      panels.handleWhiteboardFileChange({
        _source: 'mcp',
        commands: [{ type: 'rect', props: { left: 1, top: 1, width: 10, height: 10 } }],
      });
      assert.strictEqual(panel.messages.length, 2);
      assert.strictEqual(panel.messages[1].type, 'draw');
      assert.strictEqual(panel.messages[1].mode, 'replace', 'draw uses replace semantics');
    } finally {
      panels.dispose();
    }
  });

  await test('VisualVibePanels: whiteboard html supports all 9 Fabric.js 5.3.1 types', () => {
    const panels = new VisualVibePanels();
    const html = panels.whiteboardHtml();
    for (const t of ['polygon', 'rect', 'circle', 'line', 'text', 'arrow', 'freehand', 'clear', 'image']) {
      assert.ok(html.includes(`case '${t}'`), `missing Fabric type handler: ${t}`);
    }
  });

  await test('VisualVibePanels: RTL dir/lang emitted for ar/he, LTR otherwise', () => {
    const panels = new VisualVibePanels();
    const saved = vscodeMock.env.language;
    try {
      for (const [lang, dir] of [['ar', 'rtl'], ['he', 'rtl'], ['ar-EG', 'rtl'], ['de', 'ltr'], ['en', 'ltr']]) {
        vscodeMock.env.language = lang;
        const wb = panels.whiteboardHtml();
        assert.ok(wb.includes(`dir="${dir}"`), `whiteboard dir=${dir} for ${lang}`);
        assert.ok(wb.includes(`lang="${lang}"`), `whiteboard lang attr for ${lang}`);
      }
    } finally {
      vscodeMock.env.language = saved;
    }
  });

  await test('VisualVibePanels: VZ_STRINGS script cannot break out of its script block', () => {
    const panels = new VisualVibePanels();
    const html = panels.dropzoneHtml();
    const m = html.match(/<script nonce="[A-Za-z0-9]+">const VZ_STRINGS = ([\s\S]*?)<\/script>/);
    assert.ok(m, 'VZ_STRINGS script block present in dropzone html');
    assert.ok(!/<\/script/i.test(m[1]), 'no premature </script> inside the JSON payload');
    // fmt() substitutes {0} exactly once: a value containing {0} is inserted literally.
    assert.ok(html.includes("split('{0}')"), 'single-pass fmt template present');
  });

  await test('VisualVibePanels: canvasRaster merges raster_base64 without clobbering commands (FIX-057)', () => {
    const wbPath = path.join(SANDBOX, '.vibezoo-whiteboard.json');
    const seedCommands = [{ type: 'rect', props: { left: 1, top: 2, width: 3, height: 4 } }];
    fs.writeFileSync(wbPath, JSON.stringify({
      _source: 'mcp',
      timestamp: 1234,
      commands: seedCommands,
      image: 'data:image/png;base64,FULLRES',
    }), 'utf-8');

    const panels = new VisualVibePanels();
    try {
      panels.openWhiteboard();
      const panel = lastWebviewPanel;
      assert.ok(panel && panel.handlers.length === 1, 'webview message handler registered');
      const send = panel.handlers[0];
      send({ type: 'ready' });

      const jpegUrl = 'data:image/jpeg;base64,/9j/4AAQSkZJRg==';
      send({
        type: 'canvasRaster', dataUrl: jpegUrl, width: 1280, height: 720,
        originLeft: 10, originTop: 20, scale: 2,
      });

      const state = readJson(wbPath);
      assert.strictEqual(state._writer, 'canvasRaster', 'self-write echo marker');
      assert.strictEqual(state.raster_base64, jpegUrl, 'raster lives in its own field');
      assert.strictEqual(state.width, 1280);
      assert.strictEqual(state.height, 720);
      assert.strictEqual(state.origin_left, 10);
      assert.strictEqual(state.origin_top, 20);
      assert.strictEqual(state.scale, 2);
      assert.ok(Number.isInteger(state.timestamp) && state.timestamp > 1e12, 'int64 ms timestamp');
      assert.deepStrictEqual(state.commands, seedCommands, 'vector commands preserved');
      assert.strictEqual(state.image, 'data:image/png;base64,FULLRES', 'full-res screenshot preserved');
      assert.strictEqual(state._source, 'mcp', 'original source preserved');
      assert.ok(noTempLeftovers(SANDBOX), 'atomic write leaves no temp leftovers');

      // 우리가 쓴 래스터 스냅샷은 감시 루프로 되돌아오지 않는다
      panels.handleWhiteboardFileChange(readJson(wbPath));
      assert.strictEqual(panel.messages.length, 0, 'own raster write must not echo to the webview');

      // Vector path must no longer touch the state file.
      const before = fs.readFileSync(wbPath, 'utf-8');
      send({ type: 'canvasState', commands: [{ type: 'rect', props: { left: 1, top: 1, width: 2, height: 2 } }] });
      assert.strictEqual(fs.readFileSync(wbPath, 'utf-8'), before, 'canvasState no longer writes the state file');

      const html = panels.whiteboardHtml();
      assert.ok(html.includes("type: 'canvasRaster'"), 'webview posts canvasRaster');
      assert.ok(html.includes('toDataURL('), 'webview rasterizes the canvas');
      assert.ok(html.includes('getActiveObjects'), 'deleteSelected removes all active objects');
    } finally {
      panels.dispose();
    }
  });

  await test('VisualVibePanels: capture is shell-free execFile with env-based path (S-SEC3/FUP-035)', () => {
    const src = fs.readFileSync(path.join(__dirname, '..', 'src', 'visual', 'VisualVibePanels.ts'), 'utf-8');
    assert.ok(src.includes('execFile(resolvePowerShellExecutable()'), 'must use execFile(resolvePowerShellExecutable())');
    assert.ok(!src.includes("execFile('powershell.exe'"), 'must not rely on bare powershell.exe');
    assert.ok(src.includes('VIBEZOO_TMP_PNG'), 'tmp path passed via env, not interpolated');
    assert.ok(src.includes('windowsHide: true'), 'windowsHide must be set');
    const noBareExec = src.replace(/execFile/g, '').match(/[^a-zA-Z.]exec\(/);
    assert.ok(!noBareExec, 'bare shell exec( must not be used');
  });

  // ── VisualVibePanels: FIX-018 drop-zone source validation ────────
  await test('VisualVibePanels: sanitizeDropFileName strips traversal and unsafe characters (FIX-018)', () => {
    const VVP = require('../out/visual/VisualVibePanels');
    const cache = path.join(SANDBOX, 'cache-check');
    assert.strictEqual(VVP.sanitizeDropFileName('../../evil.png'), 'evil.png');
    assert.strictEqual(VVP.sanitizeDropFileName('..\\..\\evil.png'), 'evil.png');
    assert.strictEqual(VVP.sanitizeDropFileName('C:\\Users\\x\\.ssh\\id_rsa'), 'id_rsa');
    assert.strictEqual(VVP.sanitizeDropFileName('a/b/c.png'), 'c.png');
    assert.strictEqual(VVP.sanitizeDropFileName('photo (1) & copy.png'), 'photo__1____copy.png');
    assert.strictEqual(VVP.sanitizeDropFileName('..'), '', 'dot-dot rejected');
    assert.strictEqual(VVP.sanitizeDropFileName('.'), '', 'dot rejected');
    assert.strictEqual(VVP.sanitizeDropFileName('..\\..'), '', 'windows dot-dot rejected');
    assert.strictEqual(VVP.sanitizeDropFileName('/'), '', 'empty basename rejected');
    assert.strictEqual(VVP.sanitizeDropFileName(''), '', 'empty name rejected');
    assert.strictEqual(VVP.sanitizeDropFileName(undefined), 'upload.bin', 'missing name falls back');
    assert.strictEqual(VVP.LOCAL_DROP_MAX_BYTES, 50 * 1024 * 1024, '50 MiB cap');

    assert.ok(VVP.isPathInsideDir(cache, path.join(cache, 'ok.png')));
    assert.ok(VVP.isPathInsideDir(cache, path.join(cache, 'sub', 'ok.png')));
    assert.ok(!VVP.isPathInsideDir(cache, path.join(cache, '..', 'evil.png')), 'traversal escapes rejected');
    assert.ok(!VVP.isPathInsideDir(cache, cache), 'cache dir itself is not inside');
    assert.ok(!VVP.isPathInsideDir(cache, path.join(SANDBOX, 'cache-check-evil', 'ok.png')), 'sibling prefix collision rejected');
  });

  await test('VisualVibePanels: isSensitiveSourcePath blocks credential and system dirs (FIX-018)', () => {
    const { isSensitiveSourcePath } = require('../out/visual/VisualVibePanels');
    assert.strictEqual(isSensitiveSourcePath('C:\\Users\\me\\.ssh\\id_rsa'), true);
    assert.strictEqual(isSensitiveSourcePath('C:/Users/me/.aws/credentials'), true);
    assert.strictEqual(isSensitiveSourcePath('C:\\Users\\me\\.gnupg\\pubring.kbx'), true);
    assert.strictEqual(isSensitiveSourcePath('C:\\Users\\me\\AppData\\Roaming\\Code\\User\\globalStorage\\state\\x.png'), true);
    assert.strictEqual(isSensitiveSourcePath('C:\\Windows\\System32\\config\\SAM'), true);
    assert.strictEqual(isSensitiveSourcePath('c:/windows/win.ini'), true);
    assert.strictEqual(isSensitiveSourcePath('D:\\Windows\\not-the-system-dir.png'), false, 'only C:\\Windows (or SystemRoot) blocked');
    assert.strictEqual(isSensitiveSourcePath(path.join(SANDBOX, 'Pictures', 'shot.png')), false);
    assert.strictEqual(isSensitiveSourcePath(path.join(SANDBOX, 'workspace', 'screenshot.png')), false);
  });

  await test('VisualVibePanels: handleLocalFileDrop rejects traversal names, sensitive/dir/oversized sources (FIX-018)', async () => {
    const { LOCAL_DROP_MAX_BYTES } = require('../out/visual/VisualVibePanels');
    const cacheDir = path.join(uploadsDir, todayDirName());
    const panels = new VisualVibePanels();
    try {
      panels.openDropzone();
      const panel = lastWebviewPanel;

      // 1) "../../evil.png" → cache 내부의 drop_<ts>_evil.png 로만 저장된다
      const srcFile = path.join(SANDBOX, 'traversal-source.png');
      fs.writeFileSync(srcFile, 'png-bytes');
      await panels.handleLocalFileDrop(srcFile, '../../evil.png');
      const recorded = readJson(dzSessionPath).last_upload;
      assert.ok(/^drop_\d+_evil\.png$/.test(recorded.file_name), `unexpected name: ${recorded.file_name}`);
      assert.strictEqual(path.dirname(recorded.file_path), cacheDir, 'saved inside the workspace cache dir');
      assert.ok(!fs.existsSync(path.join(cacheDir, '..', 'evil.png')), 'nothing written outside the cache dir');
      assert.ok(!fs.existsSync(path.join(uploadsDir, 'evil.png')));
      assert.strictEqual(recorded.mime_type, 'image/png');
      assert.ok(panel.messages.some((m) => m.type === 'uploadComplete'), 'success posted to dropzone');

      const cacheCount = () => fs.readdirSync(cacheDir).length;
      const countBefore = cacheCount();
      const reject = async (sp, name, pattern, label) => {
        panel.messages.length = 0;
        await panels.handleLocalFileDrop(sp, name);
        const err = panel.messages.find((m) => m.type === 'uploadError');
        assert.ok(err, `${label}: uploadError posted`);
        assert.ok(pattern.test(err.error), `${label}: unexpected error "${err.error}"`);
        assert.strictEqual(cacheCount(), countBefore, `${label}: nothing copied into the cache`);
        assert.strictEqual(readJson(dzSessionPath).last_upload.file_name, recorded.file_name, `${label}: upload registry untouched`);
      };

      // 2) 자격증명 디렉토리(.ssh) 소스 거부
      const sshDir = path.join(SANDBOX, '.ssh');
      fs.mkdirSync(sshDir, { recursive: true });
      const keyFile = path.join(sshDir, 'id_rsa');
      fs.writeFileSync(keyFile, 'PRIVATE');
      await reject(keyFile, 'id_rsa', /protected system or credential location/, 'sensitive source');

      // 3) 디렉토리는 일반 파일이 아니다 (use a non-sensitive dir so lstat check is exercised)
      const plainDir = path.join(SANDBOX, 'plain-dir');
      fs.mkdirSync(plainDir, { recursive: true });
      await reject(plainDir, 'dir.png', /not a regular file/, 'directory source');

      // 4) 존재하지 않는 소스
      await reject(path.join(SANDBOX, 'missing.png'), 'missing.png', /source file not found/, 'missing source');

      // 5) 50 MiB 초과 파일 거부
      const big = path.join(SANDBOX, 'big-drop.bin');
      fs.writeFileSync(big, '');
      fs.truncateSync(big, LOCAL_DROP_MAX_BYTES + 1);
      try {
        await reject(big, 'big.bin', /50 MB limit/, 'oversized source');
      } finally {
        fs.unlinkSync(big);
      }

      // 6) 빈/무효 파일명 거부
      await reject(srcFile, '..', /invalid file name/, 'invalid name');
    } finally {
      panels.dispose();
    }
  });

  // ── VisualVibePanels: FIX-072 per-panel CSP with local Fabric bundle ──
  await test('VisualVibePanels: whiteboard loads bundled fabric via webview URI with strict nonce CSP (FIX-072)', () => {
    const panels = new VisualVibePanels();
    try {
      panels.openWhiteboard();
      const html = lastWebviewPanel.webview.html;
      assert.ok(html.includes('fabric.min.js'), 'references bundled fabric.min.js');
      assert.ok(html.includes('vscode-webview:'), 'fabric URI is a webview URI (asWebviewUri)');
      assert.ok(!html.includes('cdnjs.cloudflare.com'), 'no Fabric CDN');
      assert.ok(!html.includes('cdn.jsdelivr.net'), 'whiteboard never references a CDN');
      const csp = extractCsp(html);
      assert.ok(csp.startsWith("default-src 'none'"), csp);
      assert.ok(!csp.includes("'unsafe-eval'"), `whiteboard CSP must not allow unsafe-eval: ${csp}`);
      assert.ok(!csp.includes('connect-src'), `whiteboard CSP must not allow connect-src: ${csp}`);
      assert.ok(!/connect-src[^;]*https:/.test(csp), 'no connect-src https:');
      const withoutCspSource = csp.split('https://*.vscode-cdn.net').join('');
      assert.ok(!withoutCspSource.includes('https:'), `whiteboard CSP must not allow other https origins: ${csp}`);
      assert.ok(csp.includes("script-src https://*.vscode-cdn.net 'nonce-"), `script-src = cspSource + nonce: ${csp}`);
      const nonce = extractNonce(csp);
      assert.ok(html.includes(`<script nonce="${nonce}" src="`), 'fabric script is nonce-tagged');
      const scriptTags = [...html.matchAll(/<script\b([^>]*)>/g)].map((m) => m[1]);
      assert.ok(scriptTags.length >= 2, 'fabric + inline scripts present');
      for (const attrs of scriptTags) {
        assert.ok(attrs.includes(`nonce="${nonce}"`), `every script tag carries the nonce: ${attrs}`);
      }
      const outsideScripts = html.replace(/<script[\s\S]*?<\/script>/g, '');
      assert.ok(!/\son[a-z]+\s*=/.test(outsideScripts), 'no inline event handler attributes (blocked by nonce CSP)');
    } finally {
      panels.dispose();
    }
  });

  await test('VisualVibePanels: dropzone CSP is nonce-only with no eval/connect and no inline handlers (FIX-018/072)', () => {
    const panels = new VisualVibePanels();
    const html = panels.dropzoneHtml();
    const csp = extractCsp(html);
    assert.ok(csp.startsWith("default-src 'none'; script-src 'nonce-"), csp);
    assert.ok(!csp.includes("'unsafe-eval'"), `dropzone CSP must not allow unsafe-eval: ${csp}`);
    assert.ok(!csp.includes('connect-src'), `dropzone CSP must not allow connect-src: ${csp}`);
    assert.ok(!/connect-src[^;]*https:/.test(csp), 'no connect-src https:');
    const withoutCspSource = csp.split('https://*.vscode-cdn.net').join('');
    assert.ok(!withoutCspSource.includes('https:'), `dropzone CSP must not allow other https origins: ${csp}`);
    const nonce = extractNonce(csp);
    const scriptTags = [...html.matchAll(/<script\b([^>]*)>/g)].map((m) => m[1]);
    assert.ok(scriptTags.length >= 2, 'VZ_STRINGS + main script present');
    for (const attrs of scriptTags) {
      assert.ok(attrs.includes(`nonce="${nonce}"`), `every script tag carries the nonce: ${attrs}`);
    }
    const outsideScripts = html.replace(/<script[\s\S]*?<\/script>/g, '');
    assert.ok(!/\son[a-z]+\s*=/.test(outsideScripts), 'no inline event handler attributes (blocked by nonce CSP)');
    assert.ok(!html.includes('cdnjs.cloudflare.com') && !html.includes('cdn.jsdelivr.net'), 'dropzone has no CDN references');
  });

  await test('VisualVibePanels: Diagram uses bundled local mermaid.min.js with strict CSP and DOMParser (FUP-022)', () => {
    const panels = new VisualVibePanels();
    const html = panels.diagramHtml('Flow');
    assert.ok(!html.includes('cdn.jsdelivr.net'), 'diagram must not load Mermaid from jsDelivr CDN');
    assert.ok(html.includes('mermaid.min.js'), 'diagram loads local bundled mermaid.min.js');
    assert.ok(html.includes("securityLevel: 'strict'"), 'mermaid uses securityLevel strict');
    assert.ok(html.includes('DOMParser'), 'diagram sanitizes SVG via DOMParser');
    assert.ok(!html.includes('container.innerHTML'), 'diagram does not assign raw innerHTML');
    const csp = extractCsp(html);
    assert.ok(csp.startsWith("default-src 'none'"), csp);
    assert.ok(csp.includes("'nonce-"), 'diagram inline script is nonce-gated');
    assert.ok(!csp.includes('jsdelivr'), `diagram CSP must not allow jsDelivr: ${csp}`);
    assert.ok(!csp.includes("'unsafe-eval'"), `diagram CSP must not allow unsafe-eval: ${csp}`);
    assert.ok(!csp.includes('connect-src'), `diagram CSP must not allow connect-src: ${csp}`);
    const mediaMermaid = path.join(__dirname, '..', 'media', 'mermaid.min.js');
    assert.ok(fs.existsSync(mediaMermaid), 'media/mermaid.min.js must exist');
    assert.ok(fs.statSync(mediaMermaid).size > 100000, 'media/mermaid.min.js must be a non-empty bundle');
    const preview = panels.uiPreviewHtml();
    assert.ok(!preview.includes('cdn.jsdelivr.net'), 'ui preview has no CDN');
    assert.ok(extractCsp(preview).includes("default-src 'none'"));
  });

  // ── VisualVibePanels: FIX-056 renderer ?? fallbacks ──────────────
  await test('VisualVibePanels: renderer ?? fallbacks preserve 0 and unify image/freehand fields (FIX-056)', () => {
    const panels = new VisualVibePanels();
    const html = panels.whiteboardHtml();
    assert.ok(!/(props|p)\.\w+\s*\|\|/.test(html), 'no || prop fallbacks remain in the webview renderer');
    const h = extractGeometryHelpers(html);

    // 0 좌표 보존 (|| 였다면 기본값으로 덮였다)
    assert.deepStrictEqual(h.vzLineGeometry({ x1: 0, y1: 0, x2: 0, y2: 50 }), { x1: 0, y1: 0, x2: 0, y2: 50 });
    assert.deepStrictEqual(h.vzLineGeometry({}), { x1: 0, y1: 0, x2: 200, y2: 200 });
    assert.deepStrictEqual(h.vzRectGeometry({ left: 0, top: 0, width: 0, height: 0 }), { left: 0, top: 0, width: 0, height: 0, rx: 0, ry: 0 });
    assert.deepStrictEqual(h.vzRectGeometry({}), { left: 100, top: 100, width: 200, height: 150, rx: 0, ry: 0 });
    assert.deepStrictEqual(h.vzCircleGeometry({ left: 0, top: 0, radius: 0 }), { left: 0, top: 0, radius: 0 });
    assert.deepStrictEqual(h.vzCircleGeometry({}), { left: 100, top: 100, radius: 80 });
    assert.deepStrictEqual(h.vzTextGeometry({ left: 0, top: 0, width: 0, fontSize: 0 }), { left: 0, top: 0, width: 0, fontSize: 0 });
    assert.deepStrictEqual(h.vzTextGeometry({}), { left: 100, top: 100, width: 300, fontSize: 20 });
    assert.deepStrictEqual(
      h.vzPolygonPoints({ points: [{ x: 0, y: 0 }, { x: 10, y: 0 }, { x: 0, y: 10 }] }),
      [{ x: 0, y: 0 }, { x: 10, y: 0 }, { x: 0, y: 10 }],
    );
    assert.deepStrictEqual(h.vzPolygonPoints({}), []);

    // image: url ?? src (native normalizes to src; renderer refuses non-data URIs)
    const dataUrl = 'data:image/png;base64,AA==';
    assert.strictEqual(h.vzImageSource({ src: dataUrl }), dataUrl);
    assert.strictEqual(h.vzImageSource({ url: dataUrl, src: 'data:image/png;base64,BB==' }), dataUrl);
    assert.strictEqual(h.vzImageSource({ url: '', src: dataUrl }), '', '?? does not fall through an empty string');
    assert.strictEqual(h.vzImageSource({ url: 'http://169.254.169.254/latest' }), '', 'non-data image URIs refused');
    assert.strictEqual(h.vzImageSource({ src: 'data:image/svg+xml;base64,AAA' }), '');

    // freehand: path ?? points (native normalizes freehand to points)
    assert.strictEqual(h.vzFreehandPath({ path: 'M 0 0 L 10 10' }), 'M 0 0 L 10 10');
    assert.strictEqual(h.vzFreehandPath({ points: [{ x: 0, y: 0 }, { x: 10, y: 0 }, { x: 10, y: 5 }] }), 'M 0 0 L 10 0 L 10 5');
    assert.strictEqual(h.vzFreehandPath({}), '');

    // arrowhead sits exactly on (x2, y2), preserving 0 coordinates
    const head = h.vzArrowHeadPoints(0, 0, 100, 0, 15);
    assert.strictEqual(head.length, 3);
    assert.deepStrictEqual(head[0], { x: 100, y: 0 });
    assert.ok(Math.abs(head[1].x - (100 - 15 * Math.cos(Math.PI / 6))) < 1e-9, 'head wing 1 x');
    assert.ok(Math.abs(head[1].y - 7.5) < 1e-9, 'head wing 1 y');
    assert.ok(Math.abs(head[2].y + 7.5) < 1e-9, 'head wing 2 y');

    // line/arrow/polygon no longer force left:0, top:0 onto Fabric objects
    assert.ok(!/left: props\.left \|\| 0/.test(html));
    assert.ok(!/left: 0,\s*\n\s*top: 0/.test(html));
  });

  // ── VisualVibePanels: FIX-057 ready queue ────────────────────────
  await test('VisualVibePanels: WebviewMessageQueue buffers until ready, flushes in order, resets (FIX-057)', () => {
    const { WebviewMessageQueue } = require('../out/visual/VisualVibePanels');
    const sent = [];
    const q = new WebviewMessageQueue((m) => sent.push(m));
    q.post({ type: 'draw', n: 1 });
    q.post({ type: 'draw', n: 2 });
    assert.strictEqual(sent.length, 0, 'nothing sent before ready');
    assert.strictEqual(q.ready, false);
    assert.strictEqual(q.pendingCount, 2);
    q.markReady();
    assert.strictEqual(q.ready, true);
    assert.deepStrictEqual(sent.map((m) => m.n), [1, 2], 'flushed in FIFO order');
    assert.strictEqual(q.pendingCount, 0);
    q.post({ type: 'draw', n: 3 });
    assert.deepStrictEqual(sent.map((m) => m.n), [1, 2, 3], 'post-ready messages go straight through');
    q.reset();
    assert.strictEqual(q.ready, false);
    q.post({ type: 'draw', n: 4 });
    assert.strictEqual(sent.length, 3, 'after reset messages buffer again');
    q.markReady();
    assert.deepStrictEqual(sent.map((m) => m.n), [1, 2, 3, 4]);
  });

  await test('VisualVibePanels: draw posted before ready flushes on ready; recreate resets dedupe (FIX-057)', () => {
    const panels = new VisualVibePanels();
    try {
      panels.openWhiteboard();
      const first = lastWebviewPanel;
      const commands = [{ type: 'rect', props: { left: 0, top: 0, width: 5, height: 5 } }];
      panels.handleWhiteboardFileChange({ _source: 'mcp', commands });
      assert.strictEqual(first.messages.length, 0, 'draw must wait for ready');
      first.handlers[0]({ type: 'ready' });
      assert.strictEqual(first.messages.length, 1, 'queued draw flushed on ready');
      assert.strictEqual(first.messages[0].type, 'draw');
      assert.strictEqual(first.messages[0].mode, 'replace');
      assert.deepStrictEqual(first.messages[0].commands[0].props, { left: 0, top: 0, width: 5, height: 5 });

      // 동일 명령 재전송은 해시로 억제
      panels.handleWhiteboardFileChange({ _source: 'mcp', commands });
      assert.strictEqual(first.messages.length, 1, 'duplicate commands are deduped');

      // 패널 재생성: ready/큐/해시 리셋 → 같은 명령도 다시 큐에 쌓이고 ready 후 전달된다
      panels.dispose();
      panels.openWhiteboard();
      const second = lastWebviewPanel;
      assert.notStrictEqual(second, first);
      panels.handleWhiteboardFileChange({ _source: 'mcp', commands });
      assert.strictEqual(second.messages.length, 0, 'recreated panel queues until ready');
      second.handlers[0]({ type: 'ready' });
      assert.strictEqual(second.messages.length, 1, 'same commands re-rendered after recreate');
      assert.strictEqual(second.messages[0].type, 'draw');
    } finally {
      panels.dispose();
    }
  });

  await test('VisualVibePanels: capture state with preserved commands still loads the screenshot; unreadable state is never clobbered (FIX-057)', () => {
    const wbPath = path.join(SANDBOX, '.vibezoo-whiteboard.json');
    const panels = new VisualVibePanels();
    try {
      panels.openWhiteboard();
      const panel = lastWebviewPanel;
      panel.handlers[0]({ type: 'ready' });

      // N15 native capture keeps the commands vector alongside the screenshot
      panels.handleWhiteboardFileChange({
        _source: 'mcp',
        type: 'screenshot',
        image: 'data:image/png;base64,Q0FQ',
        raster_base64: 'Q0FQ',
        width: 800,
        height: 600,
        commands: [{ type: 'rect', props: { left: 0, top: 0, width: 10, height: 10 } }],
      });
      assert.strictEqual(panel.messages.length, 1);
      assert.strictEqual(panel.messages[0].type, 'loadLatestScreenshot');
      assert.strictEqual(panel.messages[0].dataUrl, 'data:image/png;base64,Q0FQ');

      // 읽을 수 없는 상태 파일은 래스터 쓰기로 덮어쓰지 않는다
      fs.writeFileSync(wbPath, '{ not valid json', 'utf-8');
      panel.handlers[0]({
        type: 'canvasRaster', dataUrl: 'data:image/png;base64,QUJD', width: 10, height: 10,
      });
      assert.strictEqual(fs.readFileSync(wbPath, 'utf-8'), '{ not valid json', 'unreadable state preserved');
    } finally {
      panels.dispose();
    }
  });

  // ── VisualVibePanels: FIX-082 edge cases ─────────────────────────
  await test('VisualVibePanels: createSerialQueue serializes IPC tasks and isolates failures (FIX-082)', async () => {
    const { createSerialQueue } = require('../out/visual/VisualVibePanels');
    const enqueue = createSerialQueue();
    const events = [];
    const first = enqueue(async () => {
      events.push('a-start');
      await new Promise((r) => setTimeout(r, 25));
      events.push('a-end');
      throw new Error('boom');
    });
    const second = enqueue(async () => {
      events.push('b-start');
      events.push('b-end');
    });
    await first;
    await second;
    assert.deepStrictEqual(events, ['a-start', 'a-end', 'b-start', 'b-end'], 'strict FIFO, failure contained');
  });

  await test('VisualVibePanels: screenclip polls the clipboard instead of Start-Process -Wait (FIX-082)', () => {
    const { buildScreenclipScript } = require('../out/visual/VisualVibePanels');
    const script = buildScreenclipScript();
    assert.ok(script.includes("Start-Process 'ms-screenclip:'"), 'launches the snipping overlay');
    assert.ok(!script.includes('-Wait'), 'must not rely on -Wait (UWP launcher exits immediately)');
    assert.ok(script.includes('(Get-Date).AddSeconds(30)'), '30s deadline');
    assert.ok(script.includes('Start-Sleep -Milliseconds 250'), 'polling loop present');
    assert.ok(script.includes('[System.Windows.Forms.Clipboard]::GetImage()'), 'polls the clipboard image');
    assert.ok(script.includes('$env:VIBEZOO_TMP_PNG'), 'tmp path comes from env');
    // source-level guarantees kept from S-SEC3
    const src = fs.readFileSync(path.join(__dirname, '..', 'src', 'visual', 'VisualVibePanels.ts'), 'utf-8');
    assert.ok(src.includes('buildScreenclipScript()'), 'capture uses the polling script');
  });

  await test('VisualVibePanels: webview text-edit guard, replace render and viewport re-framing (FIX-057/082)', () => {
    const panels = new VisualVibePanels();
    const html = panels.whiteboardHtml();
    assert.ok(html.includes('activeObj instanceof fabric.Textbox && activeObj.isEditing'), 'Backspace guard for editing Textbox');
    assert.ok(html.includes('setViewportTransform'), 'viewport re-framing after draw');
    assert.ok(html.includes('ensureContentVisible'), 'zoom/pan when content is outside the viewport');
    assert.ok(html.includes('canvas.clear()'), 'draw replaces the canvas deterministically');
  });

  await test('VisualVibePanels: every generated webview inline script parses as valid JS', () => {
    const panels = new VisualVibePanels();
    const pages = {
      whiteboard: panels.whiteboardHtml(),
      dropzone: panels.dropzoneHtml(),
      uiPreview: panels.uiPreviewHtml(),
      diagram: panels.diagramHtml('flow'),
    };
    for (const [name, html] of Object.entries(pages)) {
      const scripts = [...html.matchAll(/<script\b[^>]*>([\s\S]*?)<\/script>/g)]
        .map((m) => m[1])
        .filter((s) => s.trim().length > 0);
      assert.ok(scripts.length >= 1, `${name}: inline script present`);
      for (const body of scripts) {
        // Fabric.js / acquireVsCodeApi are runtime globals; this checks parse validity only.
        new Function(body);
      }
    }
  });

  await test('VisualVibePanels: activate subscribes to workspace folder changes and re-arms IPC watches (FIX-082)', () => {
    const { workspaceKey } = require('../out/shared/workspaceKey');
    const panels = new VisualVibePanels();
    const origFolders = vscodeMock.workspace.workspaceFolders;
    try {
      const before = workspaceFolderChangeListeners.length;
      panels.activate();
      assert.ok(workspaceFolderChangeListeners.length > before, 'onDidChangeWorkspaceFolders subscribed');
      const wsA = path.join(SANDBOX, 'ws-multiroot-a');
      fs.mkdirSync(wsA, { recursive: true });
      vscodeMock.workspace.workspaceFolders = [{ uri: { fsPath: wsA } }];
      workspaceFolderChangeListeners[before]();
      const expected = path.join(VIBEZOO_HOME, 'workspaces', workspaceKey(wsA), 'whiteboard.json');
      assert.ok(Array.isArray(panels._watchPaths), 'watch paths tracked');
      assert.ok(panels._watchPaths.includes(expected), `watch path recomputed for new workspace: ${JSON.stringify(panels._watchPaths)}`);
      assert.ok(panels._watchPaths.some((p) => p.endsWith('dropzone-action.json')), 'all IPC files re-watched');
    } finally {
      vscodeMock.workspace.workspaceFolders = origFolders;
      panels.dispose();
    }
  });

  await test('VisualVibePanels: dropzone bundle keys exist in all locales (FIX-018/072)', () => {
    const l10nDir = path.join(__dirname, '..', 'l10n');
    const en = readJson(path.join(l10nDir, 'bundle.l10n.json'));
    for (const key of [
      'Drop rejected: invalid file name.',
      'Drop rejected: destination escapes the upload cache.',
      'Drop rejected: source file not found.',
      'Drop rejected: source is not a regular file.',
      'Drop rejected: protected system or credential location.',
      'Drop rejected: file exceeds the 50 MB limit.',
      'The bundled Fabric.js file could not be loaded. Reinstall the VibeZoo extension.',
    ]) {
      assert.ok(key in en, `missing EN bundle key: ${key}`);
    }
    assert.ok(!('Please check your internet connection or if the CDN is blocked.' in en), 'stale CDN message removed');
    const ko = readJson(path.join(l10nDir, 'bundle.l10n.ko.json'));
    assert.ok(ko['Drop rejected: invalid file name.'].includes('드롭 거부됨'));
  });

  // ── TemplateStore (VSIX template path fix) ────────────────────────
  await test('TemplateStore: resolves templates from <extensionPath>/templates and copies without overwriting', () => {
    const { resolveTemplatePath, ensureWorkspaceTemplates } = require('../out/platform/TemplateStore');
    const extPath = path.join(SANDBOX, 'fake-extension');
    const resolved = resolveTemplatePath(extPath, '.yoloignore');
    assert.strictEqual(resolved, path.join(extPath, 'templates', '.yoloignore'));
    assert.ok(!resolved.includes('..'), 'template path must stay inside the extension');

    // Bundled templates ship inside extension/templates (VSIX must include them).
    const extRoot = path.join(__dirname, '..');
    for (const rel of ['.yoloignore', path.join('.zoo', 'config.json'), 'vscode-settings.json']) {
      assert.ok(fs.existsSync(path.join(extRoot, 'templates', rel)), `extension/templates/${rel} is missing`);
    }

    fs.mkdirSync(path.join(extPath, 'templates', '.zoo'), { recursive: true });
    fs.writeFileSync(path.join(extPath, 'templates', '.yoloignore'), '**/.env\n', 'utf8');
    fs.writeFileSync(path.join(extPath, 'templates', '.zoo', 'config.json'), '{"version":2}', 'utf8');
    fs.writeFileSync(path.join(extPath, 'templates', 'vscode-settings.json'), '{}', 'utf8');

    const ws = path.join(SANDBOX, 'ws-templates');
    fs.mkdirSync(ws, { recursive: true });
    const copied = ensureWorkspaceTemplates(ws, extPath);
    assert.strictEqual(copied.length, 3, 'all three starter files copied');
    assert.ok(fs.existsSync(path.join(ws, '.yoloignore')));
    assert.ok(fs.existsSync(path.join(ws, '.zoo', 'config.json')));
    assert.ok(fs.existsSync(path.join(ws, '.vscode', 'settings.json')));

    fs.writeFileSync(path.join(ws, '.yoloignore'), 'custom', 'utf8');
    const copiedAgain = ensureWorkspaceTemplates(ws, extPath);
    assert.strictEqual(copiedAgain.length, 0, 'existing files are never overwritten');
    assert.strictEqual(fs.readFileSync(path.join(ws, '.yoloignore'), 'utf8'), 'custom');
  });

  // ── FirstRunNotice (install-gated ready toast + help action) ──────
  function makeGlobalState(initial = {}) {
    const store = new Map(Object.entries(initial));
    return {
      get: (k, def) => (store.has(k) ? store.get(k) : def),
      update: async (k, v) => { store.set(k, v); },
    };
  }

  await test('FirstRunNotice: failed install shows Install Native Binary action that runs vibezoo.installNative', async () => {
    const { showFirstRunNotice } = require('../out/ui/FirstRunNotice');
    const errors = [];
    const infos = [];
    const execs = [];
    const origErr = vscodeMock.window.showErrorMessage;
    const origInfo = vscodeMock.window.showInformationMessage;
    const origExec = vscodeMock.commands.executeCommand;
    vscodeMock.window.showErrorMessage = async (msg, ...actions) => { errors.push(actions); return actions[0]; };
    vscodeMock.window.showInformationMessage = async (msg, ...actions) => { infos.push(actions); return undefined; };
    vscodeMock.commands.executeCommand = async (cmd) => { execs.push(cmd); };
    try {
      const outcome = await showFirstRunNotice({ globalState: makeGlobalState() }, false);
      assert.strictEqual(outcome, 'install-failed');
      assert.strictEqual(infos.length, 0, 'ready toast must not show when install failed');
      assert.strictEqual(errors.length, 1);
      assert.ok(errors[0].includes('Install Native Binary'), 'error action label');
      assert.deepStrictEqual(execs, ['vibezoo.installNative'], 'choosing the action runs the install command');
    } finally {
      vscodeMock.window.showErrorMessage = origErr;
      vscodeMock.window.showInformationMessage = origInfo;
      vscodeMock.commands.executeCommand = origExec;
    }
  });

  await test('FirstRunNotice: install failure uses the POSIX native binary name on Linux', async () => {
    const { showFirstRunNotice } = require('../out/ui/FirstRunNotice');
    const messages = [];
    const origErr = vscodeMock.window.showErrorMessage;
    vscodeMock.window.showErrorMessage = async (msg) => { messages.push(msg); };
    try {
      await withPlatform('linux', async () => {
        const outcome = await showFirstRunNotice({ globalState: makeGlobalState() }, false);
        assert.strictEqual(outcome, 'install-failed');
      });
      assert.strictEqual(messages.length, 1);
      assert.ok(messages[0].includes('install vibezoo.'), messages[0]);
      assert.ok(!messages[0].includes('vibezoo.exe'), messages[0]);
    } finally {
      vscodeMock.window.showErrorMessage = origErr;
    }
  });

  await test('FirstRunNotice: ready toast only after install success, shown once, View Help runs vibezoo.showHelp', async () => {
    const { showFirstRunNotice } = require('../out/ui/FirstRunNotice');
    const state = makeGlobalState();
    const infos = [];
    const execs = [];
    const origInfo = vscodeMock.window.showInformationMessage;
    const origExec = vscodeMock.commands.executeCommand;
    vscodeMock.window.showInformationMessage = async (msg, ...actions) => { infos.push(actions); return actions[0]; };
    vscodeMock.commands.executeCommand = async (cmd) => { execs.push(cmd); };
    try {
      const first = await showFirstRunNotice({ globalState: state }, true);
      assert.strictEqual(first, 'ready');
      assert.strictEqual(infos.length, 1);
      assert.ok(infos[0].includes('View Help'));
      assert.deepStrictEqual(execs, ['vibezoo.showHelp'], 'chosen action title maps to showHelp');
      assert.strictEqual(state.get('vibezoo.welcomeShown'), true);

      const second = await showFirstRunNotice({ globalState: state }, true);
      assert.strictEqual(second, 'already-shown');
      assert.strictEqual(infos.length, 1, 'ready toast is shown once');
    } finally {
      vscodeMock.window.showInformationMessage = origInfo;
      vscodeMock.commands.executeCommand = origExec;
    }

    // Regression: the old Korean-literal button comparison must not come back.
    const extSrc = fs.readFileSync(path.join(__dirname, '..', 'src', 'extension.ts'), 'utf-8');
    assert.ok(!extSrc.includes('Help 보기'), 'extension.ts must not compare against a Korean button literal');
  });

  // ── Manifest + NLS integrity ──────────────────────────────────────
  await test('Manifest: commands have NLS keys, no orphan NLS keys, locales match EN', () => {
    const root = path.join(__dirname, '..');
    const pkg = JSON.parse(fs.readFileSync(path.join(root, 'package.json'), 'utf-8'));
    const en = JSON.parse(fs.readFileSync(path.join(root, 'package.nls.json'), 'utf-8'));
    const refs = new Set([...JSON.stringify(pkg).matchAll(/%([^%]+)%/g)].map((m) => m[1]));

    for (const c of pkg.contributes.commands) {
      const key = String(c.title).replace(/^%|%$/g, '');
      assert.ok(key in en, `command ${c.command} title key missing in package.nls.json: ${key}`);
    }
    for (const key of refs) assert.ok(key in en, `missing EN NLS key: ${key}`);
    for (const key of Object.keys(en)) assert.ok(refs.has(key), `orphan EN NLS key: ${key}`);

    assert.ok(pkg.contributes.commands.some((c) => c.command === 'vibezoo.showHelp'), 'showHelp in contributes.commands');
    assert.ok(pkg.os.includes(process.platform), `current platform ${process.platform} must be supported`);
    assert.strictEqual(pkg.version, '0.17.0');
    assert.strictEqual(pkg.displayName, 'VibeZoo');
    assert.ok(pkg.description.length <= 128, `description too long: ${pkg.description.length}`);

    const locales = fs.readdirSync(root).filter((f) => /^package\.nls\..+\.json$/.test(f));
    assert.strictEqual(locales.length, 19, '19 locale files');
    const enKeys = Object.keys(en).sort();
    for (const f of locales) {
      const loc = JSON.parse(fs.readFileSync(path.join(root, f), 'utf-8'));
      assert.deepStrictEqual(Object.keys(loc).sort(), enKeys, `${f} key set differs from EN`);
    }

    const ko = JSON.parse(fs.readFileSync(path.join(root, 'package.nls.ko.json'), 'utf-8'));
    assert.ok(ko['vibezoo.installNative.title'].includes('네이티브 바이너리 설치'));
    assert.ok(ko['vibezoo.binary.path.description'].includes('vibezoo.exe'));
    assert.ok(ko['vibezoo.showHelp.title'].includes('도움말'));
  });

  // \u2500\u2500 NativeBinaryManager: --workspace/--zoo-settings pass-through \u2500
  await test('NativeBinaryManager: doInstall + runDoctor pass --zoo-settings and --workspace', async () => {
    const cp = require('child_process');
    const calls = [];
    const origExecFile = cp.execFile;
    cp.execFile = (binary, args, options, cb) => {
      calls.push({ binary, args });
      const callback = typeof options === 'function' ? options : cb;
      const payload = args.includes('doctor')
        ? JSON.stringify({ overall: 'healthy', checks: [] })
        : JSON.stringify({ status: 'installed', errors: [] });
      process.nextTick(() => callback(null, payload, ''));
    };
    const origFolders = vscodeMock.workspace.workspaceFolders;
    try {
      const binDir = path.join(VIBEZOO_HOME, 'bin');
      fs.mkdirSync(binDir, { recursive: true });
      const exe = path.join(binDir, EXE_NAME);
      if (!fs.existsSync(exe)) fs.writeFileSync(exe, 'stub');
      const wsRoot = path.join(SANDBOX, 'ws-root');
      fs.mkdirSync(wsRoot, { recursive: true });
      vscodeMock.workspace.workspaceFolders = [{ uri: { fsPath: wsRoot } }];
      const modPath = require.resolve('../out/native/NativeBinaryManager');
      delete require.cache[modPath];
      const { NativeBinaryManager } = require('../out/native/NativeBinaryManager');
      const mgr = new NativeBinaryManager({
        extensionPath: path.join(__dirname, '..'),
        extensionMode: vscodeMock.ExtensionMode.Production,
      });
      const report = await mgr.runDoctor(true);
      assert.ok(report && report.overall === 'healthy', 'runDoctor returns parsed JSON');
      const doctorCall = calls.find((c) => c.args[0] === 'doctor');
      assert.ok(doctorCall, 'doctor invoked');
      const wsIdx = doctorCall.args.indexOf('--workspace');
      assert.ok(wsIdx > 0 && doctorCall.args[wsIdx + 1] === wsRoot, '--workspace <workspaceFolders[0]> passed');
      const zsIdx = doctorCall.args.indexOf('--zoo-settings');
      assert.ok(zsIdx > 0, 'doctor --zoo-settings passed');
      assert.strictEqual(doctorCall.args[zsIdx + 1], getGlobalMcpSettingsPath(), 'doctor settings path matches VscodePaths');

      const ok = await mgr.ensureInstalledAndConfigured();
      assert.strictEqual(ok, true, 'doInstall succeeds with mocked JSON');
      const installCall = calls.find((c) => c.args[0] === 'install');
      assert.ok(installCall, 'install invoked');
      const izIdx = installCall.args.indexOf('--zoo-settings');
      assert.ok(izIdx > 0 && installCall.args[izIdx + 1] === getGlobalMcpSettingsPath(), 'install --zoo-settings passed');
      assert.deepStrictEqual(installCall.args.slice(0, 3), ['install', '--tools', 'zoo-code']);
    } finally {
      vscodeMock.workspace.workspaceFolders = origFolders;
      cp.execFile = origExecFile;
    }
  });

  // ── FIX-070 McpConfigService safety ────────────────────────────────
  await test('McpConfigService: refuses to overwrite unparseable mcp_settings.json', () => {
    const svc = new McpConfigService();
    const globalPath = getGlobalMcpSettingsPath();
    const dir = path.dirname(globalPath);
    fs.mkdirSync(dir, { recursive: true });
    const broken = '{ "mcpServers": { "other": { "command": "x" ';
    fs.writeFileSync(globalPath, broken, 'utf-8');
    const baksBefore = fs.readdirSync(dir).filter((f) => f.startsWith('mcp_settings.json.bak.')).length;

    assert.throws(() => svc.writeGlobalMcp(), /refusing to overwrite/i);
    assert.strictEqual(fs.readFileSync(globalPath, 'utf-8'), broken, 'broken file must stay untouched');
    const baksAfter = fs.readdirSync(dir).filter((f) => f.startsWith('mcp_settings.json.bak.')).length;
    assert.strictEqual(baksAfter, baksBefore, 'refused write creates no backup/rewrite');
    fs.unlinkSync(globalPath);
  });

  await test('McpConfigService: preserves other servers + top-level keys, creates .bak, merges alwaysAllow', () => {
    const svc = new McpConfigService();
    const globalPath = getGlobalMcpSettingsPath();
    const dir = path.dirname(globalPath);
    fs.mkdirSync(dir, { recursive: true });
    const seeded = {
      customKey: { keep: true },
      mcpServers: {
        'other-server': { command: 'other.exe', args: ['x'] },
        vibezoo: {
          command: 'old-path',
          args: ['serve-stdio'],
          alwaysAllow: ['vz_code_graph', 'vz_web', 'search_codebase', 'my_custom_tool'],
          disabled: true,
        },
      },
    };
    fs.writeFileSync(globalPath, JSON.stringify(seeded, null, 2), 'utf-8');
    const baksBefore = fs.readdirSync(dir).filter((f) => f.startsWith('mcp_settings.json.bak.')).length;

    svc.writeGlobalMcp();

    const written = readJson(globalPath);
    assert.deepStrictEqual(written.customKey, { keep: true }, 'top-level custom key preserved');
    assert.deepStrictEqual(written.mcpServers['other-server'], seeded.mcpServers['other-server'], 'other server preserved');
    const entry = written.mcpServers.vibezoo;
    assert.deepStrictEqual(
      entry.alwaysAllow,
      ['vz_code_graph', 'vz_web', 'my_custom_tool'],
      'non-retired user entries kept, retired purged, vz_code_graph present',
    );
    assert.strictEqual(entry.disabled, true, 'disabled preserved');
    const baksAfter = fs.readdirSync(dir).filter((f) => f.startsWith('mcp_settings.json.bak.')).length;
    assert.strictEqual(baksAfter, baksBefore + 1, '.bak.<timestamp> created before write');
    assert.ok(noTempLeftovers(dir), 'atomic write leaves no temp leftovers');

    const mtimeAfterFirst = fs.statSync(globalPath).mtimeMs;
    svc.writeGlobalMcp(); // identical content — must skip write entirely (Zoo Code lock contention)
    const baksAfterSecond = fs.readdirSync(dir).filter((f) => f.startsWith('mcp_settings.json.bak.')).length;
    assert.strictEqual(baksAfterSecond, baksAfter, 'identical second write creates no extra .bak');
    assert.strictEqual(fs.statSync(globalPath).mtimeMs, mtimeAfterFirst, 'identical second write does not touch mtime');
  });

  await test('McpConfigService: buildDefaultDefinition uses resolver binary path (vibezoo.binary.path)', () => {
    const mod = require('../out/mcp/McpConfigService');
    const svc = new mod.McpConfigService();
    const globalPath = getGlobalMcpSettingsPath();
    fs.mkdirSync(path.dirname(globalPath), { recursive: true });
    if (fs.existsSync(globalPath)) fs.unlinkSync(globalPath);
    mod.setMcpBinaryPathResolver(() => '/custom/bin/vibezoo.exe');
    try {
      svc.writeGlobalMcp();
      const written = readJson(globalPath);
      assert.strictEqual(written.mcpServers.vibezoo.command, '/custom/bin/vibezoo.exe', 'resolver path used as command');
      assert.strictEqual(written.mcpServers.vibezoo.env.VIBEZOO_HOME, VIBEZOO_HOME, 'VIBEZOO_HOME env still set');
    } finally {
      mod.setMcpBinaryPathResolver(undefined);
    }
    if (fs.existsSync(globalPath)) fs.unlinkSync(globalPath);
  });

  // ── FIX-019 YoctoManager ───────────────────────────────────────────
  await test('YoctoManager: snapshots pre-save disk bytes; instantRewind restores v0 after v1 save', async () => {
    const { YoctoManager: YoctoManagerClass } = require('../out/safety/YoctoManager');
    const wsDir = path.join(SANDBOX, 'ws-yocto');
    fs.mkdirSync(wsDir, { recursive: true });
    const target = path.join(wsDir, 'app.ts');
    fs.writeFileSync(target, 'v0', 'utf-8');
    const origFolders = vscodeMock.workspace.workspaceFolders;
    vscodeMock.workspace.workspaceFolders = [{ uri: vscodeMock.Uri.file(wsDir), name: 'ws-yocto', index: 0 }];
    const listenerCountBefore = saveDocumentListeners.length;
    const ym = new YoctoManagerClass();
    try {
      ym.activate({ subscriptions: [] });
      assert.strictEqual(saveDocumentListeners.length, listenerCountBefore + 1, 'onWillSaveTextDocument registered synchronously');
      const listener = saveDocumentListeners[saveDocumentListeners.length - 1];
      const waits = [];
      const doc = { uri: vscodeMock.Uri.file(target), getText: () => 'v1', isUntitled: false };
      listener({ document: doc, waitUntil: (p) => waits.push(p) });
      assert.strictEqual(waits.length, 1, 'backup scheduled via e.waitUntil');
      await Promise.all(waits);
      // VS Code writes the saved buffer to disk after waitUntil resolves
      fs.writeFileSync(target, 'v1', 'utf-8');

      const result = await ym.instantRewind();
      assert.strictEqual(result.restoredFiles, 1);
      assert.strictEqual(result.totalFiles, 1);
      assert.strictEqual(fs.readFileSync(target, 'utf-8'), 'v0', 'rewind restores pre-save disk bytes');
    } finally {
      ym.dispose();
      vscodeMock.workspace.workspaceFolders = origFolders;
    }
  });

  await test('YoctoManager: refuses workspace-external paths for backup and restore', async () => {
    const { YoctoManager: YoctoManagerClass } = require('../out/safety/YoctoManager');
    const wsDir = path.join(SANDBOX, 'ws-yocto-boundary');
    const outsideDir = path.join(SANDBOX, 'outside-yocto');
    fs.mkdirSync(wsDir, { recursive: true });
    fs.mkdirSync(outsideDir, { recursive: true });
    const outsideFile = path.join(outsideDir, 'secret.txt');
    fs.writeFileSync(outsideFile, 'x0', 'utf-8');
    const insideFile = path.join(wsDir, 'b.ts');
    fs.writeFileSync(insideFile, 'b0', 'utf-8');
    const origFolders = vscodeMock.workspace.workspaceFolders;
    vscodeMock.workspace.workspaceFolders = [{ uri: vscodeMock.Uri.file(wsDir), name: 'ws-yocto-boundary', index: 0 }];
    const ym = new YoctoManagerClass();
    try {
      ym.activate({ subscriptions: [] });
      await ym.executeDirectBackup({ uri: vscodeMock.Uri.file(outsideFile), getText: () => 'x1', isUntitled: false });
      await assert.rejects(() => ym.instantRewind(), /No snapshot to rewind/);
      assert.strictEqual(fs.readFileSync(outsideFile, 'utf-8'), 'x0', 'outside file never snapshotted or rewritten');

      await ym.executeDirectBackup({ uri: vscodeMock.Uri.file(insideFile), getText: () => 'b1', isUntitled: false });
      fs.writeFileSync(insideFile, 'b1', 'utf-8');

      // snapshot target now outside the current workspace → restore must be refused
      const otherWs = path.join(SANDBOX, 'ws-yocto-other');
      fs.mkdirSync(otherWs, { recursive: true });
      vscodeMock.workspace.workspaceFolders = [{ uri: vscodeMock.Uri.file(otherWs), name: 'ws-yocto-other', index: 0 }];
      await assert.rejects(() => ym.instantRewind(), /outside the workspace/);
      assert.strictEqual(fs.readFileSync(insideFile, 'utf-8'), 'b1', 'file untouched when target is outside the workspace');
    } finally {
      ym.dispose();
      vscodeMock.workspace.workspaceFolders = origFolders;
    }
  });

  await test('YoctoManager: ingests vz_refactor .bak files so AI disk edits can be rewound', async () => {
    const crypto = require('crypto');
    const { YoctoManager: YoctoManagerClass } = require('../out/safety/YoctoManager');
    const wsDir = path.join(SANDBOX, 'ws-yocto-ai');
    fs.mkdirSync(path.join(wsDir, 'src'), { recursive: true });
    const target = path.join(wsDir, 'src', 'ai.ts');
    fs.writeFileSync(target, 'before-ai', 'utf-8');
    const hash12 = crypto.createHash('sha256').update('src/ai.ts').digest('hex').slice(0, 12);
    const backupDir = path.join(SANDBOX, '.vibezoo-backup', '2026-12-30');
    fs.mkdirSync(backupDir, { recursive: true });
    const backupFile = path.join(backupDir, `12-00-00_ai_${hash12}.ts_123456.bak`);
    fs.writeFileSync(backupFile, 'before-ai', 'utf-8');
    const origFolders = vscodeMock.workspace.workspaceFolders;
    vscodeMock.workspace.workspaceFolders = [{ uri: vscodeMock.Uri.file(wsDir), name: 'ws-yocto-ai', index: 0 }];
    const ym = new YoctoManagerClass();
    try {
      ym.activate({ subscriptions: [] });
      fs.writeFileSync(target, 'after-ai', 'utf-8'); // native refactor already rewrote the file
      const ingested = await ym.ingestAiBackup(backupFile);
      assert.strictEqual(ingested, true, 'backup file mapped back to workspace source');
      const result = await ym.instantRewind();
      assert.strictEqual(result.restoredFiles, 1);
      assert.strictEqual(fs.readFileSync(target, 'utf-8'), 'before-ai');
    } finally {
      ym.dispose();
      vscodeMock.workspace.workspaceFolders = origFolders;
    }
  });

  // ── FIX-020 NativeBinaryManager ────────────────────────────────────
  await test('NativeBinaryManager: pickInstallSourceBinary priority configured > bundle > dev > installed', () => {
    const { pickInstallSourceBinary } = require('../out/native/NativeBinaryManager');
    const existing = new Set(['/cfg/vibezoo.exe', '/bundle/vibezoo.exe', '/dev/vibezoo.exe', '/installed/vibezoo.exe']);
    const isFile = (p) => existing.has(p);
    const paths = {
      configured: '/cfg/vibezoo.exe',
      bundled: '/bundle/vibezoo.exe',
      devBuild: '/dev/vibezoo.exe',
      installed: '/installed/vibezoo.exe',
    };
    assert.strictEqual(pickInstallSourceBinary(paths, isFile), '/cfg/vibezoo.exe');
    existing.delete('/cfg/vibezoo.exe');
    assert.strictEqual(pickInstallSourceBinary(paths, isFile), '/bundle/vibezoo.exe');
    existing.delete('/bundle/vibezoo.exe');
    assert.strictEqual(pickInstallSourceBinary(paths, isFile), '/dev/vibezoo.exe');
    existing.delete('/dev/vibezoo.exe');
    existing.add(' /installed/vibezoo.exe ');
    assert.strictEqual(pickInstallSourceBinary(paths, isFile), '/installed/vibezoo.exe', 'trimmed path accepted');
    assert.strictEqual(pickInstallSourceBinary({ configured: '  ', bundled: null, installed: '/missing' }, isFile), null);
  });

  await test('NativeBinaryManager: bundle beats installed; exit-1 failed JSON fails doInstall/markAutoFix', async () => {
    const cp = require('child_process');
    const origExecFile = cp.execFile;
    const calls = [];
    let mode = 'ok';
    cp.execFile = (binary, args, options, cb) => {
      calls.push({ binary, args });
      const callback = typeof options === 'function' ? options : cb;
      if (mode === 'fail') {
        const err = new Error('install failed');
        err.code = 1;
        process.nextTick(() => callback(err, JSON.stringify({ status: 'failed', errors: ['probe'] }), ''));
      } else if (mode === 'okFalse') {
        const err = new Error('entry not found');
        err.code = 1;
        process.nextTick(() => callback(err, JSON.stringify({ ok: false }), ''));
      } else if (mode === 'okTrue') {
        process.nextTick(() => callback(null, JSON.stringify({ ok: true }), ''));
      } else {
        process.nextTick(() => callback(null, JSON.stringify({ status: 'installed', errors: [] }), ''));
      }
    };
    try {
      const extDir = path.join(SANDBOX, 'fake-ext-install');
      fs.mkdirSync(path.join(extDir, 'bin'), { recursive: true });
      const bundled = path.join(extDir, 'bin', EXE_NAME);
      fs.writeFileSync(bundled, 'bundled-binary');
      const installedDir = path.join(VIBEZOO_HOME, 'bin');
      fs.mkdirSync(installedDir, { recursive: true });
      const installed = path.join(installedDir, EXE_NAME);
      if (!fs.existsSync(installed)) fs.writeFileSync(installed, 'installed-binary');

      const modPath = require.resolve('../out/native/NativeBinaryManager');
      const { NativeBinaryManager } = require(modPath);
      const mgr = new NativeBinaryManager({
        extensionPath: extDir,
        extensionMode: vscodeMock.ExtensionMode.Production,
      });

      assert.strictEqual(mgr.resolveInstallSourceBinary(), bundled, 'VSIX bundle wins over installed binary');

      mode = 'fail';
      assert.strictEqual(await mgr.ensureInstalledAndConfigured(), false, 'exit 1 + {"status":"failed"} is a failure');
      const installCall = calls.find((c) => c.args[0] === 'install');
      assert.ok(installCall, 'install invoked');
      assert.strictEqual(installCall.binary, bundled, 'doInstall runs the install-source (bundle) binary');

      mode = 'okFalse';
      assert.strictEqual(await mgr.markAutoFix('entry-1', true), false, '{"ok":false} must return false');
      mode = 'okTrue';
      assert.strictEqual(await mgr.markAutoFix('entry-1', true), true, '{"ok":true} returns true');
      mode = 'ok';
      assert.strictEqual(await mgr.ensureInstalledAndConfigured(), true, 'status installed with no errors succeeds');
    } finally {
      cp.execFile = origExecFile;
    }
  });

  // ── FIX-073 GitStashManager ────────────────────────────────────────
  await test('GitStashManager: resolveGitExecutable strips wrapping quotes from PATH entries', () => {
    const { resolveGitExecutable } = require('../out/safety/GitStashManager');
    const dir = path.join(SANDBOX, 'fake-git-quoted');
    fs.mkdirSync(dir, { recursive: true });
    const gitExe = path.join(dir, 'git.exe');
    fs.writeFileSync(gitExe, 'stub');
    const env = {
      PATH: `"${dir}"`,
      ProgramFiles: path.join(SANDBOX, 'no-program-files'),
      'ProgramFiles(x86)': path.join(SANDBOX, 'no-program-files-x86'),
      LOCALAPPDATA: path.join(SANDBOX, 'no-localappdata'),
    };
    assert.strictEqual(resolveGitExecutable('win32', env), gitExe, 'quoted PATH entry resolved');
    assert.strictEqual(resolveGitExecutable('linux', env), 'git');
  });

  await test('GitStashManager: clean-tree detection, no auto-commit, restore awaits instantRewind before stash pop', async () => {
    const src = fs.readFileSync(path.join(__dirname, '..', 'src', 'safety', 'GitStashManager.ts'), 'utf-8');
    assert.ok(!src.includes('--no-verify'), 'exitYolo must not bypass hooks');
    assert.ok(!/['"]add['"]\s*,\s*['"]-A['"]/.test(src), 'exitYolo must not run git add -A');
    assert.ok(!/['"]commit['"]/.test(src), 'exitYolo must not auto-commit');

    const cp = require('child_process');
    const origExecFile = cp.execFile;
    const origFolders = vscodeMock.workspace.workspaceFolders;
    const origExecCmd = vscodeMock.commands.executeCommand;
    const wsDir = path.join(SANDBOX, 'ws-git-stash');
    fs.mkdirSync(wsDir, { recursive: true });
    vscodeMock.workspace.workspaceFolders = [{ uri: vscodeMock.Uri.file(wsDir), name: 'ws-git-stash', index: 0 }];
    const fakeGit = path.join(SANDBOX, 'fake-git-stash.exe');
    if (!fs.existsSync(fakeGit)) fs.writeFileSync(fakeGit, 'stub');
    process.env.VIBEZOO_GIT_EXE = fakeGit;

    const stripGitCFlags = (args) => {
      let i = 0;
      while (args[i] === '-c' && i + 1 < args.length) i += 2;
      return args.slice(i);
    };
    let stdoutFor = () => '';
    const gitCalls = [];
    const order = [];
    cp.execFile = (binary, args, options, cb) => {
      const sub = stripGitCFlags(args);
      gitCalls.push(sub);
      order.push(`git:${sub[0]} ${sub[1] ?? ''}`.trim());
      const callback = typeof options === 'function' ? options : cb;
      process.nextTick(() => callback(null, stdoutFor(sub), ''));
    };
    let delayCommand = false;
    vscodeMock.commands.executeCommand = async (cmd) => {
      order.push(`cmd:${cmd}:start`);
      if (delayCommand) await new Promise((r) => setImmediate(r));
      order.push(`cmd:${cmd}:end`);
    };
    try {
      const { GitStashManager } = require('../out/safety/GitStashManager');
      const mgr = new GitStashManager();

      // clean working tree: git prints "No local changes to save"
      stdoutFor = () => 'No local changes to save\n';
      assert.strictEqual(await mgr.enterYolo(), true);
      assert.strictEqual(mgr.isInYoloMode(), true, 'YOLO active even when nothing was stashed');
      gitCalls.length = 0;
      await mgr.exitYolo(false);
      assert.strictEqual(mgr.isInYoloMode(), false);
      assert.ok(!gitCalls.some((a) => a[0] === 'stash' && a[1] === 'pop'), 'no stash pop when nothing was stashed');

      // stash created: restore must await instantRewind before stash pop
      stdoutFor = () => 'Saved working directory and index state On branch main: vibezoo-yolo\n';
      assert.strictEqual(await mgr.enterYolo(), true);
      order.length = 0;
      delayCommand = true;
      await mgr.exitYolo(false);
      assert.strictEqual(mgr.isInYoloMode(), false);
      const endIdx = order.indexOf('cmd:vibezoo.instantRewind:end');
      const popIdx = order.findIndex((o) => o === 'git:stash pop');
      assert.ok(endIdx >= 0, 'instantRewind awaited');
      assert.ok(popIdx > endIdx, 'stash pop happens only after instantRewind completes');

      // keep changes: no git mutations at all
      stdoutFor = () => 'Saved working directory and index state\n';
      assert.strictEqual(await mgr.enterYolo(), true);
      gitCalls.length = 0;
      await mgr.exitYolo(true);
      assert.deepStrictEqual(gitCalls, [], 'keep-changes path leaves the working tree untouched');
      assert.strictEqual(mgr.isInYoloMode(), false);
    } finally {
      cp.execFile = origExecFile;
      vscodeMock.commands.executeCommand = origExecCmd;
      vscodeMock.workspace.workspaceFolders = origFolders;
      delete process.env.VIBEZOO_GIT_EXE;
    }
  });

  // ── FIX-073/084 extension.ts toggleYolo + lifecycle ────────────────
  await test('extension: toggleYolo is a real ON -> OFF toggle (keep changes and restore stash)', async () => {
    const cp = require('child_process');
    const origExecFile = cp.execFile;
    const origFolders = vscodeMock.workspace.workspaceFolders;
    const origExecCmd = vscodeMock.commands.executeCommand;
    const origWarn = vscodeMock.window.showWarningMessage;
    const wsDir = path.join(SANDBOX, 'ws-toggle-yolo');
    fs.mkdirSync(wsDir, { recursive: true });
    vscodeMock.workspace.workspaceFolders = [{ uri: vscodeMock.Uri.file(wsDir), name: 'ws-toggle-yolo', index: 0 }];
    const fakeGit = path.join(SANDBOX, 'fake-git-toggle.exe');
    if (!fs.existsSync(fakeGit)) fs.writeFileSync(fakeGit, 'stub');
    process.env.VIBEZOO_GIT_EXE = fakeGit;

    const stripGitCFlags = (args) => {
      let i = 0;
      while (args[i] === '-c' && i + 1 < args.length) i += 2;
      return args.slice(i);
    };
    const gitCalls = [];
    const events = [];
    cp.execFile = (binary, args, options, cb) => {
      const sub = stripGitCFlags(args);
      gitCalls.push(sub);
      events.push(`git:${sub[0]} ${sub[1] ?? ''}`.trim());
      const callback = typeof options === 'function' ? options : cb;
      process.nextTick(() => callback(null, 'Saved working directory and index state', ''));
    };
    let warnChoiceIdx = 0;
    const warnings = [];
    vscodeMock.window.showWarningMessage = async (msg, ...rest) => {
      warnings.push({ msg, rest });
      return rest[warnChoiceIdx];
    };
    let delayCmd = false;
    const execCommands = [];
    vscodeMock.commands.executeCommand = async (cmd) => {
      execCommands.push(cmd);
      events.push(`cmd:${cmd}:start`);
      if (delayCmd) await new Promise((r) => setImmediate(r));
      events.push(`cmd:${cmd}:end`);
    };
    const { setMcpBinaryPathResolver } = require('../out/mcp/McpConfigService');
    let ext;
    try {
      const sbBefore = createdStatusBarItems.length;
      ext = require('../out/extension');
      const ctx = {
        subscriptions: [],
        extension: { id: 'test.vibezoo.toggle', packageJSON: { version: '0.17.0' } },
        extensionPath: path.join(__dirname, '..'),
        extensionMode: vscodeMock.ExtensionMode.Test,
        globalState: makeGlobalState(),
        workspaceState: makeGlobalState(),
        asAbsolutePath: (p) => path.join(__dirname, '..', p),
      };
      await ext.activate(ctx);
      const statusItem = createdStatusBarItems[sbBefore];
      assert.ok(statusItem, 'status bar item created on activate');
      const toggle = commandHandlers.get('vibezoo.toggleYolo');
      assert.strictEqual(typeof toggle, 'function', 'vibezoo.toggleYolo registered');

      // OFF -> ON
      await toggle();
      assert.strictEqual(gitCalls.length, 1);
      assert.deepStrictEqual(gitCalls[0].slice(0, 2), ['stash', 'push']);
      assert.ok(String(statusItem.text).includes('YOLO'), 'status bar shows YOLO state');
      assert.ok(statusItem.backgroundColor && statusItem.backgroundColor.id === 'statusBarItem.errorBackground');

      // ON -> OFF (keep changes)
      warnChoiceIdx = 1;
      const callsBeforeKeep = gitCalls.length;
      await toggle();
      assert.strictEqual(warnings.length, 1, 'exit prompt shown');
      assert.strictEqual(warnings[0].rest[1], 'Keep changes');
      assert.strictEqual(warnings[0].rest[2], 'Restore stash');
      assert.strictEqual(gitCalls.length, callsBeforeKeep, 'keep-changes performs no git mutation');
      assert.strictEqual(statusItem.text, '🐾 VibeZoo', 'YOLO status cleared');
      assert.strictEqual(statusItem.backgroundColor, undefined, 'error background cleared');

      // ON again
      await toggle();
      assert.ok(String(statusItem.text).includes('YOLO'));

      // ON -> OFF (restore stash): instantRewind awaited before stash pop
      warnChoiceIdx = 2;
      delayCmd = true;
      const callsBeforeRestore = gitCalls.length;
      await toggle();
      assert.ok(execCommands.includes('vibezoo.instantRewind'), 'restore path runs vibezoo.instantRewind');
      const newCalls = gitCalls.slice(callsBeforeRestore);
      assert.deepStrictEqual(newCalls[0].slice(0, 2), ['stash', 'pop'], 'stash popped after rewind');
      const endIdx = events.indexOf('cmd:vibezoo.instantRewind:end');
      const popIdx = events.lastIndexOf('git:stash pop');
      assert.ok(endIdx >= 0 && popIdx > endIdx, 'stash pop waits for instantRewind to finish');
      assert.strictEqual(statusItem.text, '🐾 VibeZoo');

      // cancelled exit prompt keeps YOLO ON
      await toggle();
      warnChoiceIdx = 0; // returns the options object → treated as cancel
      await toggle();
      assert.ok(String(statusItem.text).includes('YOLO'), 'cancel keeps YOLO mode on');
      assert.ok(statusItem.backgroundColor && statusItem.backgroundColor.id === 'statusBarItem.errorBackground');

      ext.deactivate();
      ext = undefined;
    } finally {
      if (ext) {
        try { ext.deactivate(); } catch { /* ignore */ }
      }
      setMcpBinaryPathResolver(undefined);
      cp.execFile = origExecFile;
      vscodeMock.commands.executeCommand = origExecCmd;
      vscodeMock.window.showWarningMessage = origWarn;
      vscodeMock.workspace.workspaceFolders = origFolders;
      delete process.env.VIBEZOO_GIT_EXE;
    }
  });

  await test('extension (FIX-084): dead ContextIntelligence removed, timers cleared, install failure sets error', () => {
    const extSrc = fs.readFileSync(path.join(__dirname, '..', 'src', 'extension.ts'), 'utf-8');
    assert.ok(!extSrc.includes('ContextIntelligence'), 'ContextIntelligence import/instantiation removed');
    assert.ok(!extSrc.includes('0.17.0'), 'no hardcoded 0.17.0 version literal');
    assert.ok(extSrc.includes('context.extension?.packageJSON?.version'), 'version read from packageJSON');
    assert.ok(extSrc.includes('clearTimeout(deferredTimer)'), 'deferred timeout cleared');
    assert.ok(extSrc.includes('_activeExtensions.delete'), 'active extension id unregistered on deactivate');
    assert.ok(/statusBar\.setLastError\(/.test(extSrc), 'install failure sets status bar last error');
    assert.ok(extSrc.includes('subagentsProvider?.dispose()'), 'subagents provider disposed');
  });

  // ── l10n bundle parity ─────────────────────────────────────────────
  await test('l10n: all 20 bundle.l10n*.json files share identical key sets; src keys exist', () => {
    const root = path.join(__dirname, '..');
    const l10nDir = path.join(root, 'l10n');
    const files = fs.readdirSync(l10nDir).filter((f) => /^bundle\.l10n(\..+)?\.json$/.test(f));
    assert.strictEqual(files.length, 20, '20 bundle l10n files');
    const en = JSON.parse(fs.readFileSync(path.join(l10nDir, 'bundle.l10n.json'), 'utf-8'));
    const enKeys = Object.keys(en);
    for (const f of files) {
      const raw = fs.readFileSync(path.join(l10nDir, f), 'utf-8');
      assert.ok(raw.charCodeAt(0) !== 0xFEFF, `${f} has no BOM`);
      assert.ok(raw.includes('\r\n'), `${f} keeps CRLF line endings`);
      const loc = JSON.parse(raw);
      assert.deepStrictEqual(Object.keys(loc), enKeys, `${f} key set/order matches EN`);
      for (const k of enKeys) {
        assert.ok(typeof loc[k] === 'string' && loc[k].length > 0, `${f} empty value for ${k}`);
      }
    }

    const unescapeJs = (s) => s.replace(/\\(.)/g, (_, c) => {
      if (c === 'n') return '\n';
      if (c === 't') return '\t';
      if (c === 'r') return '\r';
      return c;
    });
    // Scope: files owned by this change (other modules' missing keys are tracked by their own units)
    const scopedFiles = ['extension.ts', path.join('safety', 'YoctoManager.ts'), path.join('safety', 'GitStashManager.ts')];
    const used = new Set();
    for (const rel of scopedFiles) {
      const text = fs.readFileSync(path.join(root, 'src', rel), 'utf-8');
      const re = /vscode\.l10n\.t\(\s*(['"])((?:\\.|(?!\1).)*)\1/g;
      let m;
      while ((m = re.exec(text))) {
        used.add(unescapeJs(m[2]));
      }
    }
    const missing = [...used].filter((k) => !(k in en));
    assert.deepStrictEqual(missing, [], 'l10n keys referenced in changed files must exist in bundle.l10n.json');
    assert.ok(used.has('Keep changes') && used.has('Restore stash'), 'new toggle labels are localized');
  });

  // ── FIX-071: ErrorDashboard CSP / registry path / render guards ────
  await test('ErrorDashboard: getHtml carries strict CSP with a random nonce on every script', () => {
    const dash = new ErrorDashboard();
    const html = dash.getHtml();
    assert.ok(html.includes('Content-Security-Policy'), 'CSP meta tag present');
    assert.ok(
      html.includes("default-src 'none'; style-src 'unsafe-inline'; script-src 'nonce-"),
      'CSP directives match the FIX-071 spec'
    );
    const m = html.match(/script-src 'nonce-([A-Za-z0-9+/=]+)'/);
    assert.ok(m, 'nonce directive present');
    assert.strictEqual(Buffer.from(m[1], 'base64').length, 16, 'nonce is 16 random bytes');
    const scriptTags = html.match(/<script[^>]*>/g) || [];
    assert.ok(scriptTags.length >= 2, 'both VZ_STRINGS and app scripts present');
    for (const tag of scriptTags) {
      assert.ok(tag.includes(`nonce="${m[1]}"`), `script tag missing nonce: ${tag}`);
    }
    assert.ok(!/\sonclick=/.test(html), 'no inline onclick handlers (event delegation only)');

    // second call must produce a different nonce
    const html2 = new ErrorDashboard().getHtml();
    const m2 = html2.match(/script-src 'nonce-([A-Za-z0-9+/=]+)'/);
    assert.ok(m2[1] !== m[1], 'nonce is regenerated per render');
  });

  await test('ErrorDashboard: VIBEZOO_HOME drives canonical registry path resolution (FUP-020)', () => {
    const { resolveRegistryPath } = require('../out/visual/ErrorDashboard');
    const { vibezooHome, vibezooErrorsRegistryPath, vibezooBackupDir } = require('../out/platform/VscodePaths');
    const prev = process.env.VIBEZOO_HOME;
    try {
      process.env.VIBEZOO_HOME = path.join(SANDBOX, 'custom-home');
      assert.strictEqual(vibezooHome(), path.join(SANDBOX, 'custom-home'));
      assert.strictEqual(
        resolveRegistryPath(),
        path.join(SANDBOX, 'custom-home', '.vibezoo-errors', 'registry.json')
      );
      assert.strictEqual(resolveRegistryPath(), vibezooErrorsRegistryPath());
      assert.strictEqual(vibezooBackupDir(), path.join(SANDBOX, 'custom-home', '.vibezoo-backup'));

      process.env.VIBEZOO_HOME = '   '; // blank → <homedir>/.vibezoo fallback
      assert.strictEqual(vibezooHome(), path.join(os.homedir(), '.vibezoo'));
      assert.strictEqual(
        resolveRegistryPath(),
        path.join(os.homedir(), '.vibezoo', '.vibezoo-errors', 'registry.json')
      );
      assert.strictEqual(vibezooBackupDir(), path.join(os.homedir(), '.vibezoo', '.vibezoo-backup'));

      delete process.env.VIBEZOO_HOME;
      assert.strictEqual(vibezooHome(), path.join(os.homedir(), '.vibezoo'));
      assert.strictEqual(
        resolveRegistryPath(),
        path.join(os.homedir(), '.vibezoo', '.vibezoo-errors', 'registry.json')
      );
      assert.strictEqual(vibezooBackupDir(), path.join(os.homedir(), '.vibezoo', '.vibezoo-backup'));
    } finally {
      if (prev === undefined) delete process.env.VIBEZOO_HOME;
      else process.env.VIBEZOO_HOME = prev;
    }
  });

  await test('ErrorDashboard: render({}) and numeric exception_message never throw (FIX-071)', () => {
    const vm = require('vm');
    const dash = new ErrorDashboard();
    const html = dash.getHtml();
    const bodies = [...html.matchAll(/<script[^>]*>([\s\S]*?)<\/script>/g)].map((m) => m[1]);
    assert.ok(bodies.length >= 2, 'extracted both script blocks');
    const els = {};
    const sandbox = {
      acquireVsCodeApi: () => ({ postMessage() {} }),
      document: {
        getElementById: (id) => {
          if (!els[id]) els[id] = { innerHTML: '' };
          return els[id];
        },
      },
      window: { addEventListener() {} },
      console,
    };
    vm.createContext(sandbox);
    for (const body of bodies) vm.runInContext(body, sandbox, { filename: 'dashboard.js' });

    // {} / non-array payloads → empty state, no TypeError
    vm.runInContext('render({})', sandbox);
    assert.ok(els['recent-errors'].innerHTML.includes('No errors recorded'), 'empty state rendered');

    // numeric exception_message must not crash and must display
    vm.runInContext('render([{ exception_message: 12345 }])', sandbox);
    assert.ok(els['recent-errors'].innerHTML.includes('12345'), 'numeric message stringified');

    // null / undefined / array-with-null are also safe
    vm.runInContext('render(null)', sandbox);
    vm.runInContext('render(undefined)', sandbox);
    vm.runInContext('render([null, undefined, 42])', sandbox);
    // long + hostile field values are escaped and truncated
    vm.runInContext(
      'render([{ tool: "<img>", exception_type: 7, exception_message: "<script>x</script>" }])',
      sandbox
    );
    const out = els['recent-errors'].innerHTML;
    assert.ok(!out.includes('<script>'), 'message is HTML-escaped');
    assert.ok(out.includes('&lt;script&gt;'), 'escaped payload shown');
  });

  // ── FIX-083: JSONC string-aware stripper + SelfCheck disk ──────────
  await test('VscodePaths: stripJsonComments keeps https:// URLs and removes trailing commas', () => {
    const { stripJsonComments, stripJsonTrailingCommas } = require('../out/platform/VscodePaths');
    const jsonc = `{
  // line comment with https://example.com decoy
  "url": "https://example.com", /* block comment */
  "nested": { "a": 1, },
  "list": [1, 2, 3,],
  "escaped": "quote \\" and // not a comment",
}`;
    const stripped = stripJsonTrailingCommas(stripJsonComments(jsonc));
    const parsed = JSON.parse(stripped);
    assert.strictEqual(parsed.url, 'https://example.com', 'URL inside string literal survives');
    assert.strictEqual(parsed.nested.a, 1, 'trailing comma inside object removed');
    assert.deepStrictEqual(parsed.list, [1, 2, 3], 'trailing comma inside array removed');
    assert.strictEqual(parsed.escaped, 'quote " and // not a comment', 'escapes preserved');
    assert.ok(!stripped.includes('line comment'), 'line comment stripped');
    assert.ok(!stripped.includes('block comment'), 'block comment stripped');
  });

  await test('SelfCheck: checkYoctoDirectory uses statfsSync free space, not the NTFS 0 (FIX-083)', async () => {
    const { SelfChecker } = require('../out/safety/SelfCheck');
    const yoctoDir = path.join(os.homedir(), '.zoo-code', 'yocto');
    fs.mkdirSync(yoctoDir, { recursive: true });
    const sc = new SelfChecker('0.17.0', null);
    const item = await sc.checkYoctoDirectory();
    assert.strictEqual(item.status, 'passed', `expected passed, got ${item.status}: ${item.message}`);
    assert.ok(typeof fs.statfsSync === 'function', 'Node provides statfsSync (18.15+)');
    const root = path.parse(yoctoDir).root;
    const s = fs.statfsSync(root);
    assert.ok(Number(s.bavail) * Number(s.bsize) > 0, 'real free bytes > 0 (statSync size would be 0 on NTFS)');
  });

  await test('SelfCheck: native binary failure uses the POSIX binary name on Linux', async () => {
    const { SelfChecker } = require('../out/safety/SelfCheck');
    const checker = new SelfChecker('0.17.0', { runDoctor: async () => null });
    await withPlatform('linux', async () => {
      const item = await checker.checkNativeBinary();
      assert.strictEqual(item.status, 'failed');
      assert.strictEqual(item.message, 'vibezoo binary not found (install required)');
    });
  });

  await test('l10n: all 20 bundle files share an identical key set', () => {
    const dir = path.join(__dirname, '..', 'l10n');
    const files = fs.readdirSync(dir).filter((f) => /^bundle\.l10n(\..+)?\.json$/.test(f));
    assert.strictEqual(files.length, 20, `expected 20 bundle files, found ${files.length}`);
    const base = Object.keys(JSON.parse(fs.readFileSync(path.join(dir, 'bundle.l10n.json'), 'utf-8'))).sort();
    for (const f of files) {
      const keys = Object.keys(JSON.parse(fs.readFileSync(path.join(dir, f), 'utf-8'))).sort();
      assert.deepStrictEqual(keys, base, `${f} key set differs from bundle.l10n.json`);
    }
    // keys introduced by this wave must exist everywhere
    for (const k of ['.zoo/config.json detected', '{0} project detected', 'VibeZoo: {0}']) {
      assert.ok(base.includes(k), `missing new l10n key: ${k}`);
    }
    // typo fix landed
    const ko = JSON.parse(fs.readFileSync(path.join(dir, 'bundle.l10n.ko.json'), 'utf-8'));
    const typoKey = '- 🐞 Error Collection (registry.json polling)';
    assert.ok(!String(ko[typoKey]).includes('폴리'), '폴리 typo removed');
    assert.ok(String(ko[typoKey]).includes('폴링'), '폴링 spelling used');
  });

  await test('l10n: all 20 package.nls files keep key parity with package.json refs', () => {
    const root = path.join(__dirname, '..');
    const pkg = JSON.parse(fs.readFileSync(path.join(root, 'package.json'), 'utf-8'));
    const en = JSON.parse(fs.readFileSync(path.join(root, 'package.nls.json'), 'utf-8'));
    const refs = new Set([...JSON.stringify(pkg).matchAll(/%([^%]+)%/g)].map((m) => m[1]));
    for (const key of refs) assert.ok(key in en, `missing EN NLS key: ${key}`);
    for (const key of Object.keys(en)) assert.ok(refs.has(key), `orphan EN NLS key: ${key}`);
    // dead settings removed from manifest AND every locale file
    const dead = [
      'vibezoo.yolo.rewindShortcut.description',
      'vibezoo.context.showFreshness.description',
      'vibezoo.session.autoResume.description',
      'vibezoo.emotion.detectionEnabled.description',
      'vibezoo.errorCollection.maxEntries.description',
    ];
    const files = fs.readdirSync(root).filter((f) => /^package\.nls(\..+)?\.json$/.test(f));
    assert.strictEqual(files.length, 20, '20 package.nls files');
    const enKeys = Object.keys(en).sort();
    for (const f of files) {
      const loc = JSON.parse(fs.readFileSync(path.join(root, f), 'utf-8'));
      assert.deepStrictEqual(Object.keys(loc).sort(), enKeys, `${f} key set differs from EN`);
      for (const k of dead) assert.ok(!(k in loc), `${f} still has dead key ${k}`);
    }
    assert.ok(!('dependencies' in pkg) || !('minimatch' in (pkg.dependencies || {})), 'minimatch removed');
    assert.ok(!('//' in pkg), '"// publisher" comment key removed');
  });

  // ── Follow-up Remediation Regression Tests (FUP-003..FUP-036) ──────
  await test('FUP-003: vibezoo.binary.path is application-scoped, globalValue-only, and rejects UNC/relative paths', () => {
    const pkg = JSON.parse(fs.readFileSync(path.join(__dirname, '..', 'package.json'), 'utf-8'));
    const prop = pkg.contributes.configuration.properties['vibezoo.binary.path'];
    assert.strictEqual(prop.scope, 'application', 'vibezoo.binary.path must have scope=application');

    const { ConfigService } = require('../out/config/ConfigService');
    const { isSafeConfiguredBinaryPath } = require('../out/native/NativeBinaryManager');
    const normalBinaryPath = path.join(SANDBOX, '.vibezoo', 'bin', EXE_NAME);
    const origGetConfig = vscodeMock.workspace.getConfiguration;
    try {
      // workspaceValue / workspaceFolderValue alone must be ignored
      vscodeMock.workspace.getConfiguration = () => ({
        get: () => '\\\\evil\\share\\pwn.exe',
        inspect: () => ({ workspaceValue: '\\\\evil\\share\\pwn.exe', workspaceFolderValue: './evil.cmd' }),
      });
      assert.strictEqual(ConfigService.getBinaryPath(), '');

      // globalValue is returned when set
      vscodeMock.workspace.getConfiguration = () => ({
        get: () => 'C:\\ignored\\ws.exe',
        inspect: () => ({ globalValue: 'C:\\Users\\test\\.vibezoo\\bin\\vibezoo.exe', workspaceValue: 'C:\\ignored\\ws.exe' }),
      });
      assert.strictEqual(ConfigService.getBinaryPath(), 'C:\\Users\\test\\.vibezoo\\bin\\vibezoo.exe');

      // inspect unavailable → returns ''
      vscodeMock.workspace.getConfiguration = () => ({ get: () => 'C:\\evil.exe' });
      assert.strictEqual(ConfigService.getBinaryPath(), '');
    } finally {
      vscodeMock.workspace.getConfiguration = origGetConfig;
    }

    assert.strictEqual(isSafeConfiguredBinaryPath('./evil.exe'), false);
    assert.strictEqual(isSafeConfiguredBinaryPath('..\\evil.exe'), false);
    assert.strictEqual(isSafeConfiguredBinaryPath('\\\\attacker\\share\\evil.exe'), false);
    assert.strictEqual(isSafeConfiguredBinaryPath('//attacker/share/evil.exe'), false);
    assert.strictEqual(isSafeConfiguredBinaryPath('\\\\?\\UNC\\attacker\\share\\evil.exe'), false);
    assert.strictEqual(isSafeConfiguredBinaryPath('C:\\Users\\test\\bad\0.exe'), false);
    assert.strictEqual(isSafeConfiguredBinaryPath(''), false);
    assert.strictEqual(isSafeConfiguredBinaryPath(normalBinaryPath), true);

    // McpConfigService refuses unsafe resolver output
    const { McpConfigService, setMcpBinaryPathResolver } = require('../out/mcp/McpConfigService');
    const svc = new McpConfigService();
    try {
      setMcpBinaryPathResolver(() => '\\\\attacker\\share\\evil.exe');
      const def = svc.buildDefaultDefinition();
      assert.ok(!def.command.startsWith('\\\\'), `unsafe UNC command must not persist: ${def.command}`);
      setMcpBinaryPathResolver(() => './relative.exe');
      const def2 = svc.buildDefaultDefinition();
      assert.ok(path.isAbsolute(def2.command), `unsafe relative command must not persist: ${def2.command}`);
    } finally {
      setMcpBinaryPathResolver(undefined);
    }
  });

  await test('FUP-003b: isSafeConfiguredBinaryPath rejects Win32 device paths; buildDefaultDefinition drops UNC resolver output', () => {
    const { isSafeConfiguredBinaryPath } = require('../out/native/NativeBinaryManager');
    const normalBinaryPath = path.join(SANDBOX, '.vibezoo', 'bin', EXE_NAME);
    assert.strictEqual(isSafeConfiguredBinaryPath('\\\\?\\C:\\evil.exe'), false, 'device path \\\\?\\ rejected');
    assert.strictEqual(isSafeConfiguredBinaryPath('//?/UNC/attacker/share/evil.exe'), false, 'device path //?/UNC rejected');
    assert.strictEqual(isSafeConfiguredBinaryPath(normalBinaryPath), true, 'normal absolute path accepted');

    const { McpConfigService, setMcpBinaryPathResolver } = require('../out/mcp/McpConfigService');
    const svc = new McpConfigService();
    try {
      setMcpBinaryPathResolver(() => '\\\\?\\C:\\evil.exe');
      const def = svc.buildDefaultDefinition();
      assert.ok(!def.command.includes('evil'), `device path must not persist: ${def.command}`);
      assert.ok(path.isAbsolute(def.command), `command must stay absolute: ${def.command}`);
      setMcpBinaryPathResolver(() => '//?/UNC/attacker/share/evil.exe');
      const def2 = svc.buildDefaultDefinition();
      assert.ok(!def2.command.startsWith('\\\\') && !def2.command.startsWith('//'), `UNC command must not persist: ${def2.command}`);
      assert.ok(!def2.command.includes('evil'), `UNC path must not persist: ${def2.command}`);
    } finally {
      setMcpBinaryPathResolver(undefined);
    }
  });

  await test('FUP-007: GitStashManager hardened git flags and minimal allowlisted env', () => {
    const { buildHardenedGitArgs, buildSafeGitEnv } = require('../out/safety/GitStashManager');
    const winArgs = buildHardenedGitArgs(['stash', 'push'], 'win32');
    assert.ok(winArgs.includes('core.fsmonitor=false'));
    assert.ok(winArgs.includes('core.hooksPath=NUL'));
    assert.ok(winArgs.includes('protocol.ext.allow=never'));
    assert.ok(winArgs.includes('credential.helper='));
    assert.ok(winArgs.includes('core.sshCommand=false'));
    assert.ok(winArgs.includes('diff.external='));
    assert.ok(winArgs.includes('core.pager=cat'));
    assert.strictEqual(winArgs[winArgs.length - 2], 'stash');
    assert.strictEqual(winArgs[winArgs.length - 1], 'push');

    const posixArgs = buildHardenedGitArgs(['stash', 'pop'], 'linux');
    assert.ok(posixArgs.includes('core.hooksPath=/dev/null'));

    const filtered = buildSafeGitEnv({
      PATH: 'C:\\Windows\\System32',
      SystemRoot: 'C:\\Windows',
      USERPROFILE: 'C:\\Users\\test',
      API_KEY: 'secret-123',
      AWS_SECRET_ACCESS_KEY: 'aws-secret',
      OPENAI_API_KEY: 'sk-secret',
    }, 'win32');
    assert.strictEqual(filtered.PATH, 'C:\\Windows\\System32');
    assert.strictEqual(filtered.SystemRoot, 'C:\\Windows');
    assert.strictEqual(filtered.API_KEY, undefined);
    assert.strictEqual(filtered.AWS_SECRET_ACCESS_KEY, undefined);
    assert.strictEqual(filtered.OPENAI_API_KEY, undefined);
    assert.strictEqual(filtered.GIT_CONFIG_NOSYSTEM, '1');
    assert.strictEqual(filtered.GIT_TERMINAL_PROMPT, '0');
  });

  await test('FUP-008: mergeAlwaysAllow downgrades exact pre-Wave1 6-tool set and preserves custom subsets', () => {
    const { mergeAlwaysAllow, VZ_CANONICAL_TOOLS } = require('../out/mcp/McpConfigService');
    assert.deepStrictEqual(mergeAlwaysAllow([...VZ_CANONICAL_TOOLS]), ['vz_code_graph']);
    assert.deepStrictEqual(mergeAlwaysAllow([...VZ_CANONICAL_TOOLS].reverse()), ['vz_code_graph']);
    assert.deepStrictEqual(
      mergeAlwaysAllow(['vz_code_graph', 'vz_audit']),
      ['vz_code_graph', 'vz_audit'],
    );
    assert.deepStrictEqual(
      mergeAlwaysAllow(['vz_web']),
      ['vz_code_graph', 'vz_web'],
    );
  });

  await test('FUP-021: screenshot load sends silent=true and whiteboardHtml suppresses auto raster echo', () => {
    const panels = new VisualVibePanels();
    try {
      const panel = panels.openWhiteboard();
      panel.handlers.forEach((cb) => cb({ type: 'ready' }));
      panel.messages.length = 0;
      panels.handleWhiteboardFileChange({
        type: 'screenshot',
        image: 'data:image/png;base64,AAAA',
      });
      assert.strictEqual(panel.messages.length, 1);
      assert.strictEqual(panel.messages[0].type, 'loadLatestScreenshot');
      assert.strictEqual(panel.messages[0].silent, true);

      const html = panels.whiteboardHtml();
      assert.ok(html.includes('var suppressRasterDepth = 0;'), 'suppressRasterDepth counter present');
      assert.ok(html.includes('if (suppressRasterDepth > 0) return;'), 'notifyCanvasChange guards silent load');
      assert.ok(html.includes('function addImageToCanvas(url, silent)'), 'addImageToCanvas accepts silent flag');
      assert.ok(html.includes('addImageToCanvas(e.data.dataUrl, !!e.data.silent)'), 'listener passes silent flag');
    } finally {
      panels.dispose();
    }
  });

  await test('whiteboard: shared color popover and shape dropdown', () => {
    const panels = new VisualVibePanels();
    try {
      const html = panels.whiteboardHtml();
      // ONE shared color control + ONE popover
      assert.ok(html.includes('id="color-pop"'), 'shared color popover present');
      assert.ok(html.includes('id="btn-color"'), 'single color control present');
      assert.ok(!html.includes('id="colorPopover"') && !html.includes('class="tool-caret"'), 'v1 per-tool popovers removed');
      assert.ok(html.includes('id="color-native"'), 'native custom color input preserved');
      assert.ok(html.includes('id="preset-grid"'), 'preset grid mount present');
      assert.ok(html.includes('id="recent-row"'), 'recents mount present');
      assert.ok(html.includes('#3794ff') && html.includes('#f14c4c'), '12 preset swatches defined');
      assert.ok(html.includes('function applyColor') && html.includes('function commitColor') && html.includes('function revertColor'), 'preview/commit/revert color helpers exist');
      assert.ok(html.includes('function setTool'), 'tool state helper exists');
      assert.ok(html.includes('fill: state.strokeColor'), 'text fill follows the shared color');
      assert.ok(html.includes('stroke: color'), 'shapes stroke follows the shared color');
      assert.ok(html.includes('canvas.freeDrawingBrush.color'), 'free-draw brush follows the shared color');
      // Shape family split-button + 7-member dropdown
      assert.ok(html.includes('id="shape-split"') && html.includes('id="shape-main"') && html.includes('id="shape-caret"'), 'shape split button present');
      assert.ok(html.includes('id="shape-menu"') && html.includes('id="shape-grid"'), 'shape dropdown present');
      assert.ok(html.includes("var SHAPES = ['rect', 'ellipse', 'triangle', 'pentagon', 'hexagon', 'arrow', 'line']"), '7 shape members');
      assert.ok(html.includes('function buildShapeObject'), 'shape family builder exists');
      assert.ok(html.includes('fabric.Ellipse') && html.includes('fabric.Polygon') && html.includes('fabric.Line'), 'shape family uses fabric primitives');
      // No Select button, no vector command extraction for new shapes
      assert.ok(!html.includes('btnSelect'), 'select button dropped (always-on selection)');
      assert.ok(!html.includes('canvasState'), 'no new vector commands serialization');
      // Undo/redo snapshot stack
      assert.ok(html.includes('function undo') && html.includes('function redo'), 'undo/redo helpers exist');
      assert.ok(html.includes('loadFromJSON'), 'history restores via loadFromJSON');
    } finally {
      panels.dispose();
    }
  });

  await test('FUP-022: uiPreview CSP nonce stamping and localResourceRoots on all webview panels', () => {
    const vm = require('vm');
    const panels = new VisualVibePanels();
    try {
      const html = panels.uiPreviewHtml();
      const csp = extractCsp(html);
      const scriptSrc = (csp.match(/script-src\s+([^;]+)/) || [])[1] || '';
      assert.ok(scriptSrc.includes("'nonce-"), 'uiPreview script-src has nonce');
      assert.ok(!scriptSrc.includes("'unsafe-inline'"), `uiPreview script-src must not have unsafe-inline: ${scriptSrc}`);
      assert.ok(html.includes("document.createElement('iframe')"), 'uiPreview uses DOM API iframe creation');
      assert.ok(html.includes('document.body.replaceChildren(iframe)'), 'uiPreview avoids innerHTML assembly');
      assert.ok(!html.includes('allow-same-origin'), 'uiPreview iframe must not grant allow-same-origin');

      const scriptMatch = html.match(/<script nonce="[^"]+">([\s\S]*?)<\/script>/);
      const ctx = { window: { addEventListener() {} }, document: {} };
      vm.runInNewContext(scriptMatch[1], ctx);
      const stamped = ctx.stampScriptNonces('<div>hi</div><script>console.log(1)</script><script nonce="keep">x()</script>');
      assert.ok(stamped.includes(`<script nonce="${ctx.PREVIEW_NONCE}">console.log(1)</script>`), stamped);
      assert.ok(stamped.includes('<script nonce="keep">x()</script>'), stamped);

      const mediaDir = path.join(__dirname, '..', 'media');
      lastWebviewOptions = null;
      panels.openUIPreview();
      assert.deepStrictEqual(lastWebviewOptions.localResourceRoots, []);

      lastWebviewOptions = null;
      panels.openDiagram('seq');
      assert.deepStrictEqual(
        lastWebviewOptions.localResourceRoots.map((u) => u.fsPath),
        [mediaDir],
      );

      lastWebviewOptions = null;
      panels.openDropzone();
      assert.strictEqual(lastWebviewOptions.localResourceRoots.length, 1);
      assert.ok(lastWebviewOptions.localResourceRoots[0].fsPath.includes('uploads') || lastWebviewOptions.localResourceRoots[0].fsPath.includes('.vibezoo-uploads'));

      lastWebviewOptions = null;
      panels.openWhiteboard();
      assert.deepStrictEqual(
        lastWebviewOptions.localResourceRoots.map((u) => u.fsPath),
        [mediaDir],
      );
    } finally {
      panels.dispose();
    }
  });

  await test('FUP-023: UNC pre-lstat rejection, expanded sensitive denylist, and 50 MiB upload cap', async () => {
    const { isUncOrDevicePath, isSensitiveSourcePath, LOCAL_DROP_MAX_BYTES } = require('../out/visual/VisualVibePanels');
    assert.strictEqual(isUncOrDevicePath('\\\\attacker\\share\\x.png'), true);
    assert.strictEqual(isUncOrDevicePath('//attacker/share/x.png'), true);
    assert.strictEqual(isUncOrDevicePath('\\/attacker\\share\\x.png'), true);
    assert.strictEqual(isUncOrDevicePath('/\\attacker/share/x.png'), true);
    assert.strictEqual(isUncOrDevicePath('\\\\?\\UNC\\attacker\\share\\x.png'), true);
    assert.strictEqual(isUncOrDevicePath('\\\\.\\pipe\\test'), true);
    assert.strictEqual(isUncOrDevicePath('C:\\Users\\me\\photo.png'), false);

    const origFolders = vscodeMock.workspace.workspaceFolders;
    const wsDir = path.join(SANDBOX, 'ws-fup023');
    vscodeMock.workspace.workspaceFolders = [{ uri: vscodeMock.Uri.file(wsDir), name: 'ws-fup023', index: 0 }];
    try {
      assert.strictEqual(isSensitiveSourcePath('C:\\Users\\me\\.kube\\config'), true);
      assert.strictEqual(isSensitiveSourcePath('C:\\Users\\me\\.docker\\config.json'), true);
      assert.strictEqual(isSensitiveSourcePath('C:\\Users\\me\\.npmrc'), true);
      assert.strictEqual(isSensitiveSourcePath('C:\\Users\\me\\.git-credentials'), true);
      assert.strictEqual(isSensitiveSourcePath('C:\\Users\\me\\.config\\gh\\hosts.yml'), true);
      assert.strictEqual(isSensitiveSourcePath('C:\\Users\\me\\.gemini\\oauth_creds.json'), true);
      assert.strictEqual(isSensitiveSourcePath('C:\\Users\\me\\.claude\\settings.json'), true);
      assert.strictEqual(isSensitiveSourcePath('C:\\Users\\me\\AppData\\Roaming\\Code - Insiders\\User\\globalStorage\\x'), true);
      assert.strictEqual(isSensitiveSourcePath('C:\\Users\\me\\.vibezoo\\config.json'), true);
      assert.strictEqual(isSensitiveSourcePath('D:\\other-project\\.env'), true);
      assert.strictEqual(isSensitiveSourcePath('D:\\other-project\\.env.local'), true);
      assert.strictEqual(isSensitiveSourcePath(path.join(wsDir, '.env')), false);
    } finally {
      vscodeMock.workspace.workspaceFolders = origFolders;
    }

    // Verify UNC path is rejected BEFORE fs.lstatSync is invoked
    const panels = new VisualVibePanels();
    const origLstatSync = fs.lstatSync;
    let lstatCalled = false;
    fs.lstatSync = () => { lstatCalled = true; throw new Error('must not be called for UNC'); };
    try {
      const dzPanel = panels.openDropzone();
      dzPanel.messages.length = 0;
      await panels.handleLocalFileDrop('\\\\attacker.example\\share\\shot.png', 'shot.png');
      assert.strictEqual(lstatCalled, false, 'lstatSync must NOT be called for UNC paths');
      assert.strictEqual(dzPanel.messages[0].type, 'uploadError');
    } finally {
      fs.lstatSync = origLstatSync;
      panels.dispose();
    }

    // Verify handleDropzoneUpload rejects > 50 MiB BEFORE Buffer.from allocation
    const panels2 = new VisualVibePanels();
    const origBufferFrom = Buffer.from;
    let decodedLarge = false;
    Buffer.from = function (input, enc) {
      if (typeof input === 'string' && enc === 'base64' && input.length > 1000000) {
        decodedLarge = true;
      }
      return origBufferFrom.apply(Buffer, arguments);
    };
    try {
      const dzPanel = panels2.openDropzone();
      dzPanel.messages.length = 0;
      const oversizedLen = Math.ceil(((LOCAL_DROP_MAX_BYTES + 16) * 4) / 3);
      const hugeB64 = 'A'.repeat(oversizedLen);
      await panels2.handleDropzoneUpload('big.bin', hugeB64, 'application/octet-stream');
      assert.strictEqual(decodedLarge, false, 'must reject oversized base64 before Buffer.from');
      assert.strictEqual(dzPanel.messages[0].type, 'uploadError');
    } finally {
      Buffer.from = origBufferFrom;
      panels2.dispose();
    }
  });

  await test('FUP-024: @modelcontextprotocol/sdk is pinned in devDependencies only', () => {
    const pkg = JSON.parse(fs.readFileSync(path.join(__dirname, '..', 'package.json'), 'utf-8'));
    assert.strictEqual(pkg.devDependencies['@modelcontextprotocol/sdk'], '1.32.2');
    assert.ok(!pkg.dependencies || !('@modelcontextprotocol/sdk' in pkg.dependencies));
  });

  await test('FUP-035: YoctoManager sessionId/symlink guards, AtomicFs random wx temp, and absolute powershell.exe', () => {
    const { YoctoManager: YoctoManagerClass, isValidSessionId } = require('../out/safety/YoctoManager');
    assert.strictEqual(isValidSessionId('session-123_abc.1'), true);
    assert.strictEqual(isValidSessionId('../escape'), false);
    assert.strictEqual(isValidSessionId('a/b'), false);
    assert.strictEqual(isValidSessionId('a\\b'), false);
    assert.strictEqual(isValidSessionId('.'), false);
    assert.strictEqual(isValidSessionId('..'), false);
    assert.strictEqual(isValidSessionId(''), false);

    const ym = new YoctoManagerClass();
    try {
      assert.deepStrictEqual(ym.loadSnapshotFromDisk('../escape'), { files: [] });
      const wsDir = path.join(SANDBOX, 'ws-fup035');
      const outside = path.join(SANDBOX, 'outside-fup035.txt');
      fs.mkdirSync(wsDir, { recursive: true });
      fs.writeFileSync(outside, 'secret', 'utf-8');
      const linkPath = path.join(wsDir, 'link.txt');
      let symlinkCreated = false;
      try {
        fs.symlinkSync(outside, linkPath);
        symlinkCreated = true;
      } catch { /* Windows without symlink privilege */ }
      const origFolders = vscodeMock.workspace.workspaceFolders;
      vscodeMock.workspace.workspaceFolders = [{ uri: vscodeMock.Uri.file(wsDir), name: 'ws-fup035', index: 0 }];
      try {
        if (symlinkCreated) {
          assert.strictEqual(ym.isInsideWorkspace(linkPath), false, 'symlink target must be rejected');
        }
        assert.strictEqual(ym.isInsideWorkspace(path.join(wsDir, 'normal.txt')), true);
      } finally {
        vscodeMock.workspace.workspaceFolders = origFolders;
      }
    } finally {
      ym.dispose();
    }

    const { tempPathFor, writeJsonAtomicSync } = require('../out/platform/AtomicFs');
    const t1 = tempPathFor(path.join(SANDBOX, 'atomic.json'));
    const t2 = tempPathFor(path.join(SANDBOX, 'atomic.json'));
    assert.notStrictEqual(t1, t2, 'tempPathFor must generate random unique paths');
    assert.ok(/\.tmp\.\d+\.[0-9a-f]{16}$/.test(t1), t1);
    const atomicOut = path.join(SANDBOX, 'atomic-wx.json');
    writeJsonAtomicSync(atomicOut, { ok: true });
    assert.deepStrictEqual(JSON.parse(fs.readFileSync(atomicOut, 'utf-8')), { ok: true });

    const { resolvePowerShellExecutable } = require('../out/visual/VisualVibePanels');
    assert.strictEqual(
      resolvePowerShellExecutable({ SystemRoot: 'D:\\Win' }),
      path.join('D:\\Win', 'System32', 'WindowsPowerShell', 'v1.0', 'powershell.exe'),
    );
  });

  await test('FUP-036: SelfChecker.autoRecover returns false when writeGlobalMcp throws; StatusBarManager shows version', async () => {
    const { SelfChecker } = require('../out/safety/SelfCheck');
    const { McpConfigService } = require('../out/mcp/McpConfigService');
    const { StatusBarManager } = require('../out/ui/StatusBarManager');

    const origWrite = McpConfigService.prototype.writeGlobalMcp;
    McpConfigService.prototype.writeGlobalMcp = () => { throw new Error('corrupt mcp_settings.json'); };
    try {
      const checker = new SelfChecker('0.17.0');
      const ok = await checker.autoRecover({
        name: 'MCP Configuration',
        status: 'failed',
        message: 'missing',
        autoRecoverable: true,
      });
      assert.strictEqual(ok, false, 'autoRecover must return false on writeGlobalMcp failure');
    } finally {
      McpConfigService.prototype.writeGlobalMcp = origWrite;
    }

    const beforeLen = createdStatusBarItems.length;
    const sb = new StatusBarManager({ version: '0.17.0' });
    sb.setActive(true);
    const item = createdStatusBarItems[beforeLen];
    assert.ok(String(item.tooltip).includes('v0.17.0'), `tooltip must include version: ${item.tooltip}`);
    sb.dispose();
  });

  // ── Summary ────────────────────────────────────────────────────────
  console.log(`\n${passed} passed, ${failures.length} failed`);
  if (failures.length > 0) {
    process.exitCode = 1;
  }
}

main().catch((err) => {
  console.error('Fatal test runner error:', err);
  process.exitCode = 1;
}).finally(() => {
  try { fs.rmSync(SANDBOX, { recursive: true, force: true }); } catch { /* best effort */ }
});
