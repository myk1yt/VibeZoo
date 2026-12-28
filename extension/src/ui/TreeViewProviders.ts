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

