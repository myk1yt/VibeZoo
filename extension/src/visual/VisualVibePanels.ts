// VibeZoo Wave 5: Visual Vibe 통합 패널
// Whiteboard, UI Preview, Diagram, Dropzone Webview 패널 생성
// AI가 MCP 도구(draw_on_whiteboard, open_whiteboard)를 호출하면
// 파일 감시를 통해 자동으로 패널을 열고 그림을 렌더링한다.
//
// 2026-05-27 정리: mtime 이중 검사 버그, acquireVsCodeApi 1회 호출, 디바운스,
//   addImageToCanvas 유틸, DrawCommand 타입, switch 메시지 처리.
// 2026-12 wave3: 패널별 nonce CSP + 번들 media/fabric.min.js(FIX-072),
//   ready 게이트 메시지 큐 + replace 렌더(FIX-057), 드롭 소스/파일명 검증(FIX-018),
//   ?? 좌표 폴백(FIX-056), 픽커/캡처/키보드/멀티루트 에지(FIX-082).

import * as vscode from 'vscode';
import * as fs from 'fs';
import * as path from 'path';
import * as os from 'os';
import * as crypto from 'crypto';
import { execFile } from 'child_process';
import { writeJsonAtomicSync, readJsonSafeSync, DEFAULT_MAX_JSON_BYTES } from '../platform/AtomicFs';
import { ErrorDashboard, escapeHtml } from './ErrorDashboard';
import { workspaceKey, vibezooHome } from '../shared/workspaceKey';

// ── 상수 ──────────────────────────────────────────────────
// Whiteboard IPC is scoped per workspace: <VIBEZOO_HOME>/workspaces/<key>/
// workspaceKey/vibezooHome live in '../shared/workspaceKey' (native parity).
const workspaceRoot = (): string | undefined =>
  vscode.workspace.workspaceFolders?.[0]?.uri.fsPath;
const WB_FILE = (): string => {
  const ws = workspaceRoot();
  return ws
    ? path.join(vibezooHome(), 'workspaces', workspaceKey(ws), 'whiteboard.json')
    : path.join(os.homedir(), '.vibezoo-whiteboard.json');
};
const WB_ACTION_FILE = (): string => {
  const ws = workspaceRoot();
  return ws
    ? path.join(vibezooHome(), 'workspaces', workspaceKey(ws), 'whiteboard-action.json')
    : path.join(os.homedir(), '.vibezoo-whiteboard-action.json');
};
const UI_ACTION_FILE = (): string => {
  const ws = workspaceRoot();
  return ws
    ? path.join(vibezooHome(), 'workspaces', workspaceKey(ws), 'ui-action.json')
    : path.join(os.homedir(), '.vibezoo-ui-action.json');
};
const DZ_ACTION_FILE = (): string => {
  const ws = workspaceRoot();
  return ws
    ? path.join(vibezooHome(), 'workspaces', workspaceKey(ws), 'dropzone-action.json')
    : path.join(os.homedir(), '.vibezoo-dropzone-action.json');
};
const UPLOADS_DIR = (): string => {
  const ws = workspaceRoot();
  return ws
    ? path.join(vibezooHome(), 'workspaces', workspaceKey(ws), 'uploads')
    : path.join(os.homedir(), '.vibezoo-uploads');
};
const DZ_SESSION_FILE = () => path.join(UPLOADS_DIR(), 'dz_session.json');
const LATEST_UPLOAD_FILE = () => path.join(UPLOADS_DIR(), 'latest.json');
const getDateString = (): string => {
  const d = new Date();
  return `${d.getFullYear()}-${String(d.getMonth() + 1).padStart(2, '0')}-${String(d.getDate()).padStart(2, '0')}`;
};
const DROPZONE_CACHE_DIR = () => path.join(UPLOADS_DIR(), getDateString());

// ── 웹뷰 CSP / nonce ──────────────────────────────────────
// 패널마다 실제로 쓰는 지시어만 연다. Fabric.js와 Mermaid.js 모두 CDN이 아니라
// VSIX에 번들된 media/*.min.js를 webview URI로 로드한다.
/** webview.cspSource를 읽을 수 없는 환경(테스트 목 등)의 기본 출처. */
const FALLBACK_CSP_SOURCE = 'https://*.vscode-cdn.net';

const cspSourceOf = (webview?: vscode.Webview): string => {
  const source = (webview as { cspSource?: string } | undefined)?.cspSource;
  return typeof source === 'string' && source ? source : FALLBACK_CSP_SOURCE;
};
const newNonce = (): string => crypto.randomBytes(16).toString('hex');

/** Whiteboard: 번들 스크립트 + nonce 인라인 스크립트만. CDN/eval/connect 없음. */
export function whiteboardCsp(cspSource: string, nonce: string): string {
  return `default-src 'none'; script-src ${cspSource} 'nonce-${nonce}'; style-src 'unsafe-inline'; img-src ${cspSource} data: blob:;`;
}
/** Dropzone: nonce 인라인 스크립트만. eval/connect/https 없음. */
export function dropzoneCsp(cspSource: string, nonce: string): string {
  return `default-src 'none'; script-src 'nonce-${nonce}'; style-src 'unsafe-inline'; img-src ${cspSource} data: blob:;`;
}
/** UI Preview: nonce-only scripts + sandboxed srcdoc iframe (inline script tags are nonce-stamped). */
export function uiPreviewCsp(cspSource: string, nonce: string): string {
  return `default-src 'none'; script-src 'nonce-${nonce}'; style-src 'unsafe-inline'; img-src ${cspSource} data: blob:; frame-src 'self' data: blob:;`;
}
/** Diagram: bundled local Mermaid.js + strict nonce CSP (no CDN, no unsafe-eval, no connect-src). */
export function diagramCsp(cspSource: string, nonce: string): string {
  return `default-src 'none'; script-src ${cspSource} 'nonce-${nonce}'; style-src 'unsafe-inline'; img-src ${cspSource} data: blob:; font-src data:;`;
}

// ── Dropzone 소스 검증 (FIX-018, FUP-023) ──────────────────
export const LOCAL_DROP_MAX_BYTES = 50 * 1024 * 1024;

const SENSITIVE_PATH_CHAINS: readonly string[][] = [
  ['.ssh'],
  ['.aws'],
  ['.gnupg'],
  ['.kube'],
  ['.docker'],
  ['.config', 'gh'],
  ['.gemini'],
  ['.claude'],
  ['.vibezoo', 'config.json'],
  ['appdata', 'roaming', 'code', 'user', 'globalstorage'],
  ['appdata', 'roaming', 'code - insiders', 'user', 'globalstorage'],
  ['library', 'application support', 'code', 'user', 'globalstorage'],
  ['library', 'application support', 'code - insiders', 'user', 'globalstorage'],
  ['.config', 'code', 'user', 'globalstorage'],
  ['.config', 'code - insiders', 'user', 'globalstorage'],
];

const SENSITIVE_BASENAMES: ReadonlySet<string> = new Set([
  '.npmrc',
  '.git-credentials',
  '.netrc',
  '_netrc',
  '.pypirc',
  'id_rsa',
  'id_ed25519',
  'credentials.json',
]);

/** Return true for UNC paths (`\\server\share`, `//server/share`, and mixed-separator spellings) and Win32 device paths (`\\?\`, `\\.\`). */
export function isUncOrDevicePath(sourcePath: string): boolean {
  const raw = String(sourcePath ?? '').trim();
  // Normalize first: win32 accepts '/' as a separator, so `\/server/share`
  // resolves to a real UNC path even though it matches neither literal prefix.
  const normalized = path.win32.normalize(raw);
  return normalized.startsWith('\\\\');
}

/**
 * 웹뷰가 보낸 fileName을 안전한 basename으로 정규화한다.
 * "../.." 같은 경로 조각은 basename으로 제거되고 허용 문자만 남는다. 사용 불가면 ''.
 */
export function sanitizeDropFileName(fileName: unknown): string {
  const raw = String(fileName ?? 'upload.bin').replace(/\\/g, '/');
  const base = path.basename(raw);
  const safe = base.replace(/[^A-Za-z0-9._-]/g, '_');
  if (!safe || safe === '.' || safe === '..') return '';
  return safe;
}

/** candidatePath가 parentDir의 자식인지(path.resolve 기준) 검사한다. */
export function isPathInsideDir(parentDir: string, candidatePath: string): boolean {
  const parent = path.resolve(parentDir);
  const candidate = path.resolve(candidatePath);
  const prefix = parent.endsWith(path.sep) ? parent : parent + path.sep;
  if (process.platform === 'win32') {
    return candidate.toLowerCase().startsWith(prefix.toLowerCase());
  }
  return candidate.startsWith(prefix);
}

/** Block credential dirs, sensitive dotfiles, external .env files, and Windows system dirs. */
export function isSensitiveSourcePath(sourcePath: string): boolean {
  const raw = String(sourcePath ?? '');
  const segments = raw.split(/[\\/]+/).filter(Boolean).map((s) => s.toLowerCase());
  for (const chain of SENSITIVE_PATH_CHAINS) {
    for (let i = 0; i + chain.length <= segments.length; i++) {
      let matched = true;
      for (let j = 0; j < chain.length; j++) {
        if (segments[i + j] !== chain[j]) { matched = false; break; }
      }
      if (matched) return true;
    }
  }
  const baseName = segments.length > 0 ? segments[segments.length - 1] : '';
  if (SENSITIVE_BASENAMES.has(baseName)) return true;
  if (baseName === '.env' || baseName.startsWith('.env.')) {
    const folders = vscode.workspace.workspaceFolders;
    const inOpenWorkspace = !!folders && path.isAbsolute(raw) &&
      folders.some((f) => isPathInsideDir(f.uri.fsPath, raw));
    if (!inOpenWorkspace) return true;
  }
  const normalized = raw.replace(/\//g, '\\').toLowerCase();
  if (/^c:\\windows(\\|$)/.test(normalized)) return true;
  const systemRoot = process.env.SystemRoot || process.env.WINDIR;
  if (systemRoot) {
    const root = path.resolve(systemRoot).replace(/\//g, '\\').toLowerCase().replace(/\\+$/, '');
    if (normalized === root || normalized.startsWith(root + '\\')) return true;
  }
  return false;
}

/** Resolve the absolute path to Windows PowerShell to avoid PATH hijacking. */
export function resolvePowerShellExecutable(env: NodeJS.ProcessEnv = process.env): string {
  return path.join(
    env.SystemRoot || 'C:\\Windows',
    'System32',
    'WindowsPowerShell',
    'v1.0',
    'powershell.exe',
  );
}

const MIME_BY_EXT: Record<string, string> = {
  '.png': 'image/png',
  '.jpg': 'image/jpeg',
  '.jpeg': 'image/jpeg',
  '.gif': 'image/gif',
  '.webp': 'image/webp',
  '.bmp': 'image/bmp',
  '.svg': 'image/svg+xml',
  '.txt': 'text/plain',
  '.md': 'text/markdown',
  '.json': 'application/json',
  '.csv': 'text/csv',
  '.pdf': 'application/pdf',
  '.html': 'text/html',
  '.htm': 'text/html',
  '.zip': 'application/zip',
};

/** 확장자 기반 MIME. 모든 파일을 image/png로 거짓 기록하지 않는다 (FIX-082). */
export function mimeTypeForFileName(fileName: string): string {
  return MIME_BY_EXT[path.extname(String(fileName ?? '')).toLowerCase()] ?? 'application/octet-stream';
}

export function isImageFileName(fileName: string): boolean {
  return /\.(jpe?g|png|webp|gif|bmp)$/i.test(String(fileName ?? ''));
}

/**
 * ms-screenclip: 은 UWP 런처라 -Wait가 즉시 끝나 버린다. 스니핑 도구가 클립보드에
 * 이미지를 넣을 때까지 최대 30초 폴링한 뒤 PNG로 저장한다 (FIX-082).
 * 기존 클립보드 이미지는 (크기 + 중앙 픽셀) 서명으로 비교해 새 이미지만 채택한다.
 */
export function buildScreenclipScript(): string {
  return [
    'Add-Type -AssemblyName System.Windows.Forms',
    'Add-Type -AssemblyName System.Drawing',
    'function Get-ClipSig {',
    '  try {',
    '    $img = [System.Windows.Forms.Clipboard]::GetImage()',
    "    if (-not $img) { return 'none' }",
    '    $p = $img.GetPixel([int]($img.Width / 2), [int]($img.Height / 2))',
    "    $sig = [string]$img.Width + 'x' + [string]$img.Height + ':' + [string]$p.ToArgb()",
    '    $img.Dispose()',
    '    return $sig',
    "  } catch { return 'none' }",
    '}',
    '$before = Get-ClipSig',
    "Start-Process 'ms-screenclip:' -WindowStyle Hidden",
    '$deadline = (Get-Date).AddSeconds(30)',
    'while ((Get-Date) -lt $deadline) {',
    '  Start-Sleep -Milliseconds 250',
    '  $sig = Get-ClipSig',
    "  if ($sig -ne 'none' -and $sig -ne $before) { break }",
    '}',
    '$img = [System.Windows.Forms.Clipboard]::GetImage()',
    'if ($img -and $env:VIBEZOO_TMP_PNG) { $img.Save($env:VIBEZOO_TMP_PNG, [System.Drawing.Imaging.ImageFormat]::Png) }',
  ].join('\n');
}

// ── 직렬화 / ready 큐 (FIX-057, FIX-082) ───────────────────
/**
 * Promise 체인 직렬화기: 작업은 호출 순서대로 하나씩 실행된다.
 * 각 작업의 예외는 격리되어 다음 작업을 막지 않는다.
 */
export function createSerialQueue(): (task: () => Promise<void> | void) => Promise<void> {
  let tail: Promise<void> = Promise.resolve();
  return (task) => {
    const run = tail
      .then(() => task())
      .then(() => undefined, () => undefined);
    tail = run;
    return run;
  };
}

/**
 * ready 게이트 메시지 큐. 웹뷰가 스크립트 로드 후 {type:'ready'}를 보내기 전의
 * 메시지는 순서대로 버퍼링했다가 markReady()에서 flush한다. reset()은
 * 패널 생성/해제 시 호출해 미배달 메시지를 버리고 다시 대기 상태로 되돌린다.
 */
export class WebviewMessageQueue {
  private static readonly MAX_PENDING = 100;
  private _ready = false;
  private _pending: unknown[] = [];

  constructor(private readonly send: (message: unknown) => void) {}

  get ready(): boolean { return this._ready; }
  get pendingCount(): number { return this._pending.length; }

  post(message: unknown): void {
    if (this._ready) {
      this.send(message);
      return;
    }
    this._pending.push(message);
    if (this._pending.length > WebviewMessageQueue.MAX_PENDING) this._pending.shift();
  }

  markReady(): void {
    this._ready = true;
    const queued = this._pending;
    this._pending = [];
    for (const message of queued) this.send(message);
  }

  reset(): void {
    this._ready = false;
    this._pending = [];
  }
}

const WATCH_INTERVAL_MS = 500;
const STATE_DEBOUNCE_MS = 300;
/** Canvas raster snapshot: lossless PNG, content-cropped with padding, rendered at RASTER_SCALE x with an output long-edge cap. JPEG q0.85@1280px turned handwriting into noise. */
const RASTER_DEBOUNCE_MS = 500;
const RASTER_MAX_EDGE = 2048;
const RASTER_SCALE = 2;
const RASTER_PADDING = 24;
const RESIZE_DEBOUNCE_MS = 100;
const CAPTURE_READ_DELAY_MS = 500;
const CAPTURE_TIMEOUT_MS = 60000;
const UI_PREVIEW_FALLBACK_MS = 600;
const IMAGE_MAX_WIDTH = 600;
const IMAGE_SCALE_FACTOR = 0.8;

const log = (msg: string, ...args: any[]) => {
  if (process.env.VIBEZOO_DEBUG) console.log(`[VibeZoo::Visual] ${msg}`, ...args);
};

// ── 웹뷰 언어 / 방향 ──────────────────────────────────────
// vscode.l10n은 호스트 전용이라 웹뷰 스크립트는 번역된 사전을 VZ_STRINGS로 주입받는다.
const webviewLang = (): string => vscode.env.language || 'en';
const webviewDir = (): 'rtl' | 'ltr' =>
  ['ar', 'he'].includes(webviewLang().split('-')[0]) ? 'rtl' : 'ltr';
const webviewRootAttrs = (): string =>
  `dir="${webviewDir()}" lang="${escapeHtml(webviewLang())}"`;
const webviewStringsScript = (strings: Record<string, string>, nonce: string): string =>
  `<script nonce="${nonce}">const VZ_STRINGS = ${JSON.stringify(strings).replace(/<\//g, '<\\/')};</script>`;

// ── 타입 정의 ──────────────────────────────────────────────
interface Point2D { x: number; y: number; }

interface DrawCommand {
  type: 'polygon' | 'rect' | 'circle' | 'line' | 'text' | 'arrow' | 'freehand' | 'clear' | 'image';
  props?: Record<string, any>;
}

interface WatchFileContent {
  _source?: string;
  /** 캔버스 래스터 스냅샷을 쓴 주체 마커 — 자체 쓰기 에코 차단용. */
  _writer?: string;
  type?: string;
  image?: string;
  /** 캔버스 래스터(debounced) 스냅샷. commands/image와 분리된 필드 (FIX-057). */
  raster_base64?: string;
  width?: number;
  height?: number;
  /** Crop origin (canvas px) and render scale: image px -> canvas px is x=origin_left+px/scale. */
  origin_left?: number;
  origin_top?: number;
  scale?: number;
  title?: string;
  commands?: DrawCommand[];
  action?: string;
  message?: string;
  code?: string;
  framework?: string;
  timestamp?: number;
}

/** dz_session.json / latest.json 공용 last_upload 엔트리 (§8.2 #5/#6) */
interface DropzoneUpload {
  file_path: string;
  file_name: string;
  size?: number;
  mime_type?: string;
  timestamp: number;
}

// ── 유틸 ──────────────────────────────────────────────────
function debounce<T extends (...args: any[]) => void>(fn: T, delay: number): T {
  let timer: ReturnType<typeof setTimeout> | null = null;
  const debounced = (...args: any[]) => {
    if (timer !== null) clearTimeout(timer);
    timer = setTimeout(() => {
      timer = null;
      fn(...args);
    }, delay);
  };
  return debounced as unknown as T;
}

// ── 메인 클래스 ────────────────────────────────────────────
export class VisualVibePanels {
  private whiteboardPanel: vscode.WebviewPanel | null = null;
  private uiPreviewPanel: vscode.WebviewPanel | null = null;
  private diagramPanel: vscode.WebviewPanel | null = null;
  private dropzonePanel: vscode.WebviewPanel | null = null;
  private readonly homedir: string;
  private _activated = false;
  private _watching = false;
  private _watchPaths: string[] | undefined;
  private _watchFolderDisposable: vscode.Disposable | undefined;
  private _lastCommandsHash = '';
  private readonly wbQueue = new WebviewMessageQueue((message) => {
    const panel = this.whiteboardPanel;
    if (!panel) return;
    void panel.webview.postMessage(message);
  });
  private readonly enqueueIpc = createSerialQueue();

  /** P3: Error Dashboard 인스턴스 */
  private errorDashboard: ErrorDashboard;

  constructor() {
    this.homedir = os.homedir();
    this.errorDashboard = new ErrorDashboard();
  }

  // ── 수명주기 ──────────────────────────────────────────────

  activate(): void {
    if (this._activated) return;
    this._activated = true;
    this.startWatching();
    // 멀티루트: 워크스페이스 폴더가 바뀌면 workspace-scoped IPC 경로를 다시 계산한다.
    this._watchFolderDisposable = vscode.workspace.onDidChangeWorkspaceFolders?.(() => {
      this.refreshWorkspaceWatches();
    });
    log('VisualVibePanels activated (watching started)');
  }

  dispose(): void {
    this.stopWatching();
    this._watchFolderDisposable?.dispose();
    this._watchFolderDisposable = undefined;
    this.whiteboardPanel?.dispose();
    this.whiteboardPanel = null;
    this.resetWhiteboardWebviewState();
    this.uiPreviewPanel?.dispose();
    this.uiPreviewPanel = null;
    this.diagramPanel?.dispose();
    this.diagramPanel = null;
    this.dropzonePanel?.dispose();
    this.dropzonePanel = null;
    this.errorDashboard?.dispose();
  }

  /** 워크스페이스 루트 변경 시 감시 경로를 최신 경로로 다시 건다. */
  private refreshWorkspaceWatches(): void {
    if (!this._watching) return;
    this.stopWatching();
    this.startWatching();
  }

  private resetWhiteboardWebviewState(): void {
    this.wbQueue.reset();
    this._lastCommandsHash = '';
  }

  // ── 파일 감시 ─────────────────────────────────────────────

  /**
   * action 파일의 변경을 감지하여 콜백 실행.
   * @param filePath 감시할 파일 경로
   * @param lastMtime 마지막 mtime 기록 (객체 참조로 유지)
   * @param onChange 파일 내용이 변경되었을 때 실행할 콜백
   */
  private async handleFileChange(
    filePath: string,
    lastMtime: { current: number },
    onChange: (content: WatchFileContent) => void,
    retries = 5
  ): Promise<void> {
    try {
      if (!fs.existsSync(filePath)) return;
      const stat = fs.statSync(filePath);
      if (stat.mtimeMs <= lastMtime.current && retries === 5) return;
      if (stat.size > DEFAULT_MAX_JSON_BYTES) {
        log(`IPC file too large (${stat.size} bytes); ignored: ${filePath}`);
        return;
      }

      const contentStr = await fs.promises.readFile(filePath, 'utf-8');
      if (contentStr.length > DEFAULT_MAX_JSON_BYTES) {
        log(`IPC file too large (${contentStr.length} chars); ignored: ${filePath}`);
        return;
      }
      const content: WatchFileContent = JSON.parse(contentStr);
      lastMtime.current = stat.mtimeMs;
      onChange(content);
    } catch (err) {
      if (retries > 0) {
        await new Promise((resolve) => setTimeout(resolve, 200));
        await this.handleFileChange(filePath, lastMtime, onChange, retries - 1);
      }
    }
  }

  /** 현재 파일의 mtime 반환 (없으면 0) */
  private getCurrentMtime(filePath: string): number {
    try {
      return fs.statSync(filePath).mtimeMs;
    } catch {
      return 0;
    }
  }

  /**
   * 파일 감시 시작 (fs.watchFile 기반).
   * activate()에서 최초 1회 호출. 모든 IPC 처리는 enqueueIpc로 직렬화한다.
   */
  private startWatching(): void {
    if (this._watching) return;
    this._watching = true;

    const wbFile = WB_FILE();
    const wbAction = WB_ACTION_FILE();
    const uiAction = UI_ACTION_FILE();
    const dzAction = DZ_ACTION_FILE();
    this._watchPaths = [wbFile, wbAction, uiAction, dzAction];

    const lastWbMtime = { current: this.getCurrentMtime(wbFile) };
    const lastActionMtime = { current: this.getCurrentMtime(wbAction) };
    const lastUiMtime = { current: this.getCurrentMtime(uiAction) };
    const lastDzMtime = { current: this.getCurrentMtime(dzAction) };

    // ── whiteboard-action.json 감시 (open_whiteboard MCP 도구) ──
    fs.watchFile(wbAction, { interval: WATCH_INTERVAL_MS }, () => {
      void this.enqueueIpc(() => this.handleFileChange(wbAction, lastActionMtime, (content) => {
        this.handleWhiteboardAction(content);
      }));
    });

    // ── ui-action.json 감시 (open_ui_preview MCP 도구) ──
    fs.watchFile(uiAction, { interval: WATCH_INTERVAL_MS }, () => {
      void this.enqueueIpc(() => this.handleFileChange(uiAction, lastUiMtime, (content) => {
        if (content.action === 'open_ui') {
          this.openUIPreview(content.code || '', content.framework || 'react');
        }
      }));
    });

    // ── dropzone-action.json 감시 (open_dropzone MCP 도구) ──
    fs.watchFile(dzAction, { interval: WATCH_INTERVAL_MS }, () => {
      void this.enqueueIpc(() => this.handleFileChange(dzAction, lastDzMtime, (content) => {
        if (content.action === 'open') {
          this.openDropzone();
          if (content.message) {
            log(`Dropzone action: ${content.message}`);
          }
        }
      }));
    });

    // ── whiteboard.json 감시 (vz_whiteboard draw/capture) ──
    fs.watchFile(wbFile, { interval: WATCH_INTERVAL_MS }, () => {
      void this.enqueueIpc(() => this.handleFileChange(wbFile, lastWbMtime, (content) => {
        this.handleWhiteboardFileChange(content);
      }));
    });

    log('File watching started (fs.watchFile)');
  }

  /** whiteboard-action.json 처리: open / close / open_file_picker (B13) */
  handleWhiteboardAction(content: WatchFileContent): void {
    switch (content.action) {
      case 'open':
        this.openWhiteboard();
        if (content.message) {
          log(`Whiteboard action: ${content.message}`);
        }
        break;
      case 'close':
        this.whiteboardPanel?.dispose();
        break;
      case 'open_file_picker':
        void this.handleOpenFilePicker();
        break;
    }
  }

  /** whiteboard.json 처리: 스크린샷 렌더 분기 + 드로잉 명령 (B13, FIX-057) */
  handleWhiteboardFileChange(content: WatchFileContent): void {
    // canvasState 에코와 캔버스가 직접 쓴 래스터 스냅샷은 되돌려 그리지 않는다.
    if (content._source === 'canvasState') return;
    if (content._writer === 'canvasRaster') return;

    const commands = Array.isArray(content.commands) ? content.commands : [];

    // 스크린샷 렌더 분기: C++ capture 결과(풀해상도)를 즉시 캔버스에 로드.
    // capture 상태는 commands를 함께 보존하지만 화면에는 캡처 이미지를 띄운다.
    if (
      content.type === 'screenshot' &&
      typeof content.image === 'string' &&
      content.image
    ) {
      if (!this.whiteboardPanel) this.openWhiteboard();
      this.postToWhiteboard({ type: 'loadLatestScreenshot', dataUrl: content.image, silent: true });
      return;
    }

    if (commands.length === 0) return;

    if (!this.whiteboardPanel) this.openWhiteboard();

    // 동일 명령 재전송 억제 (패널 재생성 시 resetWhiteboardWebviewState가 해시를 비운다)
    const hash = JSON.stringify(commands);
    if (hash === this._lastCommandsHash) return;
    this._lastCommandsHash = hash;

    this.postToWhiteboard({ type: 'draw', commands, mode: 'replace' });
  }

  /** 파일 감시 중단 */
  private stopWatching(): void {
    if (!this._watching) return;
    const paths = this._watchPaths ??
      [WB_FILE(), WB_ACTION_FILE(), UI_ACTION_FILE(), DZ_ACTION_FILE()];
    for (const p of paths) {
      try { fs.unwatchFile(p); } catch { /* ignore */ }
    }
    this._watchPaths = undefined;
    this._watching = false;
    log('File watching stopped');
  }

  // ── Whiteboard ───────────────────────────────────────────

  /** 웹뷰 ready 전 메시지는 큐에 버퍼링했다가 ready에서 flush한다. */
  private postToWhiteboard(message: unknown): void {
    this.wbQueue.post(message);
  }

  /** <extensionRoot>/media — VSIX에 번들된 정적 자산 디렉토리 */
  private mediaDir(): string {
    return path.join(path.resolve(__dirname, '..', '..'), 'media');
  }

  /** 번들된 media/fabric.min.js의 webview URI (CDN 미사용, FIX-072) */
  private fabricScriptUri(webview?: vscode.Webview): string {
    const uri = vscode.Uri.file(path.join(this.mediaDir(), 'fabric.min.js'));
    if (webview && typeof webview.asWebviewUri === 'function') {
      try {
        return webview.asWebviewUri(uri).toString();
      } catch { /* fall through */ }
    }
    return uri.fsPath;
  }

  /** Webview URI for the bundled local media/mermaid.min.js (no external CDN). */
  private mermaidScriptUri(webview?: vscode.Webview): string {
    const uri = vscode.Uri.file(path.join(this.mediaDir(), 'mermaid.min.js'));
    if (webview && typeof webview.asWebviewUri === 'function') {
      try {
        return webview.asWebviewUri(uri).toString();
      } catch { /* fall through */ }
    }
    return uri.fsPath;
  }

  /** Whiteboard 열기 — 번들 Fabric.js 기반 드로잉 캔버스 */
  openWhiteboard(): vscode.WebviewPanel {
    this.startWatching();

    if (this.whiteboardPanel) {
      this.whiteboardPanel.reveal(vscode.ViewColumn.Two);
      return this.whiteboardPanel;
    }

    this.resetWhiteboardWebviewState();

    const panel = vscode.window.createWebviewPanel(
      'vibezoo-whiteboard',
      vscode.l10n.t('🎨 VibeZoo Whiteboard'),
      vscode.ViewColumn.Two,
      {
        enableScripts: true,
        retainContextWhenHidden: true,
        localResourceRoots: [vscode.Uri.file(this.mediaDir())],
      },
    );
    this.whiteboardPanel = panel;

    panel.webview.html = this.whiteboardHtml(panel.webview);

    panel.webview.onDidReceiveMessage((message) => {
      switch (message.type) {
        case 'canvasRaster':
          this.handleCanvasRaster(
            message.dataUrl, message.width, message.height,
            message.originLeft, message.originTop, message.scale,
          );
          break;
        case 'canvasState':
          // Vector-command state writes are retired: the model reads the raster snapshot.
          break;
        case 'captureScreenshot':
          this.handleCaptureScreenshot();
          break;
        case 'ready':
          this.wbQueue.markReady();
          break;
      }
    });

    panel.onDidDispose(() => {
      if (this.whiteboardPanel === panel) this.whiteboardPanel = null;
      this.resetWhiteboardWebviewState();
    });
    return panel;
  }

  /**
   * 캔버스 래스터 스냅샷을 별도 필드(raster_base64)에 저장한다 (FIX-057).
   * commands 벡터 배열과 원본 screenshot(image) 데이터는 덮어쓰지 않고,
   * _writer:"canvasRaster" 마커로 파일 감시 에코 루프를 차단한다.
   */
  private handleCanvasRaster(
    dataUrl: unknown, width: unknown, height: unknown,
    originLeft?: unknown, originTop?: unknown, scale?: unknown,
  ): void {
    if (typeof dataUrl !== 'string' || !dataUrl.startsWith('data:image/')) return;
    const toDim = (v: unknown): number =>
      typeof v === 'number' && isFinite(v) && v > 0 ? Math.round(v) : 0;
    const toNum = (v: unknown): number | undefined =>
      typeof v === 'number' && isFinite(v) && v >= 0 ? v : undefined;

    const wbPath = WB_FILE();
    let base: Record<string, any> = {};
    if (fs.existsSync(wbPath)) {
      const existing = readJsonSafeSync<any>(wbPath);
      if (!existing || typeof existing !== 'object' || Array.isArray(existing)) {
        // 읽을 수 없거나 상한을 넘는 상태는 덮어쓰지 않는다 (명령 벡터 보존).
        log('canvasRaster skipped: existing whiteboard state is unreadable');
        return;
      }
      base = existing;
    }

    const next: Record<string, any> = {
      ...base,
      // A canvas edit supersedes any previous capture: retag so native read
      // prefers this fresh raster over the stale screenshot image (FIX-057).
      type: 'canvasState',
      _writer: 'canvasRaster',
      raster_base64: dataUrl,
      width: toDim(width),
      height: toDim(height),
      origin_left: toNum(originLeft) ?? 0,
      origin_top: toNum(originTop) ?? 0,
      scale: toNum(scale) ?? 1,
      timestamp: Date.now(),
    };
    try {
      writeJsonAtomicSync(wbPath, next);
    } catch { /* ignore */ }
  }

  /** 캡처 도구 실행 → 클립보드 이미지를 Whiteboard에 자동 로드 */
  private handleCaptureScreenshot(): void {
    const tmpFile = path.join(
      os.tmpdir(),
      `vibezoo-capture-${process.pid}-${crypto.randomBytes(8).toString('hex')}.png`,
    );

    const finalize = (err: Error | null): void => {
      if (err) {
        log('Capture tool error:', err.message);
        this.cleanupTempFile(tmpFile);
        return;
      }

      setTimeout(() => {
        try {
          if (fs.existsSync(tmpFile) && fs.statSync(tmpFile).size > 0) {
            const imgData = fs.readFileSync(tmpFile, 'base64');
            this.cleanupTempFile(tmpFile);
            this.postToWhiteboard({
              type: 'loadLatestScreenshot',
              dataUrl: `data:image/png;base64,${imgData}`,
            });
          } else {
            this.cleanupTempFile(tmpFile);
          }
        } catch (e: any) {
          log('Capture read error:', e.message);
          this.cleanupTempFile(tmpFile);
        }
      }, CAPTURE_READ_DELAY_MS);
    };

    if (process.platform === 'win32') {
      // S-SEC3/FUP-035: shell-free execFile with absolute powershell.exe path; pass tmpFile via env.
      execFile(resolvePowerShellExecutable(), ['-NoProfile', '-NonInteractive', '-Command', buildScreenclipScript()], {
        timeout: CAPTURE_TIMEOUT_MS,
        windowsHide: true,
        env: { ...process.env, VIBEZOO_TMP_PNG: tmpFile },
      }, (err) => finalize(err));
      return;
    }

    if (process.platform === 'darwin') {
      execFile('screencapture', ['-i', tmpFile], {
        timeout: CAPTURE_TIMEOUT_MS,
        windowsHide: true,
      }, (err) => finalize(err));
      return;
    }

    log('Capture not supported on this platform');
  }

  private cleanupTempFile(filePath: string): void {
    try { if (fs.existsSync(filePath)) fs.unlinkSync(filePath); } catch { /* ignore */ }
  }

  // ── UI Preview ───────────────────────────────────────────

  openUIPreview(initialCode?: string, _framework?: string): vscode.WebviewPanel {
    if (this.uiPreviewPanel) {
      this.uiPreviewPanel.reveal(vscode.ViewColumn.Two);
      if (initialCode) {
        this.uiPreviewPanel.webview.postMessage({ type: 'render', code: initialCode });
      }
      return this.uiPreviewPanel;
    }

    this.uiPreviewPanel = vscode.window.createWebviewPanel(
      'vibezoo-ui-preview',
      vscode.l10n.t('🖼️ VibeZoo UI Preview'),
      vscode.ViewColumn.Two,
      { enableScripts: true, retainContextWhenHidden: true, localResourceRoots: [] },
    );

    this.uiPreviewPanel.webview.html = this.uiPreviewHtml(this.uiPreviewPanel.webview);
    this.uiPreviewPanel.onDidDispose(() => { this.uiPreviewPanel = null; });

    // Webview 로드 완료 후 초기 코드 전송 (중복 방지)
    if (initialCode) {
      const panel = this.uiPreviewPanel;
      let sent = false;
      const onReady = (msg: any) => {
        if (msg.type === 'ready' && !sent) {
          sent = true;
          panel.webview.postMessage({ type: 'render', code: initialCode });
        }
      };
      panel.webview.onDidReceiveMessage(onReady);
      // fallback: ready 신호가 없어도 600ms 후 전송
      setTimeout(() => {
        if (!sent) {
          sent = true;
          try { panel.webview.postMessage({ type: 'render', code: initialCode }); } catch { /* ignore */ }
        }
      }, UI_PREVIEW_FALLBACK_MS);
    }

    return this.uiPreviewPanel;
  }

  // ── Diagram ──────────────────────────────────────────────

  openDiagram(diagramType?: string): vscode.WebviewPanel {
    if (this.diagramPanel) {
      this.diagramPanel.reveal(vscode.ViewColumn.Two);
      return this.diagramPanel;
    }

    this.diagramPanel = vscode.window.createWebviewPanel(
      'vibezoo-diagram',
      vscode.l10n.t('📊 VibeZoo Diagram'),
      vscode.ViewColumn.Two,
      {
        enableScripts: true,
        retainContextWhenHidden: true,
        localResourceRoots: [vscode.Uri.file(this.mediaDir())],
      },
    );

    this.diagramPanel.webview.html = this.diagramHtml(diagramType, this.diagramPanel.webview);
    this.diagramPanel.onDidDispose(() => { this.diagramPanel = null; });
    return this.diagramPanel;
  }

  // ── Error Dashboard ───────────────────────────────────

  /** Error Dashboard 열기 (P3) */
  openErrorDashboard(): vscode.WebviewPanel {
    return this.errorDashboard.open();
  }

  // ── Dropzone ────────────────────────────────────────────

  /** 드랍존 열기 — 드래그앤드롭 / 파일 선택으로 이미지 업로드 */
  openDropzone(): vscode.WebviewPanel {
    if (this.dropzonePanel) {
      this.dropzonePanel.reveal(vscode.ViewColumn.Two);
      return this.dropzonePanel;
    }

    const uploadsDir = UPLOADS_DIR();
    try { fs.mkdirSync(uploadsDir, { recursive: true }); } catch { /* ignore */ }

    this.dropzonePanel = vscode.window.createWebviewPanel(
      'vibezoo-dropzone',
      vscode.l10n.t('📸 VibeZoo Drop Zone'),
      vscode.ViewColumn.Two,
      {
        enableScripts: true,
        retainContextWhenHidden: true,
        localResourceRoots: [vscode.Uri.file(uploadsDir)],
      },
    );

    this.dropzonePanel.webview.html = this.dropzoneHtml(this.dropzonePanel.webview);

    this.dropzonePanel.webview.onDidReceiveMessage((message) => {
      switch (message.type) {
        case 'uploadFile':
          this.handleDropzoneUpload(message.fileName, message.data, message.mimeType);
          break;
        case 'uploadLocalFile':
          this.handleLocalFileDrop(message.filePath, message.fileName);
          break;
      }
    });

    this.dropzonePanel.onDidDispose(() => { this.dropzonePanel = null; });
    return this.dropzonePanel;
  }

  /**
   * 드랍존 절대 경로 파일 복사 (FIX-018).
   * 웹뷰가 보낸 fileName/sourcePath는 신뢰하지 않는다: basename+정규화, cache 내부
   * containment, lstat 일반 파일만, 50 MiB 상한, 자격증명/시스템 경로 차단.
   */
  private async handleLocalFileDrop(sourcePath: string, fileName: string): Promise<void> {
    try {
      const cacheDir = path.resolve(DROPZONE_CACHE_DIR());

      const safeBaseName = sanitizeDropFileName(fileName);
      if (!safeBaseName) {
        throw new Error(vscode.l10n.t('Drop rejected: invalid file name.'));
      }

      fs.mkdirSync(cacheDir, { recursive: true });
      const safeName = `drop_${Date.now()}_${safeBaseName}`;
      const destPath = path.resolve(cacheDir, safeName);
      if (!isPathInsideDir(cacheDir, destPath)) {
        throw new Error(vscode.l10n.t('Drop rejected: destination escapes the upload cache.'));
      }

      if (typeof sourcePath !== 'string' || sourcePath.trim() === '') {
        throw new Error(vscode.l10n.t('Drop rejected: source file not found.'));
      }
      // Reject UNC/device paths BEFORE lstatSync to prevent outbound SMB NTLMv2 leaks.
      if (isUncOrDevicePath(sourcePath)) {
        throw new Error(vscode.l10n.t('Drop rejected: protected system or credential location.'));
      }
      if (isSensitiveSourcePath(sourcePath)) {
        throw new Error(vscode.l10n.t('Drop rejected: protected system or credential location.'));
      }
      let linkStat: fs.Stats;
      try {
        linkStat = fs.lstatSync(sourcePath);
      } catch {
        throw new Error(vscode.l10n.t('Drop rejected: source file not found.'));
      }
      // 심볼릭 링크/디렉토리/디바이스는 거부
      if (linkStat.isSymbolicLink() || !linkStat.isFile()) {
        throw new Error(vscode.l10n.t('Drop rejected: source is not a regular file.'));
      }

      let realSource = sourcePath;
      try {
        realSource = fs.realpathSync.native(sourcePath);
      } catch { /* keep original */ }
      if (isUncOrDevicePath(realSource) || isSensitiveSourcePath(realSource)) {
        throw new Error(vscode.l10n.t('Drop rejected: protected system or credential location.'));
      }

      const sourceStat = fs.statSync(realSource);
      if (!sourceStat.isFile()) {
        throw new Error(vscode.l10n.t('Drop rejected: source is not a regular file.'));
      }
      if (sourceStat.size > LOCAL_DROP_MAX_BYTES) {
        throw new Error(vscode.l10n.t('Drop rejected: file exceeds the 50 MB limit.'));
      }

      fs.copyFileSync(realSource, destPath);
      const stat = fs.statSync(destPath);

      // B13: 듀얼 드랍 경로 모두 dz_session.json + latest.json에 원자적 기록
      this.recordUpload(destPath, safeName, stat.size, mimeTypeForFileName(safeName));

      // 2. LLM(에이전트)에게 제어권 넘기기: 클립보드에 경로 복사 후 알림
      const isImage = isImageFileName(safeName);
      // Localized label for the user-facing toast; the LLM prompt below stays
      // fully English (it is pasted into an AI chat for the LLM to read).
      const fileTypeLabel = isImage ? vscode.l10n.t('Image File') : vscode.l10n.t('Document File');
      const fileTypeLabelEn = isImage ? 'image file' : 'document file';

      // LLM prompt stays in English: it is pasted into an AI chat for the LLM to read.
      const llmPrompt = `[Drop Zone upload notification]\nI just uploaded the ${fileTypeLabelEn}.\nFile path: ${destPath}\n\nPlease read this file and tell me what you would like me to do with it. (Ask for any analysis or coding you want.)`;
      await vscode.env.clipboard.writeText(llmPrompt);

      vscode.window.showInformationMessage(vscode.l10n.t('✅ {0} uploaded. (Path copied to clipboard. Paste it in chat to instruct the LLM!)', fileTypeLabel));

      console.log(`[VibeZoo] Local Dropzone file copied: ${destPath} (${stat.size} bytes)`);

      const webviewUri = this.dropzonePanel?.webview.asWebviewUri(vscode.Uri.file(destPath)).toString();

      this.dropzonePanel?.webview.postMessage({
        type: 'uploadComplete',
        path: destPath,
        size: stat.size,
        fileName: safeName,
        webviewUri: webviewUri
      });
    } catch (e: any) {
      console.log(`[VibeZoo] Local Dropzone error: ${e.message}`);
      this.dropzonePanel?.webview.postMessage({
        type: 'uploadError',
        error: e.message,
      });
    }
  }

  /** 드랍존 파일 업로드 처리 — Temp 폴더에 저장 */
  private async handleDropzoneUpload(fileName: string, dataBase64: string, mimeType: string): Promise<void> {
    try {
      const cacheDir = path.resolve(DROPZONE_CACHE_DIR());
      fs.mkdirSync(cacheDir, { recursive: true });

      let ext = path.extname(String(fileName ?? ''));
      if (!ext) {
        const mimeMap: Record<string, string> = {
          'image/png': '.png',
          'image/jpeg': '.jpg',
          'image/gif': '.gif',
          'image/webp': '.webp',
          'image/bmp': '.bmp',
          'image/svg+xml': '.svg',
          'text/plain': '.txt',
          'application/pdf': '.pdf',
        };
        ext = mimeMap[mimeType] || '.bin';
      }
      // 웹뷰가 보낸 확장자에서 경로/특수 문자를 제거한다.
      ext = ext.replace(/[^A-Za-z0-9.]/g, '');
      if (!ext || ext === '.') ext = '.bin';

      const safeName = `upload_${Date.now()}${ext}`;
      const destPath = path.resolve(cacheDir, safeName);
      if (!isPathInsideDir(cacheDir, destPath)) {
        throw new Error(vscode.l10n.t('Drop rejected: destination escapes the upload cache.'));
      }

      const raw = String(dataBase64 ?? '').replace(/^data:[^;]+;base64,/, '').replace(/\s+/g, '');
      const padding = raw.endsWith('==') ? 2 : raw.endsWith('=') ? 1 : 0;
      const estimatedBytes = Math.floor((raw.length * 3) / 4) - padding;
      if (estimatedBytes > LOCAL_DROP_MAX_BYTES) {
        throw new Error(vscode.l10n.t('Drop rejected: file exceeds the 50 MB limit.'));
      }
      const buffer = Buffer.from(raw, 'base64');
      if (buffer.length > LOCAL_DROP_MAX_BYTES) {
        throw new Error(vscode.l10n.t('Drop rejected: file exceeds the 50 MB limit.'));
      }
      fs.writeFileSync(destPath, buffer);

      // 2. LLM(에이전트)에게 제어권 넘기기: 클립보드에 경로 복사 후 알림
      const isImage = isImageFileName(safeName);
      // Localized label for the user-facing toast; the LLM prompt below stays
      // fully English (it is pasted into an AI chat for the LLM to read).
      const fileTypeLabel = isImage ? vscode.l10n.t('Image File') : vscode.l10n.t('Document File');
      const fileTypeLabelEn = isImage ? 'image file' : 'document file';

      // LLM prompt stays in English: it is pasted into an AI chat for the LLM to read.
      const llmPrompt = `[Drop Zone upload notification]\nI just uploaded the ${fileTypeLabelEn}.\nFile path: ${destPath}\n\nPlease read this file and tell me what you would like me to do with it. (Ask for any analysis or coding you want.)`;
      await vscode.env.clipboard.writeText(llmPrompt);

      vscode.window.showInformationMessage(vscode.l10n.t('✅ {0} uploaded. (Path copied to clipboard. Paste it in chat to instruct the LLM!)', fileTypeLabel));

      console.log(`[VibeZoo] Dropzone upload saved: ${destPath} (${buffer.length} bytes)`);

      this.dropzonePanel?.webview.postMessage({
        type: 'uploadComplete',
        path: destPath,
        size: buffer.length,
        fileName: safeName,
      });

      // 업로드 레지스트리 기록 (LLM이 파일 경로 알 수 있도록)
      // B13: 듀얼 드랍 경로 모두 dz_session.json + latest.json에 원자적 기록
      this.recordUpload(destPath, safeName, buffer.length, mimeType || mimeTypeForFileName(safeName));
    } catch (e: any) {
      console.log(`[VibeZoo] Dropzone upload error: ${e.message}`);
      this.dropzonePanel?.webview.postMessage({
        type: 'uploadError',
        error: e.message,
      });
    }
  }

  // ── HTML 템플릿 ──────────────────────────────────────────

  /**
   * open_file_picker: 고유 파일명 picker_<ts>_<basename>과 확장자 기반 MIME으로
   * 워크스페이스 uploads/<YYYY-MM-DD>/ 캐시에 저장한다 (B13, FIX-082).
   */
  private async handleOpenFilePicker(): Promise<void> {
    try {
      const picked = await vscode.window.showOpenDialog({
        canSelectFiles: true,
        canSelectFolders: false,
        canSelectMany: false,
        filters: {
          'Images': ['png', 'jpg', 'jpeg', 'webp', 'bmp', 'gif'],
          'All Files': ['*'],
        },
      });
      const srcPath = picked?.[0]?.fsPath;
      if (!srcPath) return;

      const cacheDir = path.resolve(DROPZONE_CACHE_DIR());
      fs.mkdirSync(cacheDir, { recursive: true });

      const baseName = sanitizeDropFileName(path.basename(srcPath)) || 'picked.bin';
      const safeName = `picker_${Date.now()}_${baseName}`;
      const destPath = path.resolve(cacheDir, safeName);
      if (!isPathInsideDir(cacheDir, destPath)) {
        log('open_file_picker rejected: destination escapes the upload cache');
        return;
      }

      fs.copyFileSync(srcPath, destPath);
      const stat = fs.statSync(destPath);
      this.recordUpload(destPath, safeName, stat.size, mimeTypeForFileName(safeName));

      const isImage = isImageFileName(safeName);
      const fileTypeLabelEn = isImage ? 'image file' : 'document file';

      // LLM prompt stays in English: it is pasted into an AI chat for the LLM to read.
      const llmPrompt = `[Drop Zone upload notification]\nI just uploaded the ${fileTypeLabelEn}.\nFile path: ${destPath}\n\nPlease read this file and tell me what you would like me to do with it. (Ask for any analysis or coding you want.)`;
      await vscode.env.clipboard.writeText(llmPrompt);
      if (isImage) {
        vscode.window.showInformationMessage(vscode.l10n.t('✅ Image saved: {0}', destPath));
      } else {
        vscode.window.showInformationMessage(
          vscode.l10n.t('✅ {0} uploaded. (Path copied to clipboard. Paste it in chat to instruct the LLM!)', vscode.l10n.t('Document File')),
        );
      }
    } catch (e: any) {
      log('open_file_picker error:', e?.message);
    }
  }

  /**
   * 듀얼 드랍 경로 공용 업로드 기록 (B13):
   * 워크스페이스 uploads/dz_session.json(canonical, history 최대 10)과
   * uploads/latest.json(레거시 미러)을 모두 원자적으로 기록 (§8.2 #5/#6).
   */
  private recordUpload(destPath: string, fileName: string, size: number, mimeType?: string): void {
    try {
      const uploadsDir = UPLOADS_DIR();
      fs.mkdirSync(uploadsDir, { recursive: true });

      const now = Date.now();
      const lastUpload: DropzoneUpload = {
        file_path: destPath,
        file_name: fileName,
        size,
        mime_type: mimeType,
        timestamp: now,
      };

      // 1) dz_session.json — canonical Dropzone 상태 (§8.2 #5)
      const sessionPath = DZ_SESSION_FILE();
      const existing = readJsonSafeSync<any>(sessionPath);
      let startedAt = now;
      let history: any[] = [];
      if (existing && typeof existing === 'object') {
        if (typeof existing.started_at === 'number') startedAt = existing.started_at;
        if (Array.isArray(existing.history)) history = existing.history;
      }
      history.unshift(lastUpload);
      if (history.length > 10) history = history.slice(0, 10);
      writeJsonAtomicSync(sessionPath, {
        started_at: startedAt,
        action: 'upload',
        last_upload: lastUpload,
        history,
      });

      // 2) latest.json — 레거시 호환 미러 (§8.2 #6)
      writeJsonAtomicSync(LATEST_UPLOAD_FILE(), lastUpload);

      console.log(`[VibeZoo] Upload recorded: ${destPath} (${size} bytes)`);
    } catch (e: any) {
      log('recordUpload error:', e?.message);
    }
  }

  private whiteboardHtml(webview?: vscode.Webview): string {
    const nonce = newNonce();
    const csp = whiteboardCsp(cspSourceOf(webview), nonce);
    const fabricUri = escapeHtml(this.fabricScriptUri(webview));
    const presets = [
      { c: '#ffffff', n: vscode.l10n.t('White') },
      { c: '#ff6b6b', n: vscode.l10n.t('Red') },
      { c: '#ffd700', n: vscode.l10n.t('Yellow') },
      { c: '#6acb6a', n: vscode.l10n.t('Green') },
      { c: '#4ec9ff', n: vscode.l10n.t('Blue') },
      { c: '#000000', n: vscode.l10n.t('Black') },
    ];
    const toolColorTitles = {
      draw: vscode.l10n.t('Draw color'),
      rect: vscode.l10n.t('Rectangle color'),
      text: vscode.l10n.t('Text color'),
    };
    return `<!DOCTYPE html>
<html ${webviewRootAttrs()}><head>
<meta charset="utf-8">
<meta http-equiv="Content-Security-Policy" content="${csp}">
<style>
  * { margin: 0; padding: 0; box-sizing: border-box; }
  :root{
    --bg:#1e1e1e; --chrome:#252526; --chrome-2:#2d2d30; --chrome-3:#37373d;
    --border:#3c3c3c; --border-strong:#454545;
    --fg:#cccccc; --fg-dim:#9d9d9d; --fg-faint:#808080;
    --accent:#3794ff; --danger:#f14c4c;
    --pen:#ffffff;            /* live stroke color, set from JS */
    --radius:4px;
  }
  body { overflow: hidden; background: var(--bg); font-family: sans-serif; }
  button{font:inherit;color:inherit;background:none;border:0;padding:0;cursor:pointer}
  button:focus-visible{outline:1px solid var(--accent);outline-offset:-1px}

  /* toolbar */
  #toolbar{position:fixed;inset-block-start:0;inset-inline-start:0;inset-inline-end:0;height:36px;display:flex;align-items:stretch;gap:2px;background:var(--chrome);
    border-block-end:1px solid var(--border);padding-inline:6px;user-select:none;z-index:10}
  .cluster{display:flex;align-items:stretch;gap:2px}
  .spacer{flex:1}
  .vsep{width:1px;background:var(--border);margin-block:8px;margin-inline:6px}

  /* split tool button */
  .tool{display:flex;align-items:stretch}
  .tool-main{position:relative;display:flex;align-items:center;gap:6px;
    padding-block:0;padding-inline:10px 6px;border-radius:var(--radius);color:var(--fg);white-space:nowrap}
  .tool-main:hover{background:var(--chrome-2)}
  .tool-main .glyph{font-size:14px;line-height:1}
  .tool-main .label{font-size:12px;padding-block-end:3px}
  .tool.is-active .tool-main{background:var(--chrome-3);box-shadow:inset 0 2px 0 0 var(--accent)}
  .tool-main .chip{position:absolute;inset-inline-start:10px;bottom:3px;inline-size:16px;height:3px;
    border-radius:2px;background:var(--pen);
    box-shadow:0 0 0 1px rgba(130,130,130,.55);transition:background-color .1s ease}
  .tool-caret{display:flex;align-items:center;justify-content:center;inline-size:24px;
    border-inline-start:1px solid var(--border);border-radius:var(--radius);color:var(--fg-dim)}
  .tool-caret:hover{background:var(--chrome-2);color:var(--fg)}
  .tool.is-active .tool-caret{border-inline-start-color:var(--border-strong)}
  .caret-tri{inline-size:0;block-size:0;border-inline:4px solid transparent;border-block-start:5px solid currentColor;
    transition:transform .12s ease}
  .tool-caret[aria-expanded="true"] .caret-tri{transform:rotate(180deg)}

  /* plain action buttons */
  .act{display:flex;align-items:center;gap:6px;padding-inline:10px;border-radius:var(--radius);color:var(--fg);white-space:nowrap}
  .act:hover{background:var(--chrome-2)}
  .act.danger:hover{background:rgba(241,76,76,.15);color:#ff9c9c}

  /* color popover */
  #colorPopover{position:fixed;z-index:50;min-inline-size:216px;background:var(--chrome);
    border:1px solid var(--border-strong);border-radius:6px;
    box-shadow:0 10px 28px rgba(0,0,0,.5),0 2px 8px rgba(0,0,0,.45);
    padding:10px 12px 12px;color:var(--fg);user-select:none}
  #colorPopover[data-side="down"]{transform-origin:top center;--pop-drift:-3px}
  #colorPopover[data-side="up"]{transform-origin:bottom center;--pop-drift:3px}
  #colorPopover.anim-in{animation:pop-in .14s ease-out}
  @keyframes pop-in{from{opacity:0;transform:scale(.96) translateY(var(--pop-drift))}
    to{opacity:1;transform:scale(1) translateY(0)}}
  @media (prefers-reduced-motion:reduce){#colorPopover.anim-in{animation:none}}

  .pop-head{display:flex;align-items:center;justify-content:space-between;gap:16px;margin-block-end:8px}
  .pop-title{font-size:12px;font-weight:600;color:var(--fg)}
  .pop-close{inline-size:24px;block-size:24px;flex:none;display:flex;align-items:center;justify-content:center;
    border-radius:var(--radius);color:var(--fg-dim);font-size:14px;line-height:1}
  .pop-close:hover{background:var(--chrome-2);color:var(--fg)}

  .swatches{display:grid;grid-template-columns:repeat(6,24px);gap:6px}
  .swatch{inline-size:24px;block-size:24px;border-radius:var(--radius);background:var(--c);
    box-shadow:inset 0 0 0 1px rgba(255,255,255,.28)}
  .swatch:hover{box-shadow:inset 0 0 0 1px rgba(255,255,255,.55)}
  .swatch.is-sel{box-shadow:0 0 0 2px var(--accent),inset 0 0 0 1px rgba(0,0,0,.45)}
  .swatch:focus-visible{outline:1px solid var(--accent);outline-offset:2px}

  .pop-divider{block-size:1px;background:var(--border);margin-block:10px}

  .custom-row{display:flex;align-items:center;gap:8px;padding:4px 6px;margin-inline:-6px;
    border-radius:var(--radius);cursor:pointer}
  .custom-row:hover{background:var(--chrome-2)}
  .custom-swatch{position:relative;inline-size:24px;block-size:24px;flex:none;border-radius:var(--radius);
    overflow:hidden;background:var(--pen);box-shadow:inset 0 0 0 1px var(--border-strong)}
  .custom-swatch input{appearance:none;-webkit-appearance:none;position:absolute;inset:0;
    inline-size:100%;block-size:100%;border:0;padding:0;margin:0;background:none;cursor:pointer}
  .custom-swatch input::-webkit-color-swatch-wrapper{padding:0}
  .custom-swatch input::-webkit-color-swatch{border:0;border-radius:0}

  .recent-head{font-size:10px;letter-spacing:.07em;text-transform:uppercase;color:var(--fg-dim);margin-block:0 6px}
  .recent-row{display:flex;flex-wrap:wrap;gap:6px}

  /* anchor notch; --notch-x is computed by JS in physical px from the popover's left edge */
  .notch{position:absolute;inline-size:10px;block-size:10px;left:var(--notch-x,50%);
    background:var(--chrome);transform:rotate(45deg)}
  #colorPopover[data-side="down"] .notch{inset-block-start:-6px;
    border-inline-start:1px solid var(--border-strong);border-block-start:1px solid var(--border-strong)}
  #colorPopover[data-side="up"] .notch{inset-block-end:-6px;
    border-inline-end:1px solid var(--border-strong);border-block-end:1px solid var(--border-strong)}

  #error-overlay { display: none; position: fixed; inset: 0; z-index: 100; background: #1e1e1e; color: #f44747; justify-content: center; align-items: center; flex-direction: column; gap: 12px; font-family: sans-serif; }
  #error-overlay.show { display: flex; }
  canvas { display: block; }
</style>
<script nonce="${nonce}" src="${fabricUri}"></script>
</head><body>
<div id="error-overlay">
  <h2>${vscode.l10n.t('⚠️ Cannot load Fabric.js')}</h2>
  <p>${vscode.l10n.t('The bundled Fabric.js file could not be loaded. Reinstall the VibeZoo extension.')}</p>
</div>
<div id="toolbar">
  <div class="cluster" role="toolbar" aria-label="${vscode.l10n.t('🎨 VibeZoo Whiteboard')}">
    <div class="tool is-active" data-tool="draw">
      <button class="tool-main" id="btnDraw" aria-pressed="true" title="${vscode.l10n.t('✏️ Draw')}">
        <span class="glyph" aria-hidden="true">✏️</span><span class="label">${vscode.l10n.t('✏️ Draw')}</span><span class="chip" aria-hidden="true"></span>
      </button>
      <button class="tool-caret" data-for="draw" title="${vscode.l10n.t('Draw color')}" aria-label="${vscode.l10n.t('Draw color')}" aria-haspopup="dialog" aria-expanded="false">
        <span class="caret-tri" aria-hidden="true"></span>
      </button>
    </div>
    <div class="tool" data-tool="rect">
      <button class="tool-main" id="btnRect" aria-pressed="false" title="${vscode.l10n.t('⬜ Rectangle')}">
        <span class="glyph" aria-hidden="true">⬜</span><span class="label">${vscode.l10n.t('⬜ Rectangle')}</span><span class="chip" aria-hidden="true"></span>
      </button>
      <button class="tool-caret" data-for="rect" title="${vscode.l10n.t('Rectangle color')}" aria-label="${vscode.l10n.t('Rectangle color')}" aria-haspopup="dialog" aria-expanded="false">
        <span class="caret-tri" aria-hidden="true"></span>
      </button>
    </div>
    <div class="tool" data-tool="text">
      <button class="tool-main" id="btnText" aria-pressed="false" title="${vscode.l10n.t('📝 Text')}">
        <span class="glyph" aria-hidden="true">📝</span><span class="label">${vscode.l10n.t('📝 Text')}</span><span class="chip" aria-hidden="true"></span>
      </button>
      <button class="tool-caret" data-for="text" title="${vscode.l10n.t('Text color')}" aria-label="${vscode.l10n.t('Text color')}" aria-haspopup="dialog" aria-expanded="false">
        <span class="caret-tri" aria-hidden="true"></span>
      </button>
    </div>
    <div class="tool" data-tool="select">
      <button class="tool-main" id="btnSelect" aria-pressed="false" title="${vscode.l10n.t('🖱️ Select')}">
        <span class="glyph" aria-hidden="true">🖱️</span><span class="label">${vscode.l10n.t('🖱️ Select')}</span>
      </button>
    </div>
  </div>
  <div class="spacer"></div>
  <div class="cluster">
    <button class="act" id="btnCapture" title="${vscode.l10n.t('📸 Capture')}">📸<span class="label">${vscode.l10n.t('📸 Capture')}</span></button>
    <button class="act" id="btnImage" title="${vscode.l10n.t('📷 Image')}">📷<span class="label">${vscode.l10n.t('📷 Image')}</span></button>
    <span class="vsep" aria-hidden="true"></span>
    <button class="act danger" id="btnDelete" title="${vscode.l10n.t('🗑️ Delete Selected')}">🗑️<span class="label">${vscode.l10n.t('🗑️ Delete Selected')}</span></button>
    <button class="act danger" id="btnClear" title="${vscode.l10n.t('🧹 Clear All')}">🧹<span class="label">${vscode.l10n.t('🧹 Clear All')}</span></button>
  </div>
  <input type="file" id="imgInput" accept="image/*" style="display:none">
</div>
<div id="colorPopover" data-side="down" role="dialog" aria-label="${vscode.l10n.t('Draw color')}" hidden>
  <div class="pop-head">
    <span class="pop-title" id="popTitle">${vscode.l10n.t('Draw color')}</span>
    <button class="pop-close" id="popClose" aria-label="${vscode.l10n.t('Close color picker')}" title="${vscode.l10n.t('Close color picker')}">×</button>
  </div>
  <div class="swatches" id="presetGrid"></div>
  <div class="pop-divider" aria-hidden="true"></div>
  <label class="custom-row" for="penColor">
    <span class="custom-swatch" aria-hidden="true"><input type="color" id="penColor" value="#ffffff"></span>
    <span>${vscode.l10n.t('Custom color…')}</span>
  </label>
  <div class="pop-divider" id="recentDivider" aria-hidden="true" hidden></div>
  <div id="recentBlock" hidden>
    <div class="recent-head">${vscode.l10n.t('Recent')}</div>
    <div class="recent-row" id="recentRow"></div>
  </div>
  <span class="notch" aria-hidden="true"></span>
</div>
<canvas id="c"></canvas>
<script nonce="${nonce}">
  // acquireVsCodeApi는 최초 1회만 호출. ready는 스크립트 최상단에서 보낸다:
  // 호스트는 ready를 받은 뒤에야 버퍼링해 둔 draw/capture 메시지를 flush한다.
  var vscode = typeof acquireVsCodeApi !== 'undefined' ? acquireVsCodeApi() : null;
  if (vscode) vscode.postMessage({ type: 'ready' });

  // ── 순수 기하 헬퍼 (테스트에서 그대로 추출해 검증한다) ──
  // 좌표 0을 보존해야 하므로 모든 폴백은 || 가 아니라 ?? 를 쓴다 (FIX-056).
  function vzLineGeometry(props) {
    var p = props ?? {};
    return { x1: p.x1 ?? 0, y1: p.y1 ?? 0, x2: p.x2 ?? 200, y2: p.y2 ?? 200 };
  }
  function vzArrowHeadPoints(x1, y1, x2, y2, headLen) {
    var len = headLen ?? 15;
    var angle = Math.atan2(y2 - y1, x2 - x1);
    return [
      { x: x2, y: y2 },
      { x: x2 - len * Math.cos(angle - Math.PI / 6), y: y2 - len * Math.sin(angle - Math.PI / 6) },
      { x: x2 - len * Math.cos(angle + Math.PI / 6), y: y2 - len * Math.sin(angle + Math.PI / 6) }
    ];
  }
  function vzRectGeometry(props) {
    var p = props ?? {};
    return {
      left: p.left ?? 100,
      top: p.top ?? 100,
      width: p.width ?? 200,
      height: p.height ?? 150,
      rx: p.rx ?? 0,
      ry: p.ry ?? 0
    };
  }
  function vzCircleGeometry(props) {
    var p = props ?? {};
    return { left: p.left ?? 100, top: p.top ?? 100, radius: p.radius ?? 80 };
  }
  function vzTextGeometry(props) {
    var p = props ?? {};
    return { left: p.left ?? 100, top: p.top ?? 100, width: p.width ?? 300, fontSize: p.fontSize ?? 20 };
  }
  function vzPolygonPoints(props) {
    var raw = (props ?? {}).points;
    if (!Array.isArray(raw)) return [];
    return raw.map(function (pt) {
      var q = pt ?? {};
      return { x: q.x ?? 0, y: q.y ?? 0 };
    });
  }
  function vzImageSource(props) {
    var p = props ?? {};
    var src = p.url ?? p.src;
    if (typeof src !== 'string' || src.indexOf('data:image/') !== 0) return '';
    // inline SVG is an XSS vector inside the webview: raster data URIs only
    if (src.toLowerCase().indexOf('data:image/svg+xml') === 0) return '';
    return src;
  }
  function vzFreehandPath(props) {
    var p = props ?? {};
    var raw = p.path ?? p.points;
    if (typeof raw === 'string' && raw) return raw;
    if (Array.isArray(raw) && raw.length > 0) {
      return raw.map(function (pt, i) {
        var q = pt ?? {};
        return (i === 0 ? 'M ' : 'L ') + (q.x ?? 0) + ' ' + (q.y ?? 0);
      }).join(' ');
    }
    return '';
  }

  function initWhiteboard() {
    var canvas = new fabric.Canvas('c', {
      isDrawingMode: true,
      selection: true,
      width: window.innerWidth,
      height: window.innerHeight,
      backgroundColor: '#1e1e1e'
    });
    canvas.freeDrawingBrush.width = 3;

    // ── 펜 색상 상태 + 색상 팝오버 (툴 캐럿에서 열림) ──
    var penColor = '#ffffff';
    var recentColors = [];
    var popOpenFor = null;
    var savedColor = null;
    var lastCaret = null;
    var PRESETS = ${JSON.stringify(presets)};
    var TOOL_COLOR_TITLES = ${JSON.stringify(toolColorTitles)};

    function setPenColor(c) {
      penColor = c;
      canvas.freeDrawingBrush.color = c;
      document.documentElement.style.setProperty('--pen', c);
      var input = document.getElementById('penColor');
      if (input && input.value !== c) input.value = c;
      document.querySelectorAll('#colorPopover .swatch').forEach(function (b) {
        var sel = b.getAttribute('data-color') === c;
        b.classList.toggle('is-sel', sel);
        b.setAttribute('aria-pressed', String(sel));
      });
    }
    function isPresetColor(h) { return PRESETS.some(function (p) { return p.c === h; }); }
    function renderRecents() {
      var row = document.getElementById('recentRow');
      row.textContent = '';
      recentColors.forEach(function (h) { row.appendChild(buildSwatch(h, h)); });
      var empty = recentColors.length === 0;
      document.getElementById('recentBlock').hidden = empty;
      document.getElementById('recentDivider').hidden = empty;
    }
    function pushRecent(h) {
      if (isPresetColor(h)) return;
      recentColors = [h].concat(recentColors.filter(function (x) { return x !== h; })).slice(0, 8);
      renderRecents();
    }
    function commitColor(h) { h = h.toLowerCase(); setPenColor(h); pushRecent(h); }
    function buildSwatch(color, name) {
      var b = document.createElement('button');
      b.className = 'swatch';
      b.setAttribute('data-color', color);
      b.style.setProperty('--c', color);
      b.title = name;
      b.setAttribute('aria-label', name);
      b.setAttribute('aria-pressed', 'false');
      b.addEventListener('click', function () { commitColor(color); closePopover(true); });
      b.addEventListener('pointerenter', function () { if (popOpenFor) setPenColor(color); });
      b.addEventListener('focusin', function () { if (popOpenFor) setPenColor(color); });
      return b;
    }
    function buildPresetGrid() {
      var grid = document.getElementById('presetGrid');
      PRESETS.forEach(function (p) { grid.appendChild(buildSwatch(p.c, p.n)); });
    }
    function positionPopover(caret) {
      var pop = document.getElementById('colorPopover');
      var r = caret.getBoundingClientRect();
      pop.style.left = '0px'; pop.style.top = '0px';
      var pw = pop.offsetWidth, ph = pop.offsetHeight, gap = 8;
      var side = 'down', top = r.bottom + gap;
      if (window.innerHeight - r.bottom < ph + gap + 8 && r.top > ph + gap + 8) { side = 'up'; top = r.top - ph - gap; }
      var left = r.left + r.width / 2 - pw / 2;
      left = Math.max(8, Math.min(left, window.innerWidth - pw - 8));
      var notchX = Math.max(14, Math.min(r.left + r.width / 2 - left, pw - 14));
      pop.setAttribute('data-side', side);
      pop.style.left = Math.round(left) + 'px';
      pop.style.top = Math.round(top) + 'px';
      pop.style.setProperty('--notch-x', Math.round(notchX) + 'px');
    }
    function openPopover(tool, caret) {
      var pop = document.getElementById('colorPopover');
      savedColor = penColor;
      popOpenFor = tool;
      lastCaret = caret || null;
      document.getElementById('popTitle').textContent = TOOL_COLOR_TITLES[tool] || TOOL_COLOR_TITLES.draw;
      document.querySelectorAll('.tool-caret').forEach(function (c) {
        c.setAttribute('aria-expanded', String(c.getAttribute('data-for') === tool));
      });
      pop.hidden = false;
      positionPopover(caret || document.querySelector('.tool-caret[data-for="' + tool + '"]'));
      pop.classList.remove('anim-in'); void pop.offsetWidth; pop.classList.add('anim-in');
      var sel = pop.querySelector('.swatch.is-sel') || pop.querySelector('.swatch');
      if (sel) sel.focus();
    }
    function closePopover(commit) {
      var pop = document.getElementById('colorPopover');
      if (!popOpenFor) return;
      if (!commit && savedColor) setPenColor(savedColor);
      popOpenFor = null;
      pop.hidden = true;
      document.querySelectorAll('.tool-caret').forEach(function (c) { c.setAttribute('aria-expanded', 'false'); });
    }

    // ── 디바운스 유틸 ──
    function debounce(fn, delay) {
      var timer = null;
      return function () {
        var args = arguments;
        var ctx = this;
        if (timer) clearTimeout(timer);
        timer = setTimeout(function () {
          timer = null;
          fn.apply(ctx, args);
        }, delay);
      };
    }

    // ── 래스터 스냅샷 (PNG 무손실, 내용 경계 크롭 + 여백, ${RASTER_SCALE}배 스케일/최장변 ${RASTER_MAX_EDGE}px 상한, 디바운스) ──
    // 원점과 스케일을 함께 보내 image px -> canvas px 매핑이 가능하다 (x = origin + px/scale).
    function sendRaster() {
      if (!vscode) return;
      var dataUrl = null;
      var outW = canvas.getWidth();
      var outH = canvas.getHeight();
      var originLeft = 0, originTop = 0, scale = 1;
      try {
        var objects = canvas.getObjects();
        var opts;
        if (objects.length > 0) {
          // Content bounding box: union of object rects in canvas coordinates.
          var minX = Infinity, minY = Infinity, maxX = -Infinity, maxY = -Infinity;
          objects.forEach(function (o) {
            var r = o.getBoundingRect();
            if (r.left < minX) minX = r.left;
            if (r.top < minY) minY = r.top;
            if (r.left + r.width > maxX) maxX = r.left + r.width;
            if (r.top + r.height > maxY) maxY = r.top + r.height;
          });
          var pad = ${RASTER_PADDING};
          var cl = Math.max(0, minX - pad);
          var ct = Math.max(0, minY - pad);
          var cw = Math.min(canvas.getWidth() - cl, maxX + pad - cl);
          var ch = Math.min(canvas.getHeight() - ct, maxY + pad - ct);
          if (cw >= 1 && ch >= 1) {
            var mult = Math.min(${RASTER_SCALE}, ${RASTER_MAX_EDGE} / Math.max(cw, ch));
            if (!(mult > 0) || !isFinite(mult)) mult = 1;
            opts = { format: 'png', multiplier: mult, left: cl, top: ct, width: cw, height: ch };
            // Fabric assigns cw*mult to the canvas width attribute, which the DOM
            // truncates toward zero: floor keeps the reported dims honest.
            outW = Math.floor(cw * mult);
            outH = Math.floor(ch * mult);
            originLeft = cl;
            originTop = ct;
            scale = mult;
          } else {
            opts = { format: 'png', multiplier: 1 };
          }
        } else {
          opts = { format: 'png', multiplier: 1 };
        }
        dataUrl = canvas.toDataURL(opts);
      } catch (err) {
        return;
      }
      if (!dataUrl) return;
      vscode.postMessage({
        type: 'canvasRaster',
        dataUrl: dataUrl,
        width: outW,
        height: outH,
        originLeft: originLeft,
        originTop: originTop,
        scale: scale
      });
    }
    var sendRasterDebounced = debounce(sendRaster, ${RASTER_DEBOUNCE_MS});

    var suppressRasterDepth = 0;

    function notifyCanvasChange() {
      if (suppressRasterDepth > 0) return;
      sendRasterDebounced();
    }

    canvas.on('object:added', notifyCanvasChange);
    canvas.on('object:modified', notifyCanvasChange);
    canvas.on('object:removed', notifyCanvasChange);

    // ── 공통 이미지 추가 함수 (data: 래스터 URL만 허용 — 외부 https URL/SVG는 SSRF/XSS 경로) ──
    function addImageToCanvas(url, silent) {
      if (!url || url.indexOf('data:image/') !== 0) return;
      if (String(url).toLowerCase().indexOf('data:image/svg+xml') === 0) return;
      fabric.Image.fromURL(url, function (img) {
        if (silent) suppressRasterDepth++;
        try {
          img.set({ left: 50, top: 50 });
          img.scaleToWidth(Math.min(canvas.getWidth() * ${IMAGE_SCALE_FACTOR}, ${IMAGE_MAX_WIDTH}));
          canvas.add(img);
          canvas.renderAll();
        } finally {
          if (silent) suppressRasterDepth--;
        }
        if (!silent) notifyCanvasChange();
      });
    }

    // 모든 객체가 뷰포트 밖이면 전체가 보이도록 줌/팬한다 (AI draw 후 자동 프레이밍).
    function ensureContentVisible() {
      var objects = canvas.getObjects();
      if (objects.length === 0) return;
      var minX = Infinity, minY = Infinity, maxX = -Infinity, maxY = -Infinity;
      objects.forEach(function (o) {
        var r = o.getBoundingRect();
        if (r.left < minX) minX = r.left;
        if (r.top < minY) minY = r.top;
        if (r.left + r.width > maxX) maxX = r.left + r.width;
        if (r.top + r.height > maxY) maxY = r.top + r.height;
      });
      if (!isFinite(minX) || !isFinite(minY) || !isFinite(maxX) || !isFinite(maxY)) return;
      var vw = canvas.getWidth();
      var vh = canvas.getHeight();
      var overlapsViewport = maxX > 0 && maxY > 0 && minX < vw && minY < vh;
      if (overlapsViewport) return;
      var w = Math.max(1, maxX - minX);
      var h = Math.max(1, maxY - minY);
      var zoom = Math.min(1, (vw - 40) / w, (vh - 40) / h);
      if (!(zoom > 0) || !isFinite(zoom)) return;
      var tx = vw / 2 - (minX + w / 2) * zoom;
      var ty = vh / 2 - (minY + h / 2) * zoom;
      canvas.setViewportTransform([zoom, 0, 0, zoom, tx, ty]);
    }

    // ── AI Draw 명령 처리 (replace 모드) ──
    // C++ whiteboard.json은 매 draw마다 덮어쓰기 때문에, 웹뷰도 캔버스를 비우고
    // commands 전체를 결정론적으로 다시 그려 상태 파일과 1:1로 맞춘다 (FIX-057).
    function executeCommands(commands) {
      if (!commands || !Array.isArray(commands)) return;
      canvas.clear();
      canvas.backgroundColor = '#1e1e1e';
      canvas.setViewportTransform([1, 0, 0, 1, 0, 0]);
      commands.forEach(function (cmd) {
        if (!cmd || !cmd.type) return;
        var props = cmd.props ?? {};
        switch (cmd.type) {
          case 'polygon': {
            var pts = vzPolygonPoints(props);
            if (pts.length < 3) break;
            // 점 좌표가 절대 좌표다: left/top을 덮어쓰지 않는다.
            canvas.add(new fabric.Polygon(pts.map(function (pt) { return new fabric.Point(pt.x, pt.y); }), {
              fill: props.fill ?? 'transparent',
              stroke: props.stroke ?? '#ff6b6b',
              strokeWidth: props.strokeWidth ?? 2,
              objectCaching: false
            }));
            break;
          }
          case 'rect': {
            var rect = vzRectGeometry(props);
            canvas.add(new fabric.Rect({
              left: rect.left,
              top: rect.top,
              width: rect.width,
              height: rect.height,
              fill: props.fill ?? 'transparent',
              stroke: props.stroke ?? '#4ec9ff',
              strokeWidth: props.strokeWidth ?? 2,
              rx: rect.rx,
              ry: rect.ry
            }));
            break;
          }
          case 'circle': {
            var circle = vzCircleGeometry(props);
            canvas.add(new fabric.Circle({
              left: circle.left,
              top: circle.top,
              radius: circle.radius,
              fill: props.fill ?? 'transparent',
              stroke: props.stroke ?? '#ffd700',
              strokeWidth: props.strokeWidth ?? 2
            }));
            break;
          }
          case 'line': {
            var line = vzLineGeometry(props);
            // left/top을 강제로 0으로 덮지 않는다: Fabric이 점 좌표로 위치를 계산한다.
            canvas.add(new fabric.Line([line.x1, line.y1, line.x2, line.y2], {
              stroke: props.stroke ?? '#ffffff',
              strokeWidth: props.strokeWidth ?? 2,
              objectCaching: false
            }));
            break;
          }
          case 'text': {
            var text = vzTextGeometry(props);
            canvas.add(new fabric.Textbox(props.text ?? ${JSON.stringify(vscode.l10n.t('Text'))}, {
              left: text.left,
              top: text.top,
              width: text.width,
              fontSize: text.fontSize,
              fill: props.fill ?? '#ffffff',
              fontFamily: props.fontFamily ?? 'sans-serif'
            }));
            break;
          }
          case 'arrow': {
            var arrow = vzLineGeometry(props);
            var arrColor = props.stroke ?? '#ffffff';
            canvas.add(new fabric.Line([arrow.x1, arrow.y1, arrow.x2, arrow.y2], {
              stroke: arrColor,
              strokeWidth: props.strokeWidth ?? 2,
              objectCaching: false
            }));
            var head = vzArrowHeadPoints(arrow.x1, arrow.y1, arrow.x2, arrow.y2, 15);
            canvas.add(new fabric.Polygon(head.map(function (pt) { return new fabric.Point(pt.x, pt.y); }), {
              fill: arrColor,
              stroke: arrColor,
              strokeWidth: 1,
              objectCaching: false
            }));
            break;
          }
          case 'freehand': {
            var pathData = vzFreehandPath(props);
            if (pathData) {
              canvas.add(new fabric.Path(pathData, {
                stroke: props.stroke ?? '#ffffff',
                strokeWidth: props.strokeWidth ?? 3,
                fill: null,
                objectCaching: false
              }));
            }
            break;
          }
          case 'clear': {
            canvas.clear();
            canvas.backgroundColor = '#1e1e1e';
            break;
          }
          case 'image': {
            var imgSrc = vzImageSource(props);
            if (imgSrc) addImageToCanvas(imgSrc);
            break;
          }
        }
      });
      canvas.renderAll();
      ensureContentVisible();
      notifyCanvasChange();
    }

    // ── 캡처 ──
    function captureScreenshot() {
      if (vscode) vscode.postMessage({ type: 'captureScreenshot' });
    }

    // ── Extension → Webview 메시지 처리 ──
    window.addEventListener('message', function (e) {
      if (!e.data) return;
      if (e.data.type === 'draw' && e.data.commands) {
        executeCommands(e.data.commands);
        return;
      }
      if (e.data.type === 'loadLatestScreenshot' && e.data.dataUrl) {
        addImageToCanvas(e.data.dataUrl, !!e.data.silent);
      }
    });

    // ── 파일 선택으로 이미지 추가 ──
    function addImage(input) {
      var file = input.files[0];
      if (!file) return;
      var reader = new FileReader();
      reader.onload = function (ev) {
        addImageToCanvas(ev.target.result);
      };
      reader.readAsDataURL(file);
      input.value = '';
    }

    // ── Ctrl+V 이미지 붙여넣기 ──
    document.addEventListener('paste', function (e) {
      var items = e.clipboardData && e.clipboardData.items;
      if (!items) return;
      for (var i = 0; i < items.length; i++) {
        var item = items[i];
        if (item.type.startsWith('image/')) {
          var blob = item.getAsFile();
          if (!blob) continue;
          var reader = new FileReader();
          reader.onload = function (ev) {
            addImageToCanvas(ev.target.result);
          };
          reader.readAsDataURL(blob);
          break;
        }
      }
    });

    // ── 모드 설정 ──
    function setMode(mode) {
      switch (mode) {
        case 'draw': canvas.isDrawingMode = true; break;
        case 'rect': canvas.isDrawingMode = false; addRect(); break;
        case 'text': canvas.isDrawingMode = false; addText(); break;
        case 'select': canvas.isDrawingMode = false; canvas.selection = true; break;
      }
    }

    // ── 툴 활성화 (버튼 표시 + 캔버스 모드) ──
    function activateTool(tool) {
      setMode(tool);
      document.querySelectorAll('#toolbar .tool').forEach(function (t) {
        var active = t.getAttribute('data-tool') === tool;
        t.classList.toggle('is-active', active);
        var mainBtn = t.querySelector('.tool-main');
        if (mainBtn) mainBtn.setAttribute('aria-pressed', String(active));
      });
    }

    function addRect() {
      canvas.add(new fabric.Rect({ left: 100, top: 100, width: 200, height: 150, fill: 'transparent', stroke: penColor, strokeWidth: 2 }));
    }

    function addText() {
      canvas.add(new fabric.Textbox(${JSON.stringify(vscode.l10n.t('Enter text'))}, { left: 100, top: 100, width: 300, fontSize: 20, fill: penColor, fontFamily: 'sans-serif' }));
    }

    function deleteSelected() {
      var actives = canvas.getActiveObjects();
      if (!actives || actives.length === 0) return;
      actives.forEach(function (obj) { canvas.remove(obj); });
      canvas.discardActiveObject();
      canvas.requestRenderAll();
      notifyCanvasChange();
    }

    function clearAll() {
      canvas.clear();
      canvas.backgroundColor = '#1e1e1e';
      canvas.setViewportTransform([1, 0, 0, 1, 0, 0]);
      notifyCanvasChange();
    }

    // Delete / Backspace 키 — 텍스트 편집 중인 Textbox는 삭제하지 않는다 (FIX-082).
    document.addEventListener('keydown', function (e) {
      if (e.key !== 'Delete' && e.key !== 'Backspace') return;
      var activeObj = canvas.getActiveObject();
      if (activeObj && activeObj instanceof fabric.Textbox && activeObj.isEditing) return;
      deleteSelected();
    });

    // 리사이즈 (디바운스 적용)
    window.addEventListener('resize', debounce(function () {
      canvas.setWidth(window.innerWidth);
      canvas.setHeight(window.innerHeight);
      notifyCanvasChange();
    }, ${RESIZE_DEBOUNCE_MS}));

    // ── 툴바 배선 (인라인 핸들러 금지: nonce CSP에서 차단됨) ──
    document.querySelectorAll('#toolbar .tool').forEach(function (toolEl) {
      var tool = toolEl.getAttribute('data-tool');
      var mainBtn = toolEl.querySelector('.tool-main');
      if (mainBtn) mainBtn.addEventListener('click', function () { activateTool(tool); });
      var caret = toolEl.querySelector('.tool-caret');
      if (caret) caret.addEventListener('click', function () {
        activateTool(tool);
        if (popOpenFor === tool) closePopover(true); else openPopover(tool, caret);
      });
    });
    document.getElementById('btnCapture').addEventListener('click', function () { captureScreenshot(); });
    document.getElementById('btnDelete').addEventListener('click', function () { deleteSelected(); });
    document.getElementById('btnClear').addEventListener('click', function () { clearAll(); });
    document.getElementById('popClose').addEventListener('click', function () { closePopover(true); });
    var penColorInput = document.getElementById('penColor');
    penColorInput.addEventListener('input', function () { if (popOpenFor) setPenColor(penColorInput.value.toLowerCase()); });
    penColorInput.addEventListener('change', function () { if (popOpenFor) commitColor(penColorInput.value); });
    document.addEventListener('keydown', function (e) {
      if (e.key === 'Escape' && popOpenFor) { closePopover(false); if (lastCaret) lastCaret.focus(); }
    });
    document.addEventListener('pointerdown', function (e) {
      if (!popOpenFor) return;
      if (e.target.closest('#colorPopover') || e.target.closest('.tool')) return;
      closePopover(false);
    }, true);
    window.addEventListener('resize', function () {
      if (!popOpenFor) return;
      var caret = document.querySelector('.tool-caret[data-for="' + popOpenFor + '"]');
      if (caret) positionPopover(caret);
    });
    buildPresetGrid();
    renderRecents();
    setPenColor(penColor);
    activateTool('draw');
    var imgInput = document.getElementById('imgInput');
    document.getElementById('btnImage').addEventListener('click', function () { imgInput.click(); });
    imgInput.addEventListener('change', function () { addImage(imgInput); });
  }

  if (typeof fabric === 'undefined') {
    document.getElementById('error-overlay').classList.add('show');
  } else {
    initWhiteboard();
  }
</script>
</body></html>`;
  }

  private uiPreviewHtml(webview?: vscode.Webview): string {
    const nonce = newNonce();
    const csp = uiPreviewCsp(cspSourceOf(webview), nonce);
    return `<!DOCTYPE html>
<html ${webviewRootAttrs()}><head>
<meta charset="utf-8">
<meta http-equiv="Content-Security-Policy" content="${csp}">
<style>
  * { margin: 0; padding: 0; box-sizing: border-box; }
  body { background: var(--vscode-editor-background, #1e1e1e); color: var(--vscode-foreground, #ccc); font-family: sans-serif; padding: 20px; }
  .placeholder { text-align: center; padding: 60px 20px; color: #888; }
  .placeholder h2 { margin-bottom: 12px; color: #ccc; }
  iframe { width: 100%; height: 90vh; border: 1px solid #444; border-radius: 8px; background: #fff; }
</style>
</head><body>
<div class="placeholder">
  <h2>${escapeHtml(vscode.l10n.t('🖼️ VibeZoo UI Preview'))}</h2>
  <p>${escapeHtml(vscode.l10n.t('When AI generates React/Vue component code, it will be rendered here in real-time.'))}</p>
</div>
<script nonce="${nonce}">
  var vscode = typeof acquireVsCodeApi !== 'undefined' ? acquireVsCodeApi() : null;
  var PREVIEW_NONCE = ${JSON.stringify(nonce)};
  function stampScriptNonces(html) {
    return String(html).replace(/<script\\b(?![^>]*\\bnonce\\s*=)/gi, '<script nonce="' + PREVIEW_NONCE + '"');
  }
  if (vscode) vscode.postMessage({ type: 'ready' });

  window.addEventListener('message', function (event) {
    if (!event.data || event.data.type !== 'render' || !event.data.code) return;
    var iframe = document.createElement('iframe');
    iframe.setAttribute('sandbox', 'allow-scripts');
    iframe.srcdoc = stampScriptNonces(event.data.code);
    document.body.replaceChildren(iframe);
  });
</script>
</body></html>`;
  }

  private diagramHtml(diagramType?: string, webview?: vscode.Webview): string {
    const nonce = newNonce();
    const csp = diagramCsp(cspSourceOf(webview), nonce);
    const mermaidUri = escapeHtml(this.mermaidScriptUri(webview));
    const diagramTitle = escapeHtml(vscode.l10n.t('📊 VibeZoo Diagram')) + (diagramType ? ': ' + escapeHtml(diagramType) : '');
    return `<!DOCTYPE html>
<html ${webviewRootAttrs()}><head>
<meta charset="utf-8">
<meta http-equiv="Content-Security-Policy" content="${csp}">
<style>
  * { margin: 0; padding: 0; box-sizing: border-box; }
  body { background: #1e1e1e; color: #ccc; font-family: sans-serif; padding: 20px; }
  #diagram { width: 100%; min-height: 80vh; }
</style>
<script nonce="${nonce}" src="${mermaidUri}"></script>
</head><body>
<div class="placeholder">
  <h2>${diagramTitle}</h2>
  <div id="diagram"></div>
</div>
<script nonce="${nonce}">
  mermaid.initialize({ startOnLoad: false, theme: 'dark', securityLevel: 'strict' });
  var mermaidRenderId = 0;
  function sanitizeSvgElement(svgString) {
    var doc = new DOMParser().parseFromString(String(svgString), 'image/svg+xml');
    var svgEl = doc.documentElement;
    if (!svgEl || svgEl.nodeName.toLowerCase() !== 'svg') {
      throw new Error('Invalid SVG output');
    }
    svgEl.querySelectorAll('script').forEach(function (el) { el.remove(); });
    svgEl.querySelectorAll('foreignObject script, foreignObject iframe, foreignObject object, foreignObject embed').forEach(function (el) { el.remove(); });
    var allEls = [svgEl].concat(Array.prototype.slice.call(svgEl.querySelectorAll('*')));
    allEls.forEach(function (el) {
      var attrs = Array.prototype.slice.call(el.attributes);
      attrs.forEach(function (attr) {
        var name = attr.name.toLowerCase();
        var val = String(attr.value || '').trim().toLowerCase();
        if (name.indexOf('on') === 0) {
          el.removeAttribute(attr.name);
        } else if ((name === 'href' || name === 'xlink:href' || name === 'src' || name === 'formaction') && val.replace(/\\s+/g, '').indexOf('javascript:') === 0) {
          el.removeAttribute(attr.name);
        }
      });
    });
    return document.importNode(svgEl, true);
  }
  window.addEventListener('message', async function (event) {
    if (!event.data || event.data.type !== 'render' || !event.data.mermaidCode) return;
    var container = document.getElementById('diagram');
    container.replaceChildren();
    var uniqueId = 'mermaid-diagram-' + (++mermaidRenderId);
    try {
      var result = await mermaid.render(uniqueId, event.data.mermaidCode);
      var imported = sanitizeSvgElement(result.svg);
      container.replaceChildren(imported);
    } catch (err) {
      container.replaceChildren();
      var errorEl = document.createElement('p');
      errorEl.style.color = '#f44747';
      errorEl.innerText = ${JSON.stringify(vscode.l10n.t('Mermaid render error'))} + ': ' + (err.message || String(err));
      container.appendChild(errorEl);
    }
  });
</script>
</body></html>`;
  }

  private dropzoneHtml(webview?: vscode.Webview): string {
    const nonce = newNonce();
    const csp = dropzoneCsp(cspSourceOf(webview), nonce);
    const dzStrings = {
      title: vscode.l10n.t('VibeZoo Drop Zone'),
      dropHere: vscode.l10n.t('Drag & drop any file here'),
      browseHint: vscode.l10n.t('or click to browse files'),
      browse: vscode.l10n.t('📂 Browse'),
      clear: vscode.l10n.t('🗑️ Clear'),
      uploadingLocal: vscode.l10n.t('Uploading local file...'),
      uploading: vscode.l10n.t('Uploading...'),
      uploadedPath: vscode.l10n.t('✅ Uploaded! Path: {0}'),
      uploadFailed: vscode.l10n.t('❌ Upload failed: {0}'),
    };
    return `<!DOCTYPE html>
<html ${webviewRootAttrs()}><head>
<meta charset="utf-8">
<meta http-equiv="Content-Security-Policy" content="${csp}">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>${escapeHtml(dzStrings.title)}</title>
<style>
  * { margin: 0; padding: 0; box-sizing: border-box; }
  body { background: #1e1e1e; color: #ccc; font-family: -apple-system, sans-serif; display: flex; justify-content: center; align-items: center; min-height: 100vh; flex-direction: column; padding: 20px; }
  #dropzone { width: 100%; max-width: 600px; height: 350px; border: 3px dashed #555; border-radius: 16px; display: flex; flex-direction: column; justify-content: center; align-items: center; gap: 16px; cursor: pointer; transition: all 0.3s; text-align: center; padding: 20px; position: relative; }
  #dropzone * { pointer-events: none; }
  #dropzone:hover, #dropzone.dragover { border-color: #4ec9ff; background: rgba(78,201,255,0.1); }
  #dropzone.dragover { border-color: #6acb6a; background: rgba(106,203,106,0.1); }
  #dropzone img { max-width: 90%; max-height: 250px; border-radius: 8px; display: none; object-fit: contain; pointer-events: none; }
  #dropzone.has-image img { display: block; }
  #dropzone.has-image .placeholder { display: none; }
  .icon { font-size: 56px; opacity: 0.4; }
  .placeholder h2 { font-size: 20px; margin-bottom: 4px; }
  .hint { font-size: 13px; color: #888; margin-top: 4px; }
  .status { font-size: 15px; margin-top: 12px; padding: 8px 16px; border-radius: 8px; background: #2d2d2d; display: none; }
  .status.show { display: block; }
  .status.success { color: #6acb6a; border: 1px solid #6acb6a; }
  .status.error { color: #f44747; border: 1px solid #f44747; }
  .status.info { color: #4ec9ff; border: 1px solid #4ec9ff; }
  .file-info { font-size: 12px; color: #888; margin-top: 4px; }
  .actions { margin-top: 16px; display: flex; gap: 8px; position: relative; z-index: 20; }
  .actions button { padding: 8px 20px; background: #3c3c3c; color: #ccc; border: 1px solid #555; border-radius: 6px; cursor: pointer; font-size: 13px; }
  .actions button:hover { background: #505050; }
  .actions button.primary { background: #0e639c; border-color: #0e639c; color: #fff; }
  .actions button.primary:hover { background: #1177bb; }
  input[type=file] { display: none; }
</style>
</head><body>
<!-- 인라인 onclick/onchange는 nonce CSP에서 차단되므로 스크립트에서 배선한다 -->
<div id="dropzone">
  <div class="icon">📷</div>
  <div class="placeholder">
    <h2>${escapeHtml(dzStrings.title)}</h2>
    <p>${escapeHtml(dzStrings.dropHere)}</p>
    <p class="hint">${escapeHtml(dzStrings.browseHint)}</p>
  </div>
  <img id="preview">
</div>
<div class="status" id="status"></div>
<div class="file-info" id="fileInfo"></div>
<div class="actions">
  <button id="browseBtn" class="primary">${escapeHtml(dzStrings.browse)}</button>
  <button id="clearBtn">${escapeHtml(dzStrings.clear)}</button>
</div>
<input type="file" id="fileInput">
${webviewStringsScript(dzStrings, nonce)}
<script nonce="${nonce}">
  var vscode = typeof acquireVsCodeApi !== 'undefined' ? acquireVsCodeApi() : null;

  // {0} 자리표시자를 런타임 값으로 치환
  function fmt(template, value) {
    return String(template).split('{0}').join(value === null || value === undefined ? '' : String(value));
  }

  function handleFiles(files) {
    if (!files || files.length === 0) return;
    var file = files[0];

    // VS Code 꼼수: file.path가 존재하면 (로컬 드래그 앤 드롭)
    if (file.path) {
      setStatus(VZ_STRINGS.uploadingLocal, 'info');
      if (vscode) {
        vscode.postMessage({
          type: 'uploadLocalFile',
          filePath: file.path,
          fileName: file.name
        });
      }
    } else {
      // 버튼으로 올렸거나 일반 웹 환경 (Base64 변환)
      uploadFile(file);
    }
  }

  function uploadFile(file) {
    if (!file) return;
    var reader = new FileReader();
    reader.onload = function (e) {
      var dataUrl = e.target.result;
      if (file.type && file.type.startsWith('image/')) {
        var img = document.getElementById('preview');
        img.src = dataUrl;
        img.style.display = 'block';
        document.getElementById('dropzone').classList.add('has-image');
      }
      setStatus(VZ_STRINGS.uploading, 'info');
      if (vscode) {
        vscode.postMessage({
          type: 'uploadFile',
          fileName: file.name,
          data: dataUrl,
          mimeType: file.type,
          size: file.size,
        });
      }
      document.getElementById('fileInfo').textContent = file.name + ' (' + formatSize(file.size) + ')';
    };
    reader.readAsDataURL(file);
  }

  function setStatus(msg, type) {
    var el = document.getElementById('status');
    el.textContent = msg;
    el.className = 'status show ' + (type || 'info');
  }

  function formatSize(bytes) {
    if (bytes < 1024) return bytes + ' B';
    if (bytes < 1048576) return (bytes / 1024).toFixed(1) + ' KB';
    return (bytes / 1048576).toFixed(1) + ' MB';
  }

  function clearDropzone() {
    document.getElementById('preview').src = '';
    document.getElementById('preview').style.display = 'none';
    document.getElementById('dropzone').classList.remove('has-image');
    document.getElementById('dropzone').classList.remove('dragover');
    document.getElementById('status').className = 'status';
    document.getElementById('status').style.display = 'none';
    document.getElementById('fileInfo').textContent = '';
    document.getElementById('fileInput').value = '';
  }

  window.addEventListener('message', function (e) {
    var msg = e.data;
    if (!msg) return;
    switch (msg.type) {
      case 'uploadComplete':
        setStatus(fmt(VZ_STRINGS.uploadedPath, msg.path), 'success');
        if (msg.fileName) {
          document.getElementById('fileInfo').textContent = msg.fileName + ' (' + formatSize(msg.size) + ')';
        }
        if (msg.webviewUri) {
          var img = document.getElementById('preview');
          img.src = msg.webviewUri;
          img.style.display = 'block';
          document.getElementById('dropzone').classList.add('has-image');
        }
        break;
      case 'uploadError':
        setStatus(fmt(VZ_STRINGS.uploadFailed, msg.error), 'error');
        break;
    }
  });

  var dz = document.getElementById('dropzone');

  dz.addEventListener('dragenter', function (e) {
    e.preventDefault(); e.stopPropagation();
    this.classList.add('dragover');
  }, false);

  dz.addEventListener('dragover', function (e) {
    e.preventDefault(); e.stopPropagation();
    e.dataTransfer.dropEffect = 'copy';
    this.classList.add('dragover');
  }, false);

  dz.addEventListener('dragleave', function (e) {
    e.preventDefault(); e.stopPropagation();
    this.classList.remove('dragover');
  }, false);

  dz.addEventListener('drop', function (e) {
    e.preventDefault(); e.stopPropagation();
    this.classList.remove('dragover');
    var files = e.dataTransfer.files;
    if (files && files.length > 0) {
      handleFiles(files);
    }
  }, false);

  document.addEventListener('dragover', function (e) { e.preventDefault(); e.stopPropagation(); }, false);
  document.addEventListener('drop', function (e) { e.preventDefault(); e.stopPropagation(); }, false);

  document.addEventListener('paste', function (e) {
    var items = e.clipboardData && e.clipboardData.items;
    if (!items) return;
    for (var i = 0; i < items.length; i++) {
      var item = items[i];
      if (item.kind === 'file') {
        var file = item.getAsFile();
        if (file) {
          uploadFile(file);
          break;
        }
      }
    }
  });

  document.getElementById('browseBtn').addEventListener('click', function () {
    document.getElementById('fileInput').click();
  });
  document.getElementById('clearBtn').addEventListener('click', function () {
    clearDropzone();
  });
  document.getElementById('fileInput').addEventListener('change', function () {
    handleFiles(this.files);
  });

  if (vscode) vscode.postMessage({ type: 'ready' });
</script>
</body></html>`;
  }
}
