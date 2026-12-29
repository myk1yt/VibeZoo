// VibeZoo Wave 2: Git Stash Manager (YOLO 진입/퇴장 stash 자동화).
//
// SEC: 모든 git 호출은 shell-free execFile + 절대 경로 git 실행 파일로만
// 수행한다. exec()는 cmd.exe를 거치므로 워크스페이스에 심어진 git.cmd가
// 그대로 실행된다(CWE-427). execFile(shell:false) + 절대 경로는 PATH/cwd
// 하이재킹을 모두 차단한다.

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

/**
 * Windows에서 실제 git.exe의 절대 경로를 해석한다. PATH/cwd에서 상대 이름으로
 * 실행하지 않으므로 워크스페이스에 심어진 git.exe/git.cmd가 실행되지 않는다.
 * POSIX는 execvp가 PATH만 검색하므로 'git'을 그대로 사용한다.
 */
function resolveGitExecutable(): string | null {
  if (process.platform !== 'win32') return 'git';

  const candidates: string[] = [];
  const override = process.env.VIBEZOO_GIT_EXE;
  if (override) candidates.push(override);

  const suffixes = ['Git\\cmd\\git.exe', 'Git\\bin\\git.exe'];
  const roots: Array<string | undefined> = [
    process.env.ProgramFiles,
    process.env['ProgramFiles(x86)'],
    process.env.LOCALAPPDATA ? path.join(process.env.LOCALAPPDATA, 'Programs') : undefined,
  ];
  for (const root of roots) {
    if (!root) continue;
    for (const suffix of suffixes) candidates.push(path.join(root, suffix));
  }

  // PATH 항목 중 절대 경로만 사용한다 ('.' == cwd 하이재킹 차단).
  const pathDirs = (process.env.PATH ?? '').split(';');
  for (const dir of pathDirs) {
    candidates.push(path.join(dir, 'git.exe'));
  }
  return findExistingFile(candidates);
}

export class GitStashManager {
  private stashName: string | null = null;
  private workspaceRoot: string | null = null;

  constructor() {
    const folders = vscode.workspace.workspaceFolders;
    this.workspaceRoot = folders?.[0]?.uri.fsPath ?? null;
  }

  private get cwd(): string {
    return this.workspaceRoot || '.';
  }

  /** shell 없는 git 실행 — args 배열은 그대로 argv가 된다. */
  private git(args: string[]): Promise<void> {
    const gitExe = resolveGitExecutable();
    if (!gitExe) {
      return Promise.reject(new Error('git executable not found'));
    }
    return new Promise<void>((resolve, reject) => {
      child_process.execFile(
        gitExe,
        args,
        {
          cwd: this.cwd,
          timeout: GIT_TIMEOUT_MS,
          maxBuffer: GIT_MAX_BUFFER,
          windowsHide: true,
          shell: false,
        },
        (error) => (error ? reject(error) : resolve()),
      );
    });
  }

  /** YOLO 모드 진입 — 현재 상태를 stash에 저장 */
  async enterYolo(): Promise<boolean> {
    const timestamp = new Date().toISOString().replace(/[:.]/g, '-');
    this.stashName = `vibezoo-yolo-${timestamp}`;

    try {
      await this.git(['stash', 'push', '-m', this.stashName, '--include-untracked']);

      NotificationThrottle.showInfo(
        vscode.l10n.t('VibeZoo: YOLO mode started — current state saved to stash.')
      );
      return true;
    } catch (err: any) {
      // Git 저장소가 아니거나 stash 실패 — yocto만으로도 작동
      console.warn('[VibeZoo] Git stash 실패 (yocto로만 진행):', err.message);
      return false;
    }
  }

  /** YOLO 모드 퇴장 — 성공 시 커밋, 실패 시 복구 */
  async exitYolo(success: boolean): Promise<void> {
    if (success) {
      try {
        // YOLO 성공: 변경사항을 자동 커밋
        await this.git(['add', '-A']);
        const timestamp = new Date().toISOString().replace(/[:.]/g, '-');
        await this.git(['commit', '-m', `vibezoo-yolo-complete-${timestamp}`, '--no-verify']);
        NotificationThrottle.showInfo(
          vscode.l10n.t('VibeZoo: YOLO complete — changes committed.')
        );
      } catch (err: any) {
        console.warn('[VibeZoo] Git 커밋 실패:', err.message);
      }
    } else {
      // YOLO 실패: 사용자에게 되돌릴지 묻기
      // 버튼 라벨은 로컬라이즈되므로 선택 비교에는 같은 변수를 사용한다
      const instantRewind = vscode.l10n.t('Instant Rewind');
      const handleManually = vscode.l10n.t('Handle manually');
      const choice = await NotificationThrottle.showWarning(
        vscode.l10n.t('YOLO failed. Roll back to the previous state?'),
        instantRewind,
        handleManually
      );

      if (choice === instantRewind) {
        vscode.commands.executeCommand('vibezoo.instantRewind');
      }

      // Git stash 복원 시도
      if (this.stashName) {
        try {
          await this.git(['stash', 'pop', `stash@{/${this.stashName}}`]);
        } catch (err: any) {
          console.warn('[VibeZoo] Git stash pop 실패:', err.message);
        }
      }
    }

    this.stashName = null;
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
