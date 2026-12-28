// VibeZoo: Tree View Providers
// Native 상태, YOLO History, Session Resume 트리 뷰 제공
// Active Subagents → Native 상태 뷰로 전환 (§8.1C):
//   - HTTP /health 대신 nativeBinaryManager.runDoctor() (30s TTL)
//   - HTTP /tools/list_subagents 대신 nativeBinaryManager.listTools()
//   - `VibeZoo Native (stdio · 6 tools)` 표시 + 6개 vz_* 도구 및 액션
//   - 가짜 레거시 포트(9022/9023/9024/9026) 노드 완전 제거

import * as vscode from 'vscode';
import * as path from 'path';
import * as fs from 'fs';
import * as os from 'os';
import { SessionSummary, GuardGitState, NativeToolSummary, DoctorReport } from '../types';
import { NativeBinaryManager } from '../native/NativeBinaryManager';
import { getGuardGitManager } from '../safety/SelfCheck';

// ── Native Status Tree ──────────────────────────────────────

/** 네이티브 상태 트리 노드 (엔진 / 개별 도구 / Guard.git) */
export interface NativeStatusNode {
  id: string;
  name: string;
  kind: 'engine' | 'tool' | 'guard';
  status: 'idle' | 'running' | 'error';
  detail?: string;
  actions?: string[];
}

export class ActiveSubagentsProvider implements vscode.TreeDataProvider<NativeTreeItem> {
  private _onDidChangeTreeData = new vscode.EventEmitter<NativeTreeItem | undefined>();
  readonly onDidChangeTreeData = this._onDidChangeTreeData.event;

  private nodes: Map<string, NativeStatusNode> = new Map();
  private _nativeOk: boolean = false;
  private _nativeLabel: string = 'VibeZoo Native (stdio · 6 tools)';
  private _healthCheckInterval: NodeJS.Timeout | null = null;
  private nativeBinary: NativeBinaryManager | null = null;

  /** extension.ts에서 NativeBinaryManager를 주입한다 */
  setNativeBinaryManager(mgr: NativeBinaryManager): void {
    this.nativeBinary = mgr;
  }

  /** Native 상태를 주기적으로 갱신 (30초 간격, TTL 캐시) */
  startHealthCheck(): void {
    this.stopHealthCheck();
    this._healthCheckInterval = setInterval(() => {
      void this.refreshNativeStatus();
    }, 30000);
    // 즉시 첫 갱신
    void this.refreshNativeStatus();
  }

  stopHealthCheck(): void {
    if (this._healthCheckInterval) {
      clearInterval(this._healthCheckInterval);
      this._healthCheckInterval = null;
    }
  }

  /** runDoctor() + listTools() 기반으로 엔진/도구 노드를 갱신 */
  private async refreshNativeStatus(): Promise<void> {
    if (!this.nativeBinary) return;
    try {
      const [doctor, tools] = await Promise.all([
        this.nativeBinary.runDoctor(),
        this.nativeBinary.listTools(),
      ]);
      this.applyDoctorReport(doctor, tools);
      this._onDidChangeTreeData.fire(undefined);
    } catch {
      // 바이너리 미설치 등 — 무시 (노드는 이전 상태 유지)
    }
  }

  private applyDoctorReport(doctor: DoctorReport | null, tools: { tools?: NativeToolSummary[]; tool_count?: number } | null): void {
    const toolCount = doctor?.tool_count ?? tools?.tool_count ?? tools?.tools?.length ?? 0;
    this._nativeOk = !!doctor && doctor.overall !== 'critical';
    this._nativeLabel = `VibeZoo Native (stdio · ${toolCount || '?'} tools)`;

    this.nodes.set('_native', {
      id: '_native',
      name: this._nativeLabel,
      kind: 'engine',
      status: this._nativeOk ? 'running' : 'error',
      detail: doctor
        ? `overall: ${doctor.overall}`
        : 'vibezoo binary not found — run "VibeZoo: Install Native Binary"',
    });

    // 개별 vz_* 도구 노드 (listTools 기반)
    const toolList: NativeToolSummary[] = tools?.tools ?? [];
    const seen = new Set<string>();
    for (const t of toolList) {
      seen.add(t.name);
      this.nodes.set(`tool_${t.name}`, {
        id: `tool_${t.name}`,
        name: t.name,
        kind: 'tool',
        status: 'idle',
        detail: t.summary,
        actions: Array.isArray(t.actions) ? t.actions : [],
      });
    }
    // listTools에 없어진 도구 노드 정리
    for (const key of Array.from(this.nodes.keys())) {
      if (key.startsWith('tool_') && !seen.has(key.slice(5))) {
        this.nodes.delete(key);
      }
    }
  }

  /** Guard.git 상태 업데이트 */
  setGuardGitStatus(state: GuardGitState): void {
    const nodeId = '_guard_git';
    // 항상 노드 표시 (inactive여도 유지)
    const guardManager = getGuardGitManager();
    const pathCount = guardManager?.getProtectedPathCount() ?? 1;
    this.nodes.set(nodeId, {
      id: nodeId,
      name: 'Guard.git',
      kind: 'guard',
      status: state === 'active' ? 'running' : state === 'warning' ? 'error' : 'idle',
      detail: state === 'active' ? `.git Protected (${pathCount} roots)`
        : state === 'warning' ? '⚠️ .git Compromised'
        : state === 'error' ? 'Error'
        : 'Off — Click to enable',
    });
    this._onDidChangeTreeData.fire(undefined);
  }

  getTreeItem(element: NativeTreeItem): vscode.TreeItem {
    return element;
  }

  getChildren(_element?: NativeTreeItem): Thenable<NativeTreeItem[]> {
    const nodes = Array.from(this.nodes.values());
    if (nodes.length === 0) {
      const placeholder = new vscode.TreeItem(vscode.l10n.t('Waiting for VibeZoo...'), vscode.TreeItemCollapsibleState.None);
      placeholder.description = vscode.l10n.t('Native binary status will be displayed here');
      placeholder.iconPath = new vscode.ThemeIcon('sync~spin');
      placeholder.tooltip = vscode.l10n.t('VibeZoo Native status and the 6 vz_* tools will be shown here.');
      return Promise.resolve([placeholder as any]);
    }
    const items = nodes.map((node) => new NativeTreeItem(node));
    // 엔진 → Guard → 도구 이름순 정렬
    items.sort((a, b) => {
      const rank = (id: string) => (id === '_native' ? 0 : id === '_guard_git' ? 1 : 2);
      const diff = rank(a.node.id) - rank(b.node.id);
      if (diff !== 0) return diff;
      return a.node.name.localeCompare(b.node.name);
    });
    return Promise.resolve(items);
  }

  dispose(): void {
    this.stopHealthCheck();
  }
}

class NativeTreeItem extends vscode.TreeItem {
  node: NativeStatusNode;

  constructor(node: NativeStatusNode) {
    super(node.name, vscode.TreeItemCollapsibleState.None);

    this.node = node;
    this.id = node.id;
    this.description = node.detail || node.status;

    if (node.kind === 'engine') {
      const running = this.node.status === 'running';
      this.label = node.name;
      this.iconPath = new vscode.ThemeIcon(
        running ? 'check' : 'error',
        running ? new vscode.ThemeColor('testing.iconPassed') : new vscode.ThemeColor('testing.iconFailed')
      );
      const statusText = running ? 'Connected' : 'Disconnected';
      this.description = statusText;
      this.tooltip = new vscode.MarkdownString(
        `**VibeZoo Native (C++20)**\n\nTransport: stdio (zero ports)\nStatus: ${statusText}\nTools: 6 core vz_* tools\n\nClick to run foundation diagnostics.`
      );
      this.contextValue = this.node.status === 'running' ? 'connected' : 'disconnected';
      this.command = {
        command: 'vibezoo.verifyFoundation',
        title: 'Check Foundation',
      };
      return;
    }

    if (node.kind === 'guard') {
      const stateLabel = node.status === 'running' ? 'Active'
        : node.status === 'error' ? 'Warning'
        : 'Inactive';
      this.label = 'Guard.git';
      this.iconPath = new vscode.ThemeIcon(
        node.status === 'running' ? 'shield'
        : node.status === 'error' ? 'warning'
        : 'circle-slash'
      );
      this.description = node.detail;
      this.tooltip = new vscode.MarkdownString(
        `**Guard.git**\n\nStatus: ${stateLabel}\n.git directory: Protected\n\nClick to toggle Guard.git on/off.`
      );
      this.contextValue = 'guardGit';
      this.command = {
        command: 'vibezoo.toggleGuardGit',
        title: 'Toggle Guard.git',
      };
      return;
    }

    // 개별 vz_* 도구 노드
    this.label = node.name;
    this.iconPath = new vscode.ThemeIcon(
      node.status === 'running' ? 'sync~spin'
      : node.status === 'error' ? 'error'
      : 'symbol-method'
    );
    this.description = (node.actions && node.actions.length > 0)
      ? node.actions.join(', ')
      : (node.detail || '');

    const actionsLine = node.actions && node.actions.length > 0
      ? `\nActions: ${node.actions.join(', ')}`
      : '';
    const summaryLine = node.detail ? `\n\n${node.detail}` : '';
    this.tooltip = new vscode.MarkdownString(
      `**${node.name}**${summaryLine}\n${actionsLine}\n\nTransport: stdio`
    );

    this.contextValue = 'nativeTool';
    this.command = {
      command: 'vibezoo.showAgentInfo',
      title: vscode.l10n.t('Tool Info'),
      arguments: [node],
    };
  }
}

// ── YOLO History Tree ───────────────────────────────────────

export class YoloHistoryProvider implements vscode.TreeDataProvider<YoloHistoryItem> {
  private _onDidChangeTreeData = new vscode.EventEmitter<YoloHistoryItem | undefined>();
  readonly onDidChangeTreeData = this._onDidChangeTreeData.event;

  private snapshots: string[] = [];

  refresh(): void {
    this.loadFromDisk();
    this._onDidChangeTreeData.fire(undefined);
  }

  addSnapshot(name: string): void {
    this.snapshots.unshift(name);
    if (this.snapshots.length > 50) this.snapshots.pop();
    this._onDidChangeTreeData.fire(undefined);
  }

  /** ~/.zoo-code/yocto/ 디렉토리에서 실제 세션 폸더 목록을 읽어온다 */
  private loadFromDisk(): void {
    try {
      const yoctoDir = path.join(os.homedir(), '.zoo-code', 'yocto');
      if (!fs.existsSync(yoctoDir)) {
        this.snapshots = [];
        return;
      }
      const entries = fs.readdirSync(yoctoDir, { withFileTypes: true });
      const dirs = entries
        .filter((e) => e.isDirectory())
        .map((e) => e.name)
        .sort((a, b) => b.localeCompare(a)) // 최신순
        .slice(0, 50);
      this.snapshots = dirs;
    } catch {
      this.snapshots = [];
    }
  }

  getTreeItem(element: YoloHistoryItem): vscode.TreeItem {
    return element;
  }

  getChildren(_element?: YoloHistoryItem): Thenable<YoloHistoryItem[]> {
    // 항상 디스크에서 다시 읽어 최신 상태 유지
    this.loadFromDisk();

    if (this.snapshots.length === 0) {
      const placeholder = new vscode.TreeItem(vscode.l10n.t('No YOLO history'), vscode.TreeItemCollapsibleState.None);
      placeholder.description = vscode.l10n.t('Automatically recorded when working in YOLO mode');
      placeholder.iconPath = undefined;
      placeholder.label = vscode.l10n.t('$(history) No YOLO history');
      placeholder.tooltip = vscode.l10n.t('YOLO session history will be displayed here when YOLO snapshots are created.');
      return Promise.resolve([placeholder as any]);
    }
    return Promise.resolve(
      this.snapshots.map((s) => new YoloHistoryItem(s))
    );
  }
}

class YoloHistoryItem extends vscode.TreeItem {
  constructor(name: string) {
    super(name, vscode.TreeItemCollapsibleState.None);
    this.id = name;
    this.description = this.formatDescription(name);
    this.iconPath = undefined;
    this.label = `$(history) ${name}`;
    this.contextValue = 'yoloSnapshot';
    this.tooltip = vscode.l10n.t('YOLO Session: {0}\nRight-click → Run Rewind', name);
  }

  private formatDescription(name: string): string {
    // 이름에서 타임스탬프 추출하여 날짜 표시
    const match = name.match(/(\d{13})/);
    if (match) {
      const ts = parseInt(match[1], 10);
      const d = new Date(ts);
      return d.toLocaleString('ko-KR', { month: 'short', day: 'numeric', hour: '2-digit', minute: '2-digit' });
    }
    const match2 = name.match(/session[-_]?(\d+)/);
    if (match2) {
      const ts = parseInt(match2[1], 10);
      if (!isNaN(ts) && ts > 1e12) {
        const d = new Date(ts);
        return d.toLocaleString('ko-KR', { month: 'short', day: 'numeric', hour: '2-digit', minute: '2-digit' });
      }
    }
    return 'YOLO snapshot';
  }
}

// ── Session Resume Tree ──────────────────────────────────────

export class SessionResumeProvider implements vscode.TreeDataProvider<SessionResumeItem> {
  private _onDidChangeTreeData = new vscode.EventEmitter<SessionResumeItem | undefined>();
  readonly onDidChangeTreeData = this._onDidChangeTreeData.event;

  private sessions: SessionSummary[] = [];
  private refreshFn: (() => Promise<SessionSummary[]>) | null = null;

  /** SessionResume.refresh()를 외부에서 주입 */
  setRefreshFn(fn: () => Promise<SessionSummary[]>): void {
    this.refreshFn = fn;
  }

  async refresh(): Promise<void> {
    if (this.refreshFn) {
      this.sessions = await this.refreshFn();
    }
    this._onDidChangeTreeData.fire(undefined);
  }

  getTreeItem(element: SessionResumeItem): vscode.TreeItem {
    return element;
  }

  getChildren(element?: SessionResumeItem): Thenable<SessionResumeItem[]> {
    if (!element) {
      // 최상위: 세션 목록
      if (this.sessions.length === 0) {
        const placeholder = new vscode.TreeItem(vscode.l10n.t('No previous session'), vscode.TreeItemCollapsibleState.None);
        placeholder.description = vscode.l10n.t('Loading session info from local files...');
        placeholder.iconPath = undefined;
        placeholder.label = vscode.l10n.t('$(empty) No loaded session');
        placeholder.tooltip = vscode.l10n.t('Cannot load session resume from local session history.');
        return Promise.resolve([placeholder as any]);
      }
      return Promise.resolve(
        this.sessions.map((s) => new SessionResumeItem(s))
      );
    }

    // 하위: 세션 상세 정보
    const session = element.session;
    const children: SessionResumeItem[] = [];

    children.push(new SessionResumeItem(session, 'summary', vscode.l10n.t('📋 {0}', session.summary || vscode.l10n.t('No summary'))));
    children.push(new SessionResumeItem(session, 'project', vscode.l10n.t('📁 {0}', session.projectPath || vscode.l10n.t('No project path'))));
    children.push(new SessionResumeItem(session, 'mode', `⚙️ Mode: ${session.mode}`));
    children.push(new SessionResumeItem(session, 'time', `🕐 ${new Date(session.startedAt).toLocaleString('ko-KR')}`));

    if (session.keyDecisions.length > 0) {
      const decisionLabel = vscode.l10n.t('📌 Key Decisions ({0})', session.keyDecisions.length);
      const decisionItem = new SessionResumeItem(session, 'decisions', decisionLabel);
      decisionItem.collapsibleState = vscode.TreeItemCollapsibleState.Expanded;
      decisionItem.children = session.keyDecisions.map((d, i) =>
        new SessionResumeItem(session, `decision-${i}`, `  • ${d}`, vscode.TreeItemCollapsibleState.None)
      );
      children.push(decisionItem);
    }

    if (session.touchedFiles.length > 0) {
      const filesLabel = vscode.l10n.t('📄 Modified Files ({0})', session.touchedFiles.length);
      const filesItem = new SessionResumeItem(session, 'files', filesLabel);
      filesItem.collapsibleState = vscode.TreeItemCollapsibleState.Collapsed;
      filesItem.children = session.touchedFiles.map((f, i) =>
        new SessionResumeItem(session, `file-${i}`, `  ${f}`, vscode.TreeItemCollapsibleState.None)
      );
      children.push(filesItem);
    }

    if (session.pendingTasks.length > 0) {
      const tasksLabel = vscode.l10n.t('⏳ Pending Tasks ({0})', session.pendingTasks.length);
      const tasksItem = new SessionResumeItem(session, 'tasks', tasksLabel);
      tasksItem.collapsibleState = vscode.TreeItemCollapsibleState.Collapsed;
      tasksItem.children = session.pendingTasks.map((t, i) =>
        new SessionResumeItem(session, `task-${i}`, `  ☐ ${t}`, vscode.TreeItemCollapsibleState.None)
      );
      children.push(tasksItem);
    }

    return Promise.resolve(children);
  }
}

class SessionResumeItem extends vscode.TreeItem {
  session: SessionSummary;
  children: SessionResumeItem[];

  constructor(session: SessionSummary, type?: string, labelOverride?: string, collapsibleState?: vscode.TreeItemCollapsibleState) {
    if (type && labelOverride) {
      // 하위 아이템
      super(labelOverride, collapsibleState ?? vscode.TreeItemCollapsibleState.None);
      this.session = session;
      this.children = [];
      this.id = `${session.sessionId}-${type}`;
      this.description = '';
      this.iconPath = undefined;
      this.tooltip = labelOverride;
    } else {
      // 최상위 세션 아이템
      const displayName = session.summary
        ? session.summary.substring(0, 60) + (session.summary.length > 60 ? '…' : '')
        : session.sessionId;
      super(displayName, vscode.TreeItemCollapsibleState.Collapsed);
      this.session = session;
      this.children = [];
      this.id = session.sessionId;
      this.description = `${session.mode || '?'} • ${new Date(session.startedAt).toLocaleDateString('ko-KR')}`;
      this.iconPath = undefined;
      this.label = `$(calendar) ${displayName}`;
      this.tooltip = new vscode.MarkdownString(
        vscode.l10n.t('**Session Summary**\n\n{0}\n\n**Project**: {1}\n**Mode**: {2}\n**Started**: {3}{4}{5}{6}', session.summary || vscode.l10n.t('No summary'), session.projectPath || 'N/A', session.mode, new Date(session.startedAt).toLocaleString(), session.keyDecisions.length ? vscode.l10n.t('\n**Key Decisions**: {0}', session.keyDecisions.length) : '', session.touchedFiles.length ? vscode.l10n.t('\n**Modified Files**: {0}', session.touchedFiles.length) : '', session.pendingTasks.length ? vscode.l10n.t('\n**Pending Tasks**: {0}', session.pendingTasks.length) : '')
      );
      this.contextValue = 'session';
    }
  }
}
