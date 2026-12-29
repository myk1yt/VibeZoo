// VibeZoo: Tree View Providers
// Provides the VibeZoo Native status and tool tree view.
// Active Subagents → Native 상태 뷰로 전환 (§8.1C):
//   - HTTP /health 대신 nativeBinaryManager.runDoctor() (30s TTL)
//   - HTTP /tools/list_subagents 대신 nativeBinaryManager.listTools()
//   - `VibeZoo Native (stdio · 6 tools)` 표시 + 6개 vz_* 도구 및 액션
//   - 가짜 레거시 포트(9022/9023/9024/9026) 노드 완전 제거

import * as vscode from 'vscode';
import * as path from 'path';
import * as fs from 'fs';
import * as os from 'os';
import { NativeToolSummary, DoctorReport } from '../types';
import { NativeBinaryManager } from '../native/NativeBinaryManager';

// ── Native Status Tree ──────────────────────────────────────

/** 네이티브 상태 트리 노드 (엔진 / 개별 도구) */
export interface NativeStatusNode {
  id: string;
  name: string;
  kind: 'engine' | 'tool';
  status: 'idle' | 'running' | 'error';
  detail?: string;
  actions?: string[];
}

export class ActiveSubagentsProvider implements vscode.TreeDataProvider<NativeTreeItem> {
  private _onDidChangeTreeData = new vscode.EventEmitter<NativeTreeItem | undefined>();
  readonly onDidChangeTreeData = this._onDidChangeTreeData.event;

  private nodes: Map<string, NativeStatusNode> = new Map();
  private _nativeOk: boolean = false;
  private _nativeLabel: string = vscode.l10n.t('VibeZoo Native (stdio · 6 tools)');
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
    this._nativeLabel = vscode.l10n.t('VibeZoo Native (stdio · {0} tools)', toolCount || '?');

    this.nodes.set('_native', {
      id: '_native',
      name: this._nativeLabel,
      kind: 'engine',
      status: this._nativeOk ? 'running' : 'error',
      detail: doctor
        ? `overall: ${doctor.overall}`
        : vscode.l10n.t('vibezoo binary not found — run "VibeZoo: Install Native Binary"'),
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
    // 엔진 → 도구 이름순 정렬
    items.sort((a, b) => {
      const rank = (id: string) => (id === '_native' ? 0 : 1);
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
      const statusText = running ? vscode.l10n.t('Connected') : vscode.l10n.t('Disconnected');
      this.description = statusText;
      this.tooltip = new vscode.MarkdownString(
        vscode.l10n.t('**VibeZoo Native (C++20)**\n\nTransport: stdio (zero ports)\nStatus: {0}\nTools: 6 core vz_* tools\n\nClick to run foundation diagnostics.', statusText)
      );
      this.contextValue = this.node.status === 'running' ? 'connected' : 'disconnected';
      this.command = {
        command: 'vibezoo.verifyFoundation',
        title: vscode.l10n.t('Check Foundation'),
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
      ? '\n' + vscode.l10n.t('Actions: {0}', node.actions.join(', '))
      : '';
    const summaryLine = node.detail ? `\n\n${node.detail}` : '';
    this.tooltip = new vscode.MarkdownString(
      vscode.l10n.t('**{0}**{1}\n{2}\n\nTransport: stdio', node.name, summaryLine, actionsLine)
    );

    this.contextValue = 'nativeTool';
    this.command = {
      command: 'vibezoo.showAgentInfo',
      title: vscode.l10n.t('Tool Info'),
      arguments: [node],
    };
  }
}

