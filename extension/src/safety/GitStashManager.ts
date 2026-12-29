// VibeZoo Wave 2: Git Stash Manager (YOLO 진입/퇴장 stash 자동화).
//
// SEC: 모든 git 호출은 shell-free execFile + 절대 경로 git 실행 파일로만
// 수행한다. exec()는 cmd.exe를 거치므로 워크스페이스에 심어진 git.cmd가
// 그대로 실행된다(CWE-427). execFile(shell:false) + 절대 경로는 PATH/cwd
// 하이재킹을 모두 차단한다.
//
// FIX-073:
// - enterYolo: "No local changes to save" 감지 시 stashName=null (빈 트리 오탐 방지)
// - exitYolo: 자동 스테이징 + 훅 우회 커밋 제거 (사용자가 직접 검토·커밋).
//   복원 경로는 vibezoo.instantRewind 완료를 await한 뒤 stash pop (순차 실행, 레이스 방지)
// - resolveGitExecutable: PATH 항목의 감싸는 따옴표 제거

import * as vscode from 'vscode';
import { NotificationThrottle } from '../ui/StatusBarManager';
import * as child_process from 'child_process';
import * as fs from 'fs';
import * as path from 'path';

/** stash/commit 작업 상한 (ms) */
const GIT_TIMEOUT_MS = 60000;

/** exec 동등 stdout 캡 (stash 출력이 1 MiB를 넘지 않게) */
const GIT_MAX_BUFFER = 8 * 1024 * 1024;

function isAbsoluteDir(p: string): boolean {
  return p.length > 0 && path.isAbsolute(p);
}

function findExistingFile(candidates: string[]): string | null {
  for (const candidate of candidates) {
    if (!isAbsoluteDir(candidate)) continue;
    try {
      if (fs.statSync(candidate).isFile()) return candidate;
    } catch { /* next candidate */ }
  }
  return null;
}

/** 감싸는 따옴표/공백 제거 (`"C:\Program Files\Git\cmd"` → `C:\Program Files\Git\cmd`) */
function stripWrappingQuotes(value: string): string {
  return value.trim().replace(/^"+|"+$/g, '');
}

/**
 * Windows에서 실제 git.exe의 절대 경로를 해석한다. PATH/cwd에서 상대 이름으로
 * 실행하지 않으므로 워크스페이스에 심어진 git.exe/git.cmd가 실행되지 않는다.
 * POSIX는 execvp가 PATH만 검색하므로 'git'을 그대로 사용한다.
 */
export function resolveGitExecutable(
  platform: string = process.platform,
  env: NodeJS.ProcessEnv = process.env,
): string | null {
  if (platform !== 'win32') return 'git';

  const candidates: string[] = [];
  const override = stripWrappingQuotes(env.VIBEZOO_GIT_EXE ?? '');
  if (override) candidates.push(override);

  const suffixes = ['Git\\cmd\\git.exe', 'Git\\bin\\git.exe'];
  const roots: Array<string | undefined> = [
    env.ProgramFiles,
    env['ProgramFiles(x86)'],
    env.LOCALAPPDATA ? path.join(env.LOCALAPPDATA, 'Programs') : undefined,
  ];
  for (const root of roots) {
    const cleaned = stripWrappingQuotes(root ?? '');
    if (!cleaned) continue;
    for (const suffix of suffixes) candidates.push(path.join(cleaned, suffix));
  }

  // PATH 항목 중 절대 경로만 사용한다 ('.' == cwd 하이재킹 차단).
  // Windows PATH는 `"C:\Program Files\Git\cmd"`처럼 따옴표로 감쌀 수 있다.
  const pathValue = env.PATH ?? env.Path ?? '';
  for (const rawDir of pathValue.split(';')) {
    const dir = stripWrappingQuotes(rawDir);
    if (!isAbsoluteDir(dir)) continue;
    candidates.push(path.join(dir, 'git.exe'));
  }
  return findExistingFile(candidates);
}

/** Minimal allowlisted environment keys passed to child git processes. */
const ALLOWED_GIT_ENV_KEYS: ReadonlySet<string> = new Set([
  'PATH', 'SystemRoot', 'WINDIR', 'COMSPEC', 'TEMP', 'TMP',
  'USERPROFILE', 'HOME', 'HOMEDRIVE', 'HOMEPATH', 'LANG', 'LC_ALL',
]);
const ALLOWED_GIT_ENV_KEYS_UPPER: ReadonlySet<string> = new Set(
  [...ALLOWED_GIT_ENV_KEYS].map((k) => k.toUpperCase()),
);

/** Prepend hardened git `-c` flags disabling hooks, fsmonitor, external diff, pager, ssh, and ext protocol. */
export function buildHardenedGitArgs(args: string[], platform: string = process.platform): string[] {
  const nullHooksPath = platform === 'win32' ? 'NUL' : '/dev/null';
  return [
    '-c', 'core.fsmonitor=false',
    '-c', `core.hooksPath=${nullHooksPath}`,
    '-c', 'protocol.ext.allow=never',
    '-c', 'credential.helper=',
    '-c', 'core.sshCommand=false',
    '-c', 'diff.external=',
    '-c', 'core.pager=cat',
    ...args,
  ];
}

/** Filter process environment down to a minimal allowlist so secrets are not inherited by git. */
export function buildSafeGitEnv(
  env: NodeJS.ProcessEnv = process.env,
  platform: string = process.platform,
): NodeJS.ProcessEnv {
  const out: NodeJS.ProcessEnv = {};
  for (const [k, v] of Object.entries(env)) {
    if (v === undefined) continue;
    const allowed = platform === 'win32'
      ? ALLOWED_GIT_ENV_KEYS_UPPER.has(k.toUpperCase())
      : ALLOWED_GIT_ENV_KEYS.has(k);
    if (allowed) out[k] = v;
  }
  out.GIT_CONFIG_NOSYSTEM = '1';
  out.GIT_TERMINAL_PROMPT = '0';
  return out;
}

export class GitStashManager {
  private stashName: string | null = null;
  private yoloActive = false;
  private workspaceRoot: string | null = null;

  constructor() {
    const folders = vscode.workspace.workspaceFolders;
    this.workspaceRoot = folders?.[0]?.uri.fsPath ?? null;
  }

  private get cwd(): string {
    return this.workspaceRoot || '.';
  }

  /** YOLO 모드 진입 상태 여부 (스태시 생성 여부와 무관) */
  isInYoloMode(): boolean {
    return this.yoloActive;
  }

  /** shell 없는 git 실행 — args 배열은 그대로 argv가 된다. stdout 반환. */
  private git(args: string[]): Promise<string> {
    const gitExe = resolveGitExecutable();
    if (!gitExe) {
      return Promise.reject(new Error('git executable not found'));
    }
    return new Promise<string>((resolve, reject) => {
      child_process.execFile(
        gitExe,
        buildHardenedGitArgs(args),
        {
          cwd: this.cwd,
          timeout: GIT_TIMEOUT_MS,
          maxBuffer: GIT_MAX_BUFFER,
          windowsHide: true,
          shell: false,
          env: buildSafeGitEnv(process.env),
        },
        (error, stdout) => (error ? reject(error) : resolve(String(stdout ?? ''))),
      );
    });
  }

  /** YOLO 모드 진입 — 현재 상태를 stash에 저장 (변경사항이 없으면 stashName=null) */
  async enterYolo(): Promise<boolean> {
    if (this.yoloActive) return true;

    const timestamp = new Date().toISOString().replace(/[:.]/g, '-');
    const stashName = `vibezoo-yolo-${timestamp}`;

    try {
      const stdout = await this.git(['stash', 'push', '-m', stashName, '--include-untracked']);
      if (/No local changes to save/i.test(stdout)) {
        // 빈 워킹 트리: 스태시가 만들어지지 않았으므로 기록하지 않는다
        this.stashName = null;
        this.yoloActive = true;
        NotificationThrottle.showInfo(
          vscode.l10n.t('VibeZoo: YOLO mode started — no local changes to stash.')
        );
        return true;
      }
      this.stashName = stashName;
      this.yoloActive = true;
      NotificationThrottle.showInfo(
        vscode.l10n.t('VibeZoo: YOLO mode started — current state saved to stash.')
      );
      return true;
    } catch (err: any) {
      // Git 저장소가 아니거나 stash 실패 — yocto만으로도 작동
      console.warn('[VibeZoo] Git stash 실패 (yocto로만 진행):', err.message);
      this.stashName = null;
      this.yoloActive = true;
      NotificationThrottle.showInfo(
        vscode.l10n.t('VibeZoo: YOLO mode started with yocto snapshots only (git stash unavailable).')
      );
      return true;
    }
  }

  /**
   * YOLO 모드 퇴장.
   * @param keepChanges true: 현재 변경을 워킹 트리에 그대로 유지 (자동 커밋하지 않음)
   *                    false: 이전 상태로 복원 — instantRewind 완료 대기 후 stash pop
   */
  async exitYolo(keepChanges: boolean): Promise<void> {
    try {
      if (keepChanges) {
        // 자동 스테이징/커밋/훅 우회 없음: 사용자가 직접 검토·커밋한다
        NotificationThrottle.showInfo(
          vscode.l10n.t('VibeZoo: YOLO complete — changes left in the working tree. Review and commit them yourself.')
        );
      } else {
        // 1) yocto Instant Rewind 완료를 기다린 뒤 2) stash 복원 (순차 실행, 레이스 방지)
        try {
          await vscode.commands.executeCommand('vibezoo.instantRewind');
        } catch (err: any) {
          console.warn('[VibeZoo] Instant Rewind 실패:', err?.message);
        }
        if (this.stashName) {
          try {
            await this.git(['stash', 'pop', `stash@{/${this.stashName}}`]);
          } catch (err: any) {
            console.warn('[VibeZoo] Git stash pop 실패:', err.message);
          }
        }
      }
    } finally {
      this.stashName = null;
      this.yoloActive = false;
    }
  }

  /** Git 저장소인지 확인 */
  isGitRepo(): boolean {
    try {
      const gitDir = path.join(this.workspaceRoot || '', '.git');
      return fs.existsSync(gitDir);
    } catch {
      return false;
    }
  }
}
