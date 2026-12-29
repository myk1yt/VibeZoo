// VibeZoo Wave 2: yocto — Lightweight Snapshot System
// onWillSaveTextDocument 시점에 "저장 직전 디스크 바이트"를 fs.copyFile로 즉시 백업한다.
// - 워크스페이스 경계 내부 파일만 백업/복원한다 (외부 경로 거부)
// - 신규 파일은 existedBefore:false 로 버퍼 텍스트를 기록한다
// - Instant Rewind는 최신 스냅샷(직전 디스크 상태)을 우선 복원하고 base revision으로 폴백한다
// - vz_refactor 백업(<vibezooHome>/.vibezoo-backup/*.bak)을 감시해 AI 편집도 스냅샷에 편입한다

import * as vscode from 'vscode';
import * as fs from 'fs';
import * as path from 'path';
import * as os from 'os';
import * as crypto from 'crypto';
import { YoctoSnapshot, YoctoFileEntry } from '../types';
import { readJsonSafeSync, writeJsonAtomicSync } from '../platform/AtomicFs';
import { vibezooBackupDir } from '../platform/VscodePaths';

/** Validate a Yocto session ID to prevent path traversal (`../`, separators, `.`, `..`). */
export function isValidSessionId(id: string): boolean {
  return typeof id === 'string' && /^[A-Za-z0-9._-]{1,128}$/.test(id) && id !== '.' && id !== '..';
}

function isStrictlyInsideDir(parentDir: string, candidatePath: string): boolean {
  const rel = path.relative(parentDir, candidatePath);
  return !!rel && !rel.startsWith('..') && !path.isAbsolute(rel);
}

function resolveRealPathAllowMissing(targetPath: string): string | null {
  const tail: string[] = [];
  let cursor = path.resolve(targetPath);
  for (;;) {
    try {
      const real = fs.realpathSync.native(cursor);
      return tail.length > 0 ? path.join(real, ...tail.reverse()) : real;
    } catch (err: any) {
      if (err?.code !== 'ENOENT' && err?.code !== 'ENOTDIR') {
        return null;
      }
      const parent = path.dirname(cursor);
      if (parent === cursor) return null;
      tail.push(path.basename(cursor));
      cursor = parent;
    }
  }
}

function isExistingSymlink(targetPath: string): boolean {
  try {
    return fs.lstatSync(targetPath).isSymbolicLink();
  } catch {
    return false;
  }
}

interface YoctoFileEntryMeta extends YoctoFileEntry {
  existedBefore?: boolean;
}

interface SnapshotFileRef {
  originalPath: string;
  backupPath: string;
  existedBefore?: boolean;
}

interface SnapshotManifest {
  id: string;
  sessionId: string;
  timestamp: number;
  files: Array<{ originalPath: string; backupRelPath: string; existedBefore: boolean }>;
}

export class YoctoManager {
  private snapshotsDir: string;
  private watcher: vscode.FileSystemWatcher | null = null;
  private trackedFiles: Set<string> = new Set();
  private currentSessionId: string;
  private activeSnapshots: YoctoSnapshot[] = [];
  private readonly MAX_SNAPSHOTS = 50;
  private snapshotSeq = 0;
  private static sessionSeq = 0;

  constructor() {
    this.snapshotsDir = path.join(os.homedir(), '.zoo-code', 'yocto');
    fs.mkdirSync(this.snapshotsDir, { recursive: true });
    YoctoManager.sessionSeq += 1;
    this.currentSessionId = `session-${Date.now()}-${String(YoctoManager.sessionSeq).padStart(3, '0')}`;
  }

  activate(context: vscode.ExtensionContext): void {
    // 저장 전 디스크 상태 백업: 리스너는 활성화 시점에 동기 등록하고
    // 실제 파일 I/O는 e.waitUntil로 비동기 처리한다 (활성화 지연 0ms).
    context.subscriptions.push(
      vscode.workspace.onWillSaveTextDocument((e) => {
        if (!this.isEnabled()) return;
        e.waitUntil(this.executeDirectBackup(e.document));
      })
    );

    // AI(vz_refactor) 직접 디스크 수정 스냅샷 연계
    this.startAiBackupWatcher(context);

    // activate 시 자동 스냅샷 생성 (Extension 재시작 후 첫 백업 대비)
    this.createSnapshot('auto');

    // 주기적 정리: 30일 이상 지난 스냅샷 삭제
    this.cleanupOldSnapshots(30);
  }

  private isEnabled(): boolean {
    try {
      return vscode.workspace.getConfiguration('vibezoo').get<boolean>('yolo.enabled', true) !== false;
    } catch {
      return true;
    }
  }

  /** YOLO 진입 시 전체 스냅샷 생성 */
  async createSnapshot(trigger: 'manual' | 'auto' | 'yolo-enter' | 'pre-edit'): Promise<YoctoSnapshot> {
    this.snapshotSeq += 1;
    const snapshotId = `snap-${Date.now()}-${String(this.snapshotSeq).padStart(4, '0')}`;
    const snapshot: YoctoSnapshot = {
      id: snapshotId,
      sessionId: this.currentSessionId,
      timestamp: Date.now(),
      trigger,
      files: [],
      isBase: this.activeSnapshots.length === 0,
    };

    this.activeSnapshots.push(snapshot);
    if (this.activeSnapshots.length > this.MAX_SNAPSHOTS) {
      const evictIndex = this.activeSnapshots.findIndex((s) => !s.isBase);
      if (evictIndex !== -1) {
        this.activeSnapshots.splice(evictIndex, 1);
      } else {
        this.activeSnapshots.shift();
      }
    }
    return snapshot;
  }

  /** 디스크에서 최신 스냅샷 파일 목록을 로드 (인메모리 의존성 제거, manifest 우선) */
  private loadSnapshotFromDisk(targetSession: string): { files: SnapshotFileRef[] } {
    if (!isValidSessionId(targetSession)) {
      console.warn(`[Yocto] Refused invalid sessionId: ${String(targetSession)}`);
      return { files: [] };
    }
    const sessionDir = path.resolve(this.snapshotsDir, targetSession);
    if (!isStrictlyInsideDir(path.resolve(this.snapshotsDir), sessionDir)) {
      console.warn(`[Yocto] Refused sessionId escaping snapshotsDir: ${targetSession}`);
      return { files: [] };
    }
    if (!fs.existsSync(sessionDir) || isExistingSymlink(sessionDir)) {
      return { files: [] };
    }

    const entries = fs.readdirSync(sessionDir)
      .map((name) => ({ name, fullPath: path.join(sessionDir, name) }))
      .filter((e) => {
        try {
          return fs.statSync(e.fullPath).isDirectory();
        } catch {
          return false;
        }
      })
      .sort((a, b) => b.name.localeCompare(a.name));

    for (const entry of entries) {
      const fromManifest = this.readManifestFiles(entry.fullPath);
      if (fromManifest.length > 0) return { files: fromManifest };

      const legacy = this.walkSnapshotDir(entry.fullPath);
      if (legacy.length > 0) return { files: legacy };
    }

    return { files: [] };
  }

  /** manifest.json에서 복원 목록을 읽는다 (원본 경로/백업 경로/existedBefore 메타데이터) */
  private readManifestFiles(snapshotDir: string): SnapshotFileRef[] {
    const manifestPath = path.join(snapshotDir, 'manifest.json');
    if (!fs.existsSync(manifestPath)) return [];
    const manifest = readJsonSafeSync<SnapshotManifest>(manifestPath);
    if (!manifest || !Array.isArray(manifest.files)) return [];

    const files: SnapshotFileRef[] = [];
    for (const f of manifest.files) {
      if (!f || typeof f.originalPath !== 'string' || typeof f.backupRelPath !== 'string') continue;
      if (!path.isAbsolute(f.originalPath)) continue;
      const backupPath = path.resolve(snapshotDir, f.backupRelPath);
      const rel = path.relative(snapshotDir, backupPath);
      if (!rel || rel.startsWith('..') || path.isAbsolute(rel)) continue;
      files.push({
        originalPath: f.originalPath,
        backupPath,
        existedBefore: f.existedBefore !== false,
      });
    }
    return files;
  }

  /** 레거시 스냅샷(manifest 없음): 디렉토리 순회로 복원 목록 역산 */
  private walkSnapshotDir(snapshotDir: string): SnapshotFileRef[] {
    const files: SnapshotFileRef[] = [];
    const walkDir = (dir: string) => {
      let items: string[];
      try {
        items = fs.readdirSync(dir);
      } catch {
        return;
      }
      for (const item of items) {
        if (item === 'manifest.json' || item.startsWith('.tmp-') || item.includes('.tmp.')) continue;
        const itemPath = path.join(dir, item);
        try {
          if (fs.statSync(itemPath).isDirectory()) {
            walkDir(itemPath);
            continue;
          }
          // backupPath = <snapshotsDir>/<sessionId>/<timestamp>/<relativePath>
          const rel = path.relative(snapshotDir, itemPath);
          const workspaceFolders = vscode.workspace.workspaceFolders;
          if (workspaceFolders && workspaceFolders.length > 0) {
            const originalPath = path.join(workspaceFolders[0].uri.fsPath, rel);
            files.push({ originalPath, backupPath: itemPath, existedBefore: true });
          }
        } catch {
          // 파일/디렉토리 읽기 실패 시 무시
        }
      }
    };

    walkDir(snapshotDir);
    return files;
  }

  /** ~/.zoo-code/yocto/ 디렉토리에서 세션 폴더 목록 반환 (최신순) */
  listSessions(): string[] {
    try {
      if (!fs.existsSync(this.snapshotsDir)) return [];
      const entries = fs.readdirSync(this.snapshotsDir, { withFileTypes: true });
      return entries
        .filter((e) => e.isDirectory())
        .map((e) => e.name)
        .sort((a, b) => b.localeCompare(a)) // 최신순
        .slice(0, 50);
    } catch {
      return [];
    }
  }

  /** Instant Rewind — 최신 yocto 스냅샷(저장 직전 디스크 상태)의 모든 파일 복구 */
  async instantRewind(sessionId?: string): Promise<{ restoredFiles: number; totalFiles: number; durationMs: number }> {
    const targetSession = sessionId || this.currentSessionId;
    const startTime = Date.now();

    // 1) 인메모리 스냅샷 중 최신 것 우선 (base revision은 가장 오래되어 자연스러운 폴백이 된다)
    const candidates = this.activeSnapshots
      .filter((s) => s.sessionId === targetSession && s.files.length > 0)
      .sort((a, b) => (b.timestamp - a.timestamp) || b.id.localeCompare(a.id));

    let fileList: SnapshotFileRef[];
    if (candidates.length > 0) {
      fileList = candidates[0].files.map((f) => ({
        originalPath: f.originalPath,
        backupPath: f.backupPath,
        existedBefore: (f as YoctoFileEntryMeta).existedBefore !== false,
      }));
    } else {
      // 2) 인메모리에 없으면 디스크에서 직접 로드
      const loaded = this.loadSnapshotFromDisk(targetSession);
      if (loaded.files.length === 0) {
        throw new Error(vscode.l10n.t('No snapshot to rewind.'));
      }
      fileList = loaded.files;
    }

    // 3) 복원 경계 검사: 현재 워크스페이스 내부 경로만 복원한다
    const allowed = fileList.filter((f) => this.isInsideWorkspace(f.originalPath));
    if (allowed.length === 0) {
      throw new Error(vscode.l10n.t('Rewind refused: snapshot targets are outside the workspace.'));
    }
    if (allowed.length < fileList.length) {
      console.warn(`[Yocto] 워크스페이스 외부 스냅샷 대상 ${fileList.length - allowed.length}건 무시`);
    }

    let restored = 0;

    // 역순으로 복구 (Atomic 트랜잭션 방식)
    const reversedFiles = [...allowed].reverse();
    const backupOfCurrent: Array<{ originalPath: string; tempPath: string }> = [];

    // 1단계: 복구 대상 파일들의 현재 상태를 임시로 저장
    try {
      for (const file of reversedFiles) {
        if (isExistingSymlink(file.originalPath)) {
          throw new Error(`Refusing to rewind symlink target: ${file.originalPath}`);
        }
        if (fs.existsSync(file.originalPath)) {
          const tempPath = `${file.originalPath}.tmp.rewind.${crypto.randomUUID()}`;
          fs.copyFileSync(file.originalPath, tempPath);
          backupOfCurrent.push({ originalPath: file.originalPath, tempPath });
        }
      }

      // 2단계: 복구 진행
      for (const file of reversedFiles) {
        if (isExistingSymlink(file.originalPath) || !this.isInsideWorkspace(file.originalPath)) {
          throw new Error(`Refusing to overwrite symlink or out-of-workspace target: ${file.originalPath}`);
        }
        if (fs.existsSync(file.backupPath) && !isExistingSymlink(file.backupPath)) {
          fs.mkdirSync(path.dirname(file.originalPath), { recursive: true });
          fs.copyFileSync(file.backupPath, file.originalPath);
          restored++;
        }
      }

      // 3단계: 임시 백업 파일 삭제
      for (const b of backupOfCurrent) {
        if (fs.existsSync(b.tempPath)) {
          fs.unlinkSync(b.tempPath);
        }
      }
    } catch (err) {
      // 복구 실패 시: 임시 백업된 파일들을 다시 원상복구(Fall-back)
      console.error(`[Yocto] 트랜잭션 실패, 롤백 수행...`, err);
      for (const b of backupOfCurrent) {
        if (fs.existsSync(b.tempPath)) {
          fs.copyFileSync(b.tempPath, b.originalPath);
          fs.unlinkSync(b.tempPath);
        }
      }
      throw new Error(vscode.l10n.t('Rewind failed (rolled back): {0}', (err as Error).message));
    }

    // VS Code 문서 캐시 새로고침
    for (const file of reversedFiles) {
      try {
        const doc = await vscode.workspace.openTextDocument(file.originalPath);
        await vscode.window.showTextDocument(doc, { preview: true, preserveFocus: true });
      } catch {
        // 파일이 없거나 열 수 없는 경우 무시
      }
    }

    const durationMs = Date.now() - startTime;
    return { restoredFiles: restored, totalFiles: allowed.length, durationMs };
  }

  /**
   * 저장 직전 백업: 저장되려는 버퍼가 아니라 "디스크에 저장된 이전 바이트"를 스냅샷으로 남긴다.
   * 신규 파일(디스크에 없음)은 existedBefore:false 로 버퍼 텍스트를 기록한다.
   */
  async executeDirectBackup(document: vscode.TextDocument): Promise<void> {
    try {
      const uri = document?.uri;
      if (!uri || typeof uri.fsPath !== 'string' || !uri.fsPath) return;
      if (uri.scheme && uri.scheme !== 'file') return;

      const fsPath = uri.fsPath;
      const boundary = this.workspaceRelativePath(uri);
      if (!boundary) return; // 워크스페이스 외부 파일은 백업하지 않는다
      const rel = boundary.rel;

      const existed = fs.existsSync(fsPath);

      // 최초 원본(Base Revision) 보장 (디스크에 이미 존재하는 파일만)
      if (!this.trackedFiles.has(fsPath)) {
        this.trackedFiles.add(fsPath);
        if (existed) {
          await this.backupToBaseRevision(fsPath, rel);
        }
      }

      const snapshot = await this.createSnapshot('pre-edit');
      const backupDir = path.join(this.snapshotsDir, this.currentSessionId, snapshot.id);
      const backupPath = path.join(backupDir, rel);

      fs.mkdirSync(path.dirname(backupPath), { recursive: true });
      const tmpFile = path.join(path.dirname(backupPath), `.tmp-${crypto.randomUUID()}`);

      if (existed) {
        // 저장되기 전의 디스크 원본 바이트를 백업
        await fs.promises.copyFile(fsPath, tmpFile);
      } else {
        // 신규 파일: 디스크 이전 상태가 없으므로 버퍼 텍스트를 기록
        await fs.promises.writeFile(tmpFile, document.getText(), 'utf-8');
      }
      await fs.promises.rename(tmpFile, backupPath);

      const stat = fs.statSync(backupPath);
      const entry: YoctoFileEntryMeta = {
        originalPath: fsPath,
        backupPath,
        hash: crypto.createHash('sha256').update(rel.split(path.sep).join('/')).digest('hex').substring(0, 16),
        size: stat.size,
        mtime: stat.mtimeMs,
        existedBefore: existed,
      };
      snapshot.files.push(entry);
      if (snapshot.files.length > 500) {
        snapshot.files = snapshot.files.slice(-500);
      }
      this.writeSnapshotManifest(this.currentSessionId, snapshot);
    } catch (err) {
      console.error(`[Yocto] 백업 실패: ${document?.uri?.fsPath}`, err);
    }
  }

  /** vz_refactor 백업(<vibezooHome>/.vibezoo-backup/*.bak) 감시 → AI 편집도 되감기 가능 */
  private startAiBackupWatcher(context: vscode.ExtensionContext): void {
    try {
      const folders = vscode.workspace.workspaceFolders;
      if (!folders || folders.length === 0) return;
      const backupRoot = vibezooBackupDir();
      const watcher = vscode.workspace.createFileSystemWatcher(
        new vscode.RelativePattern(vscode.Uri.file(backupRoot), '**/*.bak')
      );
      const sub = watcher.onDidCreate((uri) => {
        if (!this.isEnabled()) return;
        this.ingestAiBackup(uri.fsPath).catch((err: any) => {
          console.warn('[Yocto] AI 백업 수집 실패:', err?.message ?? err);
        });
      });
      this.watcher = watcher;
      context.subscriptions.push(watcher, sub);
    } catch (err: any) {
      console.warn('[Yocto] AI 백업 감시 시작 실패:', err?.message ?? err);
    }
  }

  /**
   * vz_refactor 백업 파일을 스냅샷으로 편입한다.
   * 파일명: <HH-MM-SS>_<stem>_<sha256(rel)[0..12]><ext>_<ns>.bak
   * 내용은 편집 전 원본 바이트다.
   */
  async ingestAiBackup(backupFilePath: string): Promise<boolean> {
    try {
      if (!fs.existsSync(backupFilePath)) return false;
      const match = /^\d{2}-\d{2}-\d{2}_(.+)_([0-9a-f]{12})(\.[A-Za-z0-9]+)?_\d+\.bak$/.exec(path.basename(backupFilePath));
      if (!match) return false;
      const stem = match[1];
      const hash12 = match[2];
      const ext = match[3] ?? '';
      const folders = vscode.workspace.workspaceFolders;
      if (!folders || folders.length === 0) return false;

      const target = this.findAiBackupTarget(folders, stem, hash12, ext);
      if (!target) return false;

      const snapshot = await this.createSnapshot('pre-edit');
      const backupDir = path.join(this.snapshotsDir, this.currentSessionId, snapshot.id);
      const backupPath = path.join(backupDir, target.rel);

      fs.mkdirSync(path.dirname(backupPath), { recursive: true });
      const tmpFile = path.join(path.dirname(backupPath), `.tmp-${crypto.randomUUID()}`);
      await fs.promises.copyFile(backupFilePath, tmpFile);
      await fs.promises.rename(tmpFile, backupPath);

      const stat = fs.statSync(backupPath);
      const entry: YoctoFileEntryMeta = {
        originalPath: target.originalPath,
        backupPath,
        hash: crypto.createHash('sha256').update(target.rel.split(path.sep).join('/')).digest('hex').substring(0, 16),
        size: stat.size,
        mtime: stat.mtimeMs,
        existedBefore: true,
      };
      snapshot.files.push(entry);
      this.writeSnapshotManifest(this.currentSessionId, snapshot);
      return true;
    } catch (err: any) {
      console.warn('[Yocto] AI 백업 수집 실패:', err?.message ?? err);
      return false;
    }
  }

  private findAiBackupTarget(
    folders: readonly vscode.WorkspaceFolder[],
    stem: string,
    hash12: string,
    ext: string,
  ): { originalPath: string; rel: string } | null {
    const skip = new Set(['node_modules', '.git', 'dist', 'build', 'out', 'coverage', 'target', '.next']);
    for (const folder of folders) {
      const root = folder.uri.fsPath;
      const stack: Array<{ dir: string; depth: number }> = [{ dir: root, depth: 0 }];
      while (stack.length > 0) {
        const current = stack.pop()!;
        if (current.depth > 12) continue;
        let items: fs.Dirent[];
        try {
          items = fs.readdirSync(current.dir, { withFileTypes: true });
        } catch {
          continue;
        }
        for (const item of items) {
          if (skip.has(item.name)) continue;
          const full = path.join(current.dir, item.name);
          if (item.isDirectory()) {
            stack.push({ dir: full, depth: current.depth + 1 });
            continue;
          }
          if (!item.isFile()) continue;
          if (path.parse(item.name).name !== stem) continue;
          const fileExt = path.extname(item.name);
          if (ext) {
            if (fileExt.toLowerCase() !== ext.toLowerCase()) continue;
          } else if (fileExt !== '') {
            continue;
          }
          const rel = path.relative(root, full);
          if (!rel || rel.startsWith('..') || path.isAbsolute(rel)) continue;
          const digest = crypto.createHash('sha256').update(rel.split(path.sep).join('/')).digest('hex');
          if (digest.startsWith(hash12)) {
            return { originalPath: full, rel };
          }
        }
      }
    }
    return null;
  }

  /** Base Revision에 파일의 최초 상태 기록 */
  private async backupToBaseRevision(fsPath: string, rel: string): Promise<void> {
    let baseSnapshot = this.activeSnapshots.find((s) => s.isBase);
    if (!baseSnapshot) {
      this.snapshotSeq += 1;
      baseSnapshot = {
        id: `snap-${Date.now()}-${String(this.snapshotSeq).padStart(4, '0')}`,
        sessionId: this.currentSessionId,
        timestamp: Date.now(),
        trigger: 'auto',
        files: [],
        isBase: true,
      };
      this.activeSnapshots.unshift(baseSnapshot);
    }

    const backupDir = path.join(this.snapshotsDir, this.currentSessionId, baseSnapshot.id);
    const backupPath = path.join(backupDir, rel);

    try {
      // 최초 원본은 디스크의 현재 상태(수정 전)를 백업
      if (!fs.existsSync(fsPath)) return;
      fs.mkdirSync(path.dirname(backupPath), { recursive: true });
      const tmpFile = path.join(path.dirname(backupPath), `.tmp-${crypto.randomUUID()}`);
      await fs.promises.copyFile(fsPath, tmpFile);
      await fs.promises.rename(tmpFile, backupPath);

      const stat = fs.statSync(backupPath);
      const entry: YoctoFileEntryMeta = {
        originalPath: fsPath,
        backupPath,
        hash: crypto.createHash('sha256').update(rel.split(path.sep).join('/')).digest('hex').substring(0, 16),
        size: stat.size,
        mtime: stat.mtimeMs,
        existedBefore: true,
      };
      baseSnapshot.files.push(entry);
      baseSnapshot.isBase = true;
      this.writeSnapshotManifest(this.currentSessionId, baseSnapshot);
    } catch (err) {
      console.error(`[Yocto] Base Revision 백업 실패: ${fsPath}`, err);
    }
  }

  /** 스냅샷 디렉토리에 manifest.json 기록 (복원 시 원본 경로 역산 불필요) */
  private writeSnapshotManifest(sessionId: string, snapshot: YoctoSnapshot): void {
    const snapshotDir = path.join(this.snapshotsDir, sessionId, snapshot.id);
    const files: SnapshotManifest['files'] = [];
    for (const f of snapshot.files) {
      const backupRelPath = path.relative(snapshotDir, f.backupPath);
      if (!backupRelPath || backupRelPath.startsWith('..') || path.isAbsolute(backupRelPath)) continue;
      files.push({
        originalPath: f.originalPath,
        backupRelPath: backupRelPath.split(path.sep).join('/'),
        existedBefore: (f as YoctoFileEntryMeta).existedBefore !== false,
      });
    }
    const manifest: SnapshotManifest = {
      id: snapshot.id,
      sessionId: snapshot.sessionId,
      timestamp: snapshot.timestamp,
      files,
    };
    try {
      writeJsonAtomicSync(path.join(snapshotDir, 'manifest.json'), manifest);
    } catch (err: any) {
      console.warn('[Yocto] 스냅샷 manifest 기록 실패:', err?.message ?? err);
    }
  }

  /** 워크스페이스 폴더 내부 상대 경로 계산 (외부/미소속이면 null) */
  private workspaceRelativePath(uri: vscode.Uri): { folderPath: string; rel: string } | null {
    const getFolder = (vscode.workspace as any).getWorkspaceFolder;
    const folder = typeof getFolder === 'function' ? vscode.workspace.getWorkspaceFolder(uri) : undefined;
    if (!folder) return null;
    const folderPath = folder.uri.fsPath;
    const rel = path.relative(folderPath, uri.fsPath);
    if (!rel || rel.startsWith('..') || path.isAbsolute(rel)) return null;
    return { folderPath, rel };
  }

  /** 대상 경로가 현재 워크스페이스 내부인지 검사 (심볼릭 링크 탈출 차단 포함) */
  private isInsideWorkspace(targetPath: string): boolean {
    if (!path.isAbsolute(targetPath)) return false;
    const folders = vscode.workspace.workspaceFolders;
    if (!folders || folders.length === 0) return false;

    // Reject symlinks directly at the target path before any restore.
    if (isExistingSymlink(targetPath)) return false;

    // Resolve the real physical path of the nearest existing ancestor so parent
    // symlinks cannot escape the workspace root.
    const realTarget = resolveRealPathAllowMissing(targetPath);
    if (!realTarget) return false;

    for (const folder of folders) {
      let realFolder = path.resolve(folder.uri.fsPath);
      try {
        realFolder = fs.realpathSync.native(folder.uri.fsPath);
      } catch { /* keep resolved lexical root */ }
      if (isStrictlyInsideDir(realFolder, realTarget)) return true;
    }
    return false;
  }

  /** 30일 이상 지난 백업 정리 */
  private cleanupOldSnapshots(daysOld: number): void {
    const cutoff = Date.now() - daysOld * 86400000;
    try {
      const entries = fs.readdirSync(this.snapshotsDir);
      for (const entry of entries) {
        const entryPath = path.join(this.snapshotsDir, entry);
        const stat = fs.statSync(entryPath);
        if (stat.mtimeMs < cutoff) {
          fs.rmSync(entryPath, { recursive: true, force: true });
        }
      }
    } catch {
      // 정리 실패는 치명적이지 않음
    }
  }

  dispose(): void {
    this.watcher?.dispose();
    this.watcher = null;
    this.trackedFiles.clear();
  }
}
