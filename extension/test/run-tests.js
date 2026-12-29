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

function makeWebviewPanel() {
  const messages = [];
  const handlers = [];
  const panel = {
    messages,
    handlers,
    webview: {
      html: '',
      postMessage: (m) => { messages.push(m); return Promise.resolve(true); },
      asWebviewUri: (u) => ({ toString: () => `vscode-webview:${u.fsPath}` }),
      onDidReceiveMessage: (cb) => { handlers.push(cb); return { dispose() {} }; },
    },
    reveal: () => {},
    dispose: () => {},
    onDidDispose: (cb) => ({ dispose() {} }),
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
    createStatusBarItem: () => ({
      text: '', tooltip: '', command: undefined, backgroundColor: undefined,
      show() {}, dispose() {},
    }),
    createWebviewPanel: () => makeWebviewPanel(),
    registerTreeDataProvider: () => ({ dispose() {} }),
    showTextDocument: async (doc) => doc,
  },
  workspace: {
    getConfiguration: () => ({ get: (_k, def) => def, update: async () => {} }),
    workspaceFolders: undefined,
    openTextDocument: async (o) => o,
    onWillSaveTextDocument: () => ({ dispose() {} }),
  },
  commands: {
    executeCommand: async () => undefined,
    registerCommand: () => ({ dispose() {} }),
  },
  extensions: { getExtension: () => undefined },
  env: {
    appRoot: 'C:\\VSCode\\resources\\app',
    clipboard: { writeText: async () => {} },
    language: 'en',
  },
  Uri: { file: (p) => ({ fsPath: p, path: p }) },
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

function readJson(p) {
  return JSON.parse(fs.readFileSync(p, 'utf-8'));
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
    assert.deepStrictEqual(entry.alwaysAllow, [...VZ_CANONICAL_TOOLS]);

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
          url: 'http://127.0.0.1:9027/sse',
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
        'crow-memory': { command: 'C:\\crow.exe', args: ['serve-stdio'] },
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
    // 퇴역 도구 제거 + canonical 6개로 고정
    assert.deepStrictEqual(entry.alwaysAllow, [...VZ_CANONICAL_TOOLS]);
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
        vibezoo: { url: 'http://127.0.0.1:9027/sse' },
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
    const registryDir = path.join(SANDBOX, '.vibezoo-errors');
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

  await test('VisualVibePanels: open_file_picker saves to ~/.vibezoo-uploads/<YYYY-MM-DD>/dropped_image.png (B13)', async () => {
    const panels = new VisualVibePanels();

    const srcFile = path.join(SANDBOX, 'picked.png');
    fs.writeFileSync(srcFile, 'picked-image-bytes');
    openDialogResult = [vscodeMock.Uri.file(srcFile)];

    await panels.handleOpenFilePicker();
    openDialogResult = undefined;

    const today = new Date();
    const dateDir = `${today.getFullYear()}-${String(today.getMonth() + 1).padStart(2, '0')}-${String(today.getDate()).padStart(2, '0')}`;
    const expected = path.join(uploadsDir, dateDir, 'dropped_image.png');
    assert.ok(fs.existsSync(expected), `expected ${expected}`);

    const session = readJson(dzSessionPath);
    assert.strictEqual(session.last_upload.file_name, 'dropped_image.png');
    assert.strictEqual(session.last_upload.file_path, expected);
  });

  await test('VisualVibePanels: screenshot render branch posts loadLatestScreenshot; canvasState ignored (B13)', () => {
    const panels = new VisualVibePanels();
    const fakePanel = makeWebviewPanel();
    panels.whiteboardPanel = fakePanel;

    // 스크린샷 렌더 분기
    panels.handleWhiteboardFileChange({
      _source: 'mcp',
      type: 'screenshot',
      image: 'data:image/png;base64,QUJD',
      width: 100,
      height: 100,
    });
    assert.strictEqual(fakePanel.messages.length, 1);
    assert.strictEqual(fakePanel.messages[0].type, 'loadLatestScreenshot');
    assert.strictEqual(fakePanel.messages[0].dataUrl, 'data:image/png;base64,QUJD');

    // canvasState 에코는 무시
    panels.handleWhiteboardFileChange({
      _source: 'canvasState',
      type: 'screenshot',
      image: 'data:image/png;base64,RUZH',
    });
    assert.strictEqual(fakePanel.messages.length, 1, 'canvasState must be ignored');

    // 드로잉 명령은 draw 메시지로 전달
    panels.handleWhiteboardFileChange({
      _source: 'mcp',
      commands: [{ type: 'rect', props: { left: 1, top: 1, width: 10, height: 10 } }],
    });
    assert.strictEqual(fakePanel.messages.length, 2);
    assert.strictEqual(fakePanel.messages[1].type, 'draw');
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
    const m = html.match(/<script>const VZ_STRINGS = ([\s\S]*?)<\/script>/);
    assert.ok(m, 'VZ_STRINGS script block present in dropzone html');
    assert.ok(!/<\/script/i.test(m[1]), 'no premature </script> inside the JSON payload');
    // fmt() substitutes {0} exactly once: a value containing {0} is inserted literally.
    assert.ok(html.includes("split('{0}')"), 'single-pass fmt template present');
  });

  await test('VisualVibePanels: canvasRaster writes screenshot-shaped state atomically; canvasState no longer writes', () => {
    const wbPath = path.join(SANDBOX, '.vibezoo-whiteboard.json');
    if (fs.existsSync(wbPath)) fs.unlinkSync(wbPath);
    const panels = new VisualVibePanels();
    panels.openWhiteboard();
    const panel = lastWebviewPanel;
    assert.ok(panel && panel.handlers.length === 1, 'webview message handler registered');
    const send = panel.handlers[0];

    const jpegUrl = 'data:image/jpeg;base64,/9j/4AAQSkZJRg==';
    send({ type: 'canvasRaster', dataUrl: jpegUrl, width: 1280, height: 720 });

    assert.ok(fs.existsSync(wbPath), 'state file written');
    const state = readJson(wbPath);
    assert.strictEqual(state._source, 'canvasState');
    assert.strictEqual(state.type, 'screenshot');
    assert.strictEqual(state.image, jpegUrl);
    assert.strictEqual(state.width, 1280);
    assert.strictEqual(state.height, 720);
    assert.ok(Number.isInteger(state.timestamp) && state.timestamp > 1e12, 'int64 ms timestamp');
    assert.ok(!('commands' in state), 'state file carries no vector commands');
    assert.ok(noTempLeftovers(SANDBOX), 'atomic write leaves no temp leftovers');

    // Vector path must no longer touch the state file.
    const before = fs.readFileSync(wbPath, 'utf-8');
    send({ type: 'canvasState', commands: [{ type: 'rect', props: { left: 1, top: 1, width: 2, height: 2 } }] });
    assert.strictEqual(fs.readFileSync(wbPath, 'utf-8'), before, 'canvasState no longer writes the state file');

    const html = panels.whiteboardHtml();
    assert.ok(html.includes("type: 'canvasRaster'"), 'webview posts canvasRaster');
    assert.ok(html.includes('toDataURL('), 'webview rasterizes the canvas');
    assert.ok(html.includes('getActiveObjects'), 'deleteSelected removes all active objects');
    panels.dispose();
  });

  await test('VisualVibePanels: capture is shell-free execFile with env-based path (S-SEC3)', () => {
    const src = fs.readFileSync(path.join(__dirname, '..', 'src', 'visual', 'VisualVibePanels.ts'), 'utf-8');
    assert.ok(src.includes("execFile('powershell.exe'"), 'must use execFile(powershell.exe)');
    assert.ok(src.includes('VIBEZOO_TMP_PNG'), 'tmp path passed via env, not interpolated');
    assert.ok(src.includes('windowsHide: true'), 'windowsHide must be set');
    const noBareExec = src.replace(/execFile/g, '').match(/[^a-zA-Z.]exec\(/);
    assert.ok(!noBareExec, 'bare shell exec( must not be used');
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
    assert.deepStrictEqual(pkg.os, ['win32']);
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

  // \u2500\u2500 Summary \u2500───────────────────────────────────────────────────────
  console.log(`\n${passed} passed, ${failures.length} failed`);
  if (failures.length > 0) {
    process.exitCode = 1;
  }
}

main().catch((err) => {
  console.error('Fatal test runner error:', err);
  process.exitCode = 1;
});
