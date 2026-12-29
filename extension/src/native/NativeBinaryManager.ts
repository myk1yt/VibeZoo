// VibeZoo: Native C++20 binary 관리자
// vibezoo.exe 탐색/실행을 전담하며, 항상 shell-free execFile만 사용한다 (§8.3).
// - resolveBinary(): 설정 → 개발 빌드 → %VIBEZOO_HOME%\.vibezoo\bin → VSIX bin/ → PATH
// - resolveInstallSourceBinary(): 설정 → VSIX bin/ → 개발 빌드 → 설치본 (업그레이드 시 최신 번들 우선)
// - runDoctor() / listTools(): TTL 캐시 (30s), 캐시 히트 시 <20ms
// - ensureInstalledAndConfigured(): `install --tools zoo-code --json` 자동 설치/업그레이드
//   (exit code + JSON status/errors 검증 — exit 1 실패를 성공으로 오인하지 않는다)

import { execFile } from 'child_process';
import * as fs from 'fs';
import * as path from 'path';
import * as vscode from 'vscode';
import { ConfigService } from '../config/ConfigService';
import { getGlobalMcpSettingsPath, vibezooHome } from '../platform/VscodePaths';
import type { DoctorReport, ToolListResponse } from '../types';

const EXE_NAME = process.platform === 'win32' ? 'vibezoo.exe' : 'vibezoo';

/** doctor / list-tools 결과 캐시 TTL (ms) */
const CACHE_TTL_MS = 30_000;

/** 일반 CLI 호출 타임아웃 (ms) */
const DEFAULT_TIMEOUT_MS = 15_000;

/** install 호출 타임아웃 (ms) — self-copy + 프로브까지 허용 */
const INSTALL_TIMEOUT_MS = 120_000;

/** 최대 stdout 버퍼 (doctor 리포트 + 여유) */
const MAX_BUFFER_BYTES = 8 * 1024 * 1024;

/** runJson 내부 결과 (exit code + 파싱된 JSON) */
interface RunJsonResult<T> {
  exitCode: number;
  data: T | null;
}

/** 설치 소스 후보 경로 (우선순위 순서대로 평가) */
export interface InstallSourceCandidates {
  configured?: string | null;
  bundled?: string | null;
  devBuild?: string | null;
  installed?: string | null;
}

/**
 * Validate a user-configured vibezoo binary path: must be non-empty, contain no NUL byte,
 * be absolute, and must not be a UNC or Win32 device path (`\\server\share`, `//server/share`, `\\?\`, `\\.\`).
 */
export function isSafeConfiguredBinaryPath(raw: string): boolean {
  if (typeof raw !== 'string') return false;
  const trimmed = raw.trim();
  if (!trimmed || trimmed.includes('\0')) return false;
  if (trimmed.startsWith('\\\\') || trimmed.startsWith('//')) return false;
  return path.isAbsolute(trimmed);
}

/**
 * 설치 소스 바이너리 선택 (순수 함수).
 * 우선순위: 명시적 설정 → VSIX 번들 → 개발 빌드 → 이미 설치된 바이너리.
 */
export function pickInstallSourceBinary(
  candidates: InstallSourceCandidates,
  isFile: (candidate: string) => boolean,
): string | null {
  const ordered = [candidates.configured, candidates.bundled, candidates.devBuild, candidates.installed];
  for (const candidate of ordered) {
    const value = typeof candidate === 'string' ? candidate.trim() : '';
    if (!value) continue;
    if (isFile(value)) return value;
  }
  return null;
}

export class NativeBinaryManager {
  private readonly context: vscode.ExtensionContext;
  private _resolvedPath: string | null = null;
  private _resolvedFor: string | null = null;
  private _doctorCache: { at: number; report: DoctorReport | null } | null = null;
  private _toolsCache: { at: number; tools: ToolListResponse | null } | null = null;
  private _installPromise: Promise<boolean> | null = null;

  constructor(context: vscode.ExtensionContext) {
    this.context = context;
  }

  /**
   * 바이너리 경로 탐색 (§8.3 순서).
   * 1. vibezoo.binary.path 설정
   * 2. ExtensionMode.Development → ../native/build/vibezoo[.exe]
   * 3. %VIBEZOO_HOME%\bin (else ~/.vibezoo/bin)
   * 4. VSIX 번들 <extensionPath>/bin/vibezoo[.exe]
   * 5. PATH
   */
  resolveBinary(): string | null {
    const configured = ConfigService.getBinaryPath().trim();
    if (configured) {
      if (isSafeConfiguredBinaryPath(configured)) {
        if (this.isExecutable(configured)) {
          return configured;
        }
      } else {
        console.warn(`[NativeBinaryManager] Ignoring unsafe configured binary path: ${configured}`);
      }
    }

    if (this.context.extensionMode === vscode.ExtensionMode.Development) {
      const devPath = path.resolve(this.context.extensionPath, '..', 'native', 'build', EXE_NAME);
      if (this.isExecutable(devPath)) {
        return devPath;
      }
    }

    const home = vibezooHome();
    const installed = path.join(home, 'bin', EXE_NAME);
    if (this.isExecutable(installed)) {
      return installed;
    }

    const bundled = path.join(this.context.extensionPath, 'bin', EXE_NAME);
    if (this.isExecutable(bundled)) {
      return bundled;
    }

    return this.findOnPath(EXE_NAME);
  }

  /**
   * 설치(업그레이드) 소스로 사용할 바이너리 탐색 (FIX-020).
   * 우선순위: vibezoo.binary.path 설정 → VSIX 번들 → 개발 빌드 → 설치된 바이너리.
   * VSIX 업그레이드 시 새 번들이 구버전 설치본을 덮어쓸 수 있도록 번들을 먼저 선택한다.
   */
  resolveInstallSourceBinary(): string | null {
    const configuredRaw = ConfigService.getBinaryPath().trim();
    let configured: string | null = null;
    if (configuredRaw) {
      if (isSafeConfiguredBinaryPath(configuredRaw)) {
        configured = configuredRaw;
      } else {
        console.warn(`[NativeBinaryManager] Ignoring unsafe configured install source path: ${configuredRaw}`);
      }
    }
    const home = vibezooHome();
    const candidates: InstallSourceCandidates = {
      configured,
      bundled: path.join(this.context.extensionPath, 'bin', EXE_NAME),
      devBuild: path.resolve(this.context.extensionPath, '..', 'native', 'build', EXE_NAME),
      installed: path.join(home, 'bin', EXE_NAME),
    };
    return pickInstallSourceBinary(candidates, (candidate) => this.isExecutable(candidate));
  }

  /** 탐색 결과를 캐시한다. 설정/환경이 바뀌지 않으면 재탐색하지 않음. */
  getBinaryPath(): string | null {
    const configured = ConfigService.getBinaryPath().trim();
    const safeConfigured = isSafeConfiguredBinaryPath(configured) ? configured : '';
    const cacheKey = `${this.context.extensionPath}|${this.context.extensionMode}|${safeConfigured}|${vibezooHome()}`;
    if (this._resolvedPath !== null && this._resolvedFor === cacheKey) {
      return this._resolvedPath;
    }
    this._resolvedPath = this.resolveBinary();
    this._resolvedFor = cacheKey;
    return this._resolvedPath;
  }

  /**
   * `vibezoo doctor --json [--workspace <root>] --zoo-settings <path>` (TTL 캐시).
   * VS Code 앱 폴더 대신 활성 워크스페이스를 검사하고, Insiders/커스텀 저장소의
   * 실제 mcp_settings.json을 명시적으로 전달한다 (FIX-066/067).
   * 바이너리 없음/실행 실패 시 null.
   */
  async runDoctor(force = false): Promise<DoctorReport | null> {
    if (!force && this._doctorCache && Date.now() - this._doctorCache.at < CACHE_TTL_MS) {
      return this._doctorCache.report;
    }
    const args = ['doctor', '--json'];
    const wsRoot = vscode.workspace.workspaceFolders?.[0]?.uri.fsPath;
    if (wsRoot) {
      args.push('--workspace', wsRoot);
    }
    args.push('--zoo-settings', getGlobalMcpSettingsPath());
    const result = await this.runJson<DoctorReport>(args);
    const report = result?.data ?? null;
    this._doctorCache = { at: Date.now(), report };
    return report;
  }

  /** `vibezoo list-tools --json` (TTL 캐시). */
  async listTools(force = false): Promise<ToolListResponse | null> {
    if (!force && this._toolsCache && Date.now() - this._toolsCache.at < CACHE_TTL_MS) {
      return this._toolsCache.tools;
    }
    const result = await this.runJson<ToolListResponse>(['list-tools', '--json']);
    const tools = result?.data ?? null;
    this._toolsCache = { at: Date.now(), tools };
    return tools;
  }

  /** `vibezoo error mark-auto-fix --entry-id <id> --success <bool>` — data.ok === true일 때만 성공 */
  async markAutoFix(entryId: string, success: boolean): Promise<boolean> {
    const result = await this.runJson<{ ok?: unknown }>([
      'error',
      'mark-auto-fix',
      '--entry-id',
      entryId,
      '--success',
      String(success),
    ]);
    return result !== null && result.data !== null && result.data.ok === true;
  }

  /** `vibezoo --version --json` */
  async getVersion(): Promise<{ version: string; toolCount: number } | null> {
    const result = await this.runJson<{ version: string; toolCount: number }>(['--version', '--json']);
    return result?.data ?? null;
  }

  /**
   * 설치 소스(번들/설정/개발 빌드) 바이너리로 `install --tools zoo-code --json` 실행.
   * 성공 시 doctor/tools/경로 캐시를 무효화한다. 동시 호출은 단일 프로미스로 합류.
   */
  ensureInstalledAndConfigured(): Promise<boolean> {
    if (this._installPromise) {
      return this._installPromise;
    }
    this._installPromise = this.doInstall();
    this._installPromise.finally(() => { this._installPromise = null; }).catch(() => {});
    return this._installPromise;
  }

  /** 캐시 무효화 (설치/업그레이드 후 호출) */
  invalidateCache(): void {
    this._doctorCache = null;
    this._toolsCache = null;
    this._resolvedPath = null;
    this._resolvedFor = null;
  }

  private async doInstall(): Promise<boolean> {
    const binary = this.resolveInstallSourceBinary();
    if (!binary) {
      console.warn('[NativeBinaryManager] 설치 가능한 vibezoo 바이너리를 찾을 수 없음');
      return false;
    }
    const result = await this.runJson<{ status?: unknown; errors?: unknown }>(
      [
        'install',
        '--tools',
        'zoo-code',
        '--zoo-settings',
        getGlobalMcpSettingsPath(),
        '--json',
      ],
      INSTALL_TIMEOUT_MS,
      binary,
    );
    if (!result || !result.data || typeof result.data !== 'object') {
      return false;
    }
    const errors = Array.isArray(result.data.errors) ? result.data.errors : [];
    if (result.data.status === 'failed' || errors.length > 0 || result.exitCode !== 0) {
      console.warn(
        `[NativeBinaryManager] install 실패: exitCode=${result.exitCode} status=${String(result.data.status)} errors=${errors.length}`,
      );
      return false;
    }
    this.invalidateCache();
    console.log(`[NativeBinaryManager] ✅ install 완료: ${binary}`);
    return true;
  }

  /**
   * shell-free execFile 실행. exit 0 또는 1은 stdout JSON 파싱을 시도한다
   * (§7.1: 소비자는 exit 0/1에서 stdout JSON 파싱).
   * exit 2(인자 오류)/시그널/타임아웃/스폰 실패 시 null.
   * 성공/실패 판정은 호출부가 exitCode와 data 필드(status/errors/ok)를 함께 검증한다.
   */
  private runJson<T = unknown>(
    args: string[],
    timeoutMs = DEFAULT_TIMEOUT_MS,
    binaryOverride?: string,
  ): Promise<RunJsonResult<T> | null> {
    return new Promise((resolve) => {
      const binary = binaryOverride ?? this.getBinaryPath();
      if (!binary) {
        resolve(null);
        return;
      }
      execFile(
        binary,
        args,
        {
          timeout: timeoutMs,
          windowsHide: true,
          maxBuffer: MAX_BUFFER_BYTES,
          env: { ...process.env, VIBEZOO_HOME: vibezooHome(), VIBEZOO_LANG: vscode.env.language },
        },
        (err, stdout, stderr) => {
          const rawCode = (err as any)?.code;
          const code = typeof rawCode === 'number' ? rawCode : (err ? NaN : 0);
          const killed = !!(err as any)?.killed;
          if (killed || (code !== 0 && code !== 1)) {
            console.warn(`[NativeBinaryManager] ${args.join(' ')} 실패: code=${String(rawCode)} stderr=${String(stderr).slice(0, 200)}`);
            resolve(null);
            return;
          }
          let data: T | null = null;
          try {
            data = JSON.parse(stdout) as T;
          } catch {
            console.warn(`[NativeBinaryManager] ${args.join(' ')} stdout JSON 파싱 실패 (exitCode=${code})`);
          }
          resolve({ exitCode: code, data });
        },
      );
    });
  }

  private isExecutable(candidate: string): boolean {
    try {
      const stat = fs.statSync(candidate);
      return stat.isFile();
    } catch {
      return false;
    }
  }

  /** PATH 환경변수에서 vibezoo[.exe] 탐색 (shell 미사용) */
  private findOnPath(exeName: string): string | null {
    const pathEnv = process.env.PATH || '';
    const dirs = pathEnv.split(path.delimiter).filter(Boolean);
    const names = process.platform === 'win32' ? [exeName, 'vibezoo'] : [exeName];
    for (const dir of dirs) {
      for (const name of names) {
        const candidate = path.join(dir, name);
        if (this.isExecutable(candidate)) {
          return candidate;
        }
      }
    }
    return null;
  }
}
