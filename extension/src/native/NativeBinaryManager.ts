// VibeZoo: Native C++20 binary 관리자
// vibezoo.exe 탐색/실행을 전담하며, 항상 shell-free execFile만 사용한다 (§8.3).
// - resolveBinary(): 설정 → 개발 빌드 → %VIBEZOO_HOME%\.vibezoo\bin → VSIX bin/ → PATH
// - runDoctor() / listTools(): TTL 캐시 (30s), 캐시 히트 시 <20ms
// - ensureInstalledAndConfigured(): `install --tools zoo-code --json` 자동 설치/업그레이드

import { execFile } from 'child_process';
import * as fs from 'fs';
import * as os from 'os';
import * as path from 'path';
import * as vscode from 'vscode';
import { ConfigService } from '../config/ConfigService';
import { getGlobalMcpSettingsPath } from '../platform/VscodePaths';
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
    if (configured && this.isExecutable(configured)) {
      return configured;
    }

    if (this.context.extensionMode === vscode.ExtensionMode.Development) {
      const devPath = path.resolve(this.context.extensionPath, '..', 'native', 'build', EXE_NAME);
      if (this.isExecutable(devPath)) {
        return devPath;
      }
    }

    const home = process.env.VIBEZOO_HOME || path.join(os.homedir(), '.vibezoo');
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

  /** 탐색 결과를 캐시한다. 설정/환경이 바뀌지 않으면 재탐색하지 않음. */
  getBinaryPath(): string | null {
    const configured = ConfigService.getBinaryPath().trim();
    const cacheKey = `${this.context.extensionPath}|${this.context.extensionMode}|${configured}|${process.env.VIBEZOO_HOME ?? ''}`;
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
    const report = await this.runJson<DoctorReport>(args);
    this._doctorCache = { at: Date.now(), report };
    return report;
  }

  /** `vibezoo list-tools --json` (TTL 캐시). */
  async listTools(force = false): Promise<ToolListResponse | null> {
    if (!force && this._toolsCache && Date.now() - this._toolsCache.at < CACHE_TTL_MS) {
      return this._toolsCache.tools;
    }
    const tools = await this.runJson<ToolListResponse>(['list-tools', '--json']);
    this._toolsCache = { at: Date.now(), tools };
    return tools;
  }

  /** `vibezoo error mark-auto-fix --entry-id <id> --success <bool>` */
  async markAutoFix(entryId: string, success: boolean): Promise<boolean> {
    const result = await this.runJson(['error', 'mark-auto-fix', '--entry-id', entryId, '--success', String(success)]);
    return result !== null;
  }

  /** `vibezoo --version --json` */
  async getVersion(): Promise<{ version: string; toolCount: number } | null> {
    return this.runJson<{ version: string; toolCount: number }>(['--version', '--json']);
  }

  /**
   * 번들/탐색된 바이너리로 `install --tools zoo-code --json` 실행.
   * 성공 시 doctor/tools 캐시를 무효화한다. 동시 호출은 단일 프로미스로 합류.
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
  }

  private async doInstall(): Promise<boolean> {
    const binary = this.getBinaryPath();
    if (!binary) {
      console.warn('[NativeBinaryManager] 설치 가능한 vibezoo 바이너리를 찾을 수 없음');
      return false;
    }
    const result = await this.runJson(
      [
        'install',
        '--tools',
        'zoo-code',
        '--zoo-settings',
        getGlobalMcpSettingsPath(),
        '--json',
      ],
      INSTALL_TIMEOUT_MS,
    );
    if (result === null) {
      return false;
    }
    this.invalidateCache();
    console.log(`[NativeBinaryManager] ✅ install 완료: ${binary}`);
    return true;
  }

  /**
   * shell-free execFile 실행. exit 0 또는 1 모두 stdout JSON을 파싱한다
   * (§7.1: 소비자는 exit 0/1에서 stdout JSON 파싱).
   * exit 2(인자 오류)/시그널/타임아웃 시 null.
   */
  private runJson<T = unknown>(args: string[], timeoutMs = DEFAULT_TIMEOUT_MS): Promise<T | null> {
    return new Promise((resolve) => {
      const binary = this.getBinaryPath();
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
          env: { ...process.env, VIBEZOO_LANG: vscode.env.language },
        },
        (err, stdout, stderr) => {
          const code = (err as any)?.code;
          const killed = !!(err as any)?.killed;
          if (killed || code === 2 || (err && code !== 0 && code !== 1)) {
            console.warn(`[NativeBinaryManager] ${args.join(' ')} 실패: code=${code} stderr=${String(stderr).slice(0, 200)}`);
            resolve(null);
            return;
          }
          try {
            resolve(JSON.parse(stdout) as T);
          } catch {
            console.warn(`[NativeBinaryManager] ${args.join(' ')} stdout JSON 파싱 실패`);
            resolve(null);
          }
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
