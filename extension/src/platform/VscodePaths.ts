import * as fs from 'fs';
import * as os from 'os';
import * as path from 'path';
import * as vscode from 'vscode';
import { vibezooHome as resolveVibezooHome } from '../shared/workspaceKey';

/**
 * Canonical VibeZoo home directory: `VIBEZOO_HOME` (if non-empty after trim),
 * otherwise `<homedir>/.vibezoo`. Matches native `platform::vibezoo_home()`.
 */
export function vibezooHome(): string {
  return resolveVibezooHome();
}

/** Canonical error registry path: `<vibezooHome>/.vibezoo-errors/registry.json`. */
export function vibezooErrorsRegistryPath(): string {
  return path.join(vibezooHome(), '.vibezoo-errors', 'registry.json');
}

/** Canonical backup root path: `<vibezooHome>/.vibezoo-backup`. */
export function vibezooBackupDir(): string {
  return path.join(vibezooHome(), '.vibezoo-backup');
}

/**
 * VS Code distribution flavor enum.
 */
export type VSCodeFlavor = 'stable' | 'insiders';

/**
 * Detect whether the current VS Code instance is Insiders or Stable
 * by inspecting `vscode.env.appRoot`.
 */
function detectFlavor(): VSCodeFlavor {
  try {
    const appRoot = vscode.env.appRoot;
    if (/[Ii]nsiders/.test(appRoot)) {
      return 'insiders';
    }
  } catch {
    // vscode API not available — assume stable
  }
  return 'stable';
}

/**
 * Returns the Code directory name (e.g. "Code" or "Code - Insiders")
 * based on the detected flavor.
 */
function getCodeDirectoryName(): string {
  return detectFlavor() === 'insiders' ? 'Code - Insiders' : 'Code';
}

/**
 * Resolve the VS Code User configuration directory using platform branching.
 *
 * Priority:
 * 1. `vscode.env.appRoot` + platform branch (detects Stable vs Insiders)
 * 2. Fallback: `os.homedir()` + platform-specific path
 *
 * @returns Absolute path to the Code/User directory.
 *
 * @example
 * // Windows
 * getCodeUserPath() // → C:\Users\<username>\AppData\Roaming\Code\User
 * // macOS
 * getCodeUserPath() // → /Users/<username>/Library/Application Support/Code/User
 * // Linux
 * getCodeUserPath() // → /home/<username>/.config/Code/User
 */
export function getCodeUserPath(): string {
  const codeDir = getCodeDirectoryName();
  const platform = process.platform;

  try {
    // Primary path: platform branching with APPDATA / homedir
    if (platform === 'win32') {
      const appData = process.env.APPDATA;
      if (appData) {
        return path.join(appData, codeDir, 'User');
      }
      // Fallback if APPDATA is somehow unset
      return path.join(os.homedir(), 'AppData', 'Roaming', codeDir, 'User');
    }

    if (platform === 'darwin') {
      return path.join(os.homedir(), 'Library', 'Application Support', codeDir, 'User');
    }

    // Linux / others
    return path.join(os.homedir(), '.config', codeDir, 'User');
  } catch {
    // Ultimate fallback: stable-only paths using os.homedir()
    return getFallbackCodeUserPath();
  }
}

/**
 * Last-resort fallback: always uses "Code" (stable) with os.homedir().
 */
function getFallbackCodeUserPath(): string {
  const platform = process.platform;
  if (platform === 'win32') {
    return path.join(os.homedir(), 'AppData', 'Roaming', 'Code', 'User');
  }
  if (platform === 'darwin') {
    return path.join(os.homedir(), 'Library', 'Application Support', 'Code', 'User');
  }
  return path.join(os.homedir(), '.config', 'Code', 'User');
}

/**
 * JSONC 문자열 인식 주석 스트리퍼 — native `strip_jsonc()`
 * (`platform_win32.cpp`)와 동일한 상태머신.
 * 문자열 리터럴 내부의 `//`, `/*`는 보존하고, 이스케이프도 추적한다.
 */
export function stripJsonComments(input: string): string {
  let out = '';
  let inString = false;
  let escaped = false;
  for (let i = 0; i < input.length; i++) {
    const c = input[i];
    if (inString) {
      out += c;
      if (escaped) escaped = false;
      else if (c === '\\') escaped = true;
      else if (c === '"') inString = false;
      continue;
    }
    if (c === '"') {
      inString = true;
      out += c;
      continue;
    }
    if (c === '/' && input[i + 1] === '/') {
      while (i < input.length && input[i] !== '\n') i++;
      if (i < input.length) out += '\n';
      continue;
    }
    if (c === '/' && input[i + 1] === '*') {
      i += 2;
      while (i + 1 < input.length && !(input[i] === '*' && input[i + 1] === '/')) i++;
      i++; // land on '/'
      continue;
    }
    out += c;
  }
  return out;
}

/**
 * 문자열 리터럴 밖의 trailing comma(`,}` / `,]`)를 제거한다.
 * `stripJsonComments`와 함께 쓰여 JSONC → strict JSON 변환을 완성한다.
 */
export function stripJsonTrailingCommas(input: string): string {
  let out = '';
  let inString = false;
  let escaped = false;
  for (let i = 0; i < input.length; i++) {
    const c = input[i];
    if (inString) {
      out += c;
      if (escaped) escaped = false;
      else if (c === '\\') escaped = true;
      else if (c === '"') inString = false;
      continue;
    }
    if (c === '"') {
      inString = true;
      out += c;
      continue;
    }
    if (c === ',') {
      let j = i + 1;
      while (j < input.length && (input[j] === ' ' || input[j] === '\t' || input[j] === '\n' || input[j] === '\r')) j++;
      if (j < input.length && (input[j] === '}' || input[j] === ']')) {
        continue; // trailing comma — 버린다
      }
    }
    out += c;
  }
  return out;
}

/**
 * Read `"zoo-code.customStoragePath"` from VS Code `User/settings.json`.
 * JSONC-tolerant: 문자열 인식 주석/트레일링 콤마 제거 후 JSON 파싱. 미설정/파싱 실패 시 null.
 */
export function getCustomStoragePath(): string | null {
  try {
    const settingsPath = path.join(getCodeUserPath(), 'settings.json');
    if (!fs.existsSync(settingsPath)) {
      return null;
    }
    let raw = fs.readFileSync(settingsPath, 'utf-8');
    if (raw.charCodeAt(0) === 0xFEFF) {
      raw = raw.slice(1);
    }
    let parsed: any;
    try {
      parsed = JSON.parse(raw);
    } catch {
      // JSONC 허용: 문자열 내부의 // 와 /* */ 를 보존한 주석 제거 + trailing comma 제거 후 재시도
      const stripped = stripJsonTrailingCommas(stripJsonComments(raw));
      parsed = JSON.parse(stripped);
    }
    const custom = parsed?.['zoo-code.customStoragePath'];
    return typeof custom === 'string' && custom.trim() ? custom : null;
  } catch {
    return null;
  }
}

/**
 * Zoo Code 글로벌 설정 디렉토리.
 * `zoo-code.customStoragePath` 설정이 있으면 `<custom>/settings`,
 * 없으면 `<UserDir>/globalStorage/zoocodeorganization.zoo-code/settings` (§7.3).
 */
export function getZooCodeSettingsDir(): string {
  const custom = getCustomStoragePath();
  if (custom) {
    return path.join(custom, 'settings');
  }
  return path.join(
    getCodeUserPath(),
    'globalStorage',
    'zoocodeorganization.zoo-code',
    'settings',
  );
}

/**
 * Resolve the absolute path to the Zoo Code global MCP settings file.
 *
 * @returns Absolute path to `mcp_settings.json`.
 *
 * @example
 * // Windows
 * getGlobalMcpSettingsPath()
 * // → C:\Users\<username>\AppData\Roaming\Code\User\globalStorage\zoocodeorganization.zoo-code\settings\mcp_settings.json
 */
export function getGlobalMcpSettingsPath(): string {
  return path.join(getZooCodeSettingsDir(), 'mcp_settings.json');
}

/**
 * Zoo Code 글로벌 custom_modes.yaml 경로 (global 파일만 관리, §7.4).
 */
export function getCustomModesPath(): string {
  return path.join(getZooCodeSettingsDir(), 'custom_modes.yaml');
}
