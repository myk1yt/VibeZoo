// VibeZoo: VS Code Extension — 통합 진입점
// Zoo Code 소스 코드를 전혀 수정하지 않는 독립 동반자 확장.
// Native C++20 단일 바이너리(vibezoo.exe) 기준으로 재구성 (§8.3):
//   - eager activate() < 25ms: StatusBar + NativeBinaryManager(동기 서브프로세스 0) + 명령/트리 등록
//     + YOLO 안전망(onWillSaveTextDocument 리스너) 동기 등록
//   - deferred 1500ms: ensureInstalledAndConfigured, VisualVibePanels, ErrorCollection

import * as vscode from 'vscode';
import * as fs from 'fs';
import * as path from 'path';
import * as os from 'os';
import { StatusBarManager } from './ui/StatusBarManager';
import { ActiveSubagentsProvider } from './ui/TreeViewProviders';
import { registerBuildTaskProvider } from './flow/BuildTaskProvider';
import { activateProjectDetector } from './flow/ProjectDetector';
import { ProjectTreeScanner } from './flow/ProjectTreeScanner';
import { YoctoManager } from './safety/YoctoManager';
import { ConfigService } from './config/ConfigService';
import { setReinstallBinaryFn, SelfChecker } from './safety/SelfCheck';
import { GitStashManager } from './safety/GitStashManager';
import { NativeBinaryManager } from './native/NativeBinaryManager';
import { VisualVibePanels } from './visual/VisualVibePanels';
import { activateErrorCollection, markErrorsAsSeen, resetErrorRegistry } from './flow/ErrorCollection';
import { McpConfigService, setMcpBinaryPathResolver, setMcpUiLanguage } from './mcp/McpConfigService';
import { ensureWorkspaceTemplates } from './platform/TemplateStore';
import { showFirstRunNotice } from './ui/FirstRunNotice';
import { nativeBinaryName } from './shared/nativeBinary';

// ── 중복 활성화 방지 ───────────────────────────────────────
const _activeExtensions = new Set<string>();

let statusBar: StatusBarManager;
let yocto: YoctoManager | undefined;
let gitStash: GitStashManager | undefined;
let treeScanner: ProjectTreeScanner;
let nativeBinaryManager: NativeBinaryManager;
let visualPanels: VisualVibePanels;
let subagentsProvider: ActiveSubagentsProvider | undefined;
let deferredTimer: NodeJS.Timeout | undefined;
let activeExtensionId: string | undefined;

/** yolo.enabled 설정을 동적으로 조회한다 */
function isYoloEnabled(): boolean {
  return vscode.workspace.getConfiguration('vibezoo').get<boolean>('yolo.enabled', true) !== false;
}

// ── Activate ─────────────────────────────────────────────────

export async function activate(context: vscode.ExtensionContext): Promise<void> {
  // VS Code UI 언어를 바이너리 실행 환경에 전달 (doctor/list-tools/MCP 엔트리 공통)
  setMcpUiLanguage(vscode.env.language);

  // ── 중복 활성화 방지 ─────────────────────────────────────
  const extId = context.extension.id; // "local.vibezoo" 등
  if (_activeExtensions.has(extId)) {
    console.warn(`[VibeZoo] 중복 activate 감지 (${extId}) — 무시합니다.`);
    return;
  }
  _activeExtensions.add(extId);
  activeExtensionId = extId;

  const version: string = context.extension?.packageJSON?.version ?? 'unknown';
  console.log(`[VibeZoo] 🚀 활성화 시작... (v${version})`);

  // ── Eager (<25ms synchronous budget) ─────────────────────
  ensureDirectories();
  ensureTemplates(context.extensionPath);

  statusBar = new StatusBarManager(context.extension?.packageJSON);
  // VibeZoo는 항상 active (네이티브 바이너리 상태와 무관)
  statusBar.setActive(true);

  // NativeBinaryManager — 생성만 하고 동기 서브프로세스는 실행하지 않음
  nativeBinaryManager = new NativeBinaryManager(context);
  // MCP 엔트리 command는 실제 해석된 바이너리 경로를 사용한다 (FIX-070)
  setMcpBinaryPathResolver(() => nativeBinaryManager.getBinaryPath());
  setReinstallBinaryFn(async () => {
    console.log('[VibeZoo] SelfCheck → 네이티브 바이너리 재설치 요청');
    return nativeBinaryManager.ensureInstalledAndConfigured();
  });

  // ── Wave 1: Flow Keepers ─────────────────────────────────
  registerBuildTaskProvider(context);
  activateProjectDetector(context, (mode, reason) => {
    statusBar.suggestMode(mode, reason);
  });

  treeScanner = new ProjectTreeScanner();

  // ── Wave 2: YOLO Safety Net — 리스너를 activate() 시점에 동기 등록 (FIX-019) ──
  // 실제 백업 I/O는 onWillSaveTextDocument의 e.waitUntil에서 비동기로 처리된다.
  yocto = new YoctoManager();
  yocto.activate(context);
  gitStash = new GitStashManager();

  // ── TreeView Providers ──────────────────────────────────
  subagentsProvider = new ActiveSubagentsProvider();
  subagentsProvider.setNativeBinaryManager(nativeBinaryManager);
  context.subscriptions.push(
    vscode.window.registerTreeDataProvider('vibezoo.activeSubagents', subagentsProvider),
    // 30초 주기 interval 정리 (deactivate/구독 해제 시 stopHealthCheck)
    subagentsProvider
  );

  // ── Wave 5: Visual Vibe (생성만 — activate는 deferred) ────
  visualPanels = new VisualVibePanels();

  // ── Commands ─────────────────────────────────────────────

  // A. vibezoo.selfCheck — SelfChecker.runAll() 자가진단
  context.subscriptions.push(
    vscode.commands.registerCommand('vibezoo.selfCheck', async () => {
      const selfChecker = new SelfChecker(version, nativeBinaryManager);
      const report = await selfChecker.runAll();

      // 자동 복구 가능한 실패 항목 복구 시도
      for (const check of report.checks) {
        if (check.status === 'failed' && check.autoRecoverable) {
          selfChecker.autoRecover(check).then((recovered) => {
            if (recovered) {
              console.log(`[VibeZoo] ✅ SelfCheck 자동 복구 성공: ${check.name}`);
              vscode.window.showInformationMessage(
                vscode.l10n.t('✅ VibeZoo: Self-check auto-recovery succeeded: {0}', check.name)
              );
            }
          }).catch(() => {});
        }
      }

      const doc = await vscode.workspace.openTextDocument({
        content: selfChecker.formatReport(report),
        language: 'markdown',
      });
      await vscode.window.showTextDocument(doc, { preview: true });
    })
  );

  // B. vibezoo.verifyFoundation — 네이티브 stdio 상태 진단 (B14: 포트 없음)
  context.subscriptions.push(
    vscode.commands.registerCommand('vibezoo.verifyFoundation', async () => {
      const lines = [vscode.l10n.t('# 🔍 VibeZoo Foundation Diagnostics'), ''];

      // 네이티브 바이너리 상태 (runDoctor, TTL 캐시)
      try {
        const doctor = await nativeBinaryManager.runDoctor(true);
        if (doctor) {
          const icon = doctor.overall === 'healthy' ? '✅' : doctor.overall === 'degraded' ? '⚠️' : '❌';
          lines.push(vscode.l10n.t('{0} VibeZoo Native: {1} (v{2}, {3} tools)', icon, doctor.overall, doctor.version, doctor.tool_count));
          lines.push(vscode.l10n.t('   binary: {0}', doctor.binary_path));
        } else {
          lines.push(vscode.l10n.t('❌ VibeZoo Native: binary not found'));
          lines.push(vscode.l10n.t('   Run "VibeZoo: Install Native Binary" to install vibezoo.exe').replace('vibezoo.exe', nativeBinaryName()));
        }
      } catch (err: any) {
        lines.push(vscode.l10n.t('❌ VibeZoo Native: doctor failed — {0}', err.message));
      }

      // 6 vz_* 도구 목록
      try {
        const tools = await nativeBinaryManager.listTools(true);
        if (tools && Array.isArray(tools.tools)) {
          lines.push('', vscode.l10n.t('## Core Tools ({0})', tools.tools.length));
          for (const t of tools.tools) {
            const actions = Array.isArray(t.actions) ? t.actions.join(', ') : '';
            lines.push(`- **${t.name}** — ${actions}`);
          }
        }
      } catch { /* 비치명적 */ }

      lines.push(vscode.l10n.t('✅ VibeZoo Extension: Active'));

      const yoctoDir = path.join(os.homedir(), '.zoo-code', 'yocto');
      lines.push(fs.existsSync(yoctoDir) ? vscode.l10n.t('✅ yocto directory: Exists') : vscode.l10n.t('⚠️ yocto directory: Missing'));

      const folders = vscode.workspace.workspaceFolders;
      if (folders?.[0]) {
        const zooDir = path.join(folders[0].uri.fsPath, '.zoo');
        lines.push(fs.existsSync(zooDir) ? vscode.l10n.t('✅ .zoo/ directory: Exists') : vscode.l10n.t('⚠️ .zoo/ directory: Missing'));
      }

      lines.push('', vscode.l10n.t('## Settings'));
      const config = vscode.workspace.getConfiguration('vibezoo');
      lines.push(`- Binary path: ${config.get('binary.path') || '(auto)'}`);
      lines.push(`- YOLO: ${config.get('yolo.enabled') ? 'ON' : 'OFF'}`);
      lines.push(`- Silent Build: ${config.get('build.silentMode') ? 'ON' : 'OFF'}`);
      lines.push(`- Whiteboard: ${config.get('visual.whiteboardEnabled') ? 'ON' : 'OFF'}`);
      lines.push(`- UI Preview: ${config.get('visual.uiPreviewEnabled') ? 'ON' : 'OFF'}`);

      const doc = await vscode.workspace.openTextDocument({
        content: lines.join('\n'),
        language: 'markdown',
      });
      await vscode.window.showTextDocument(doc, { preview: true });
    })
  );

  // C. vibezoo.installNative — 네이티브 바이너리 설치/업그레이드
  context.subscriptions.push(
    vscode.commands.registerCommand('vibezoo.installNative', async () => {
      statusBar.showProgress(vscode.l10n.t('Installing VibeZoo native binary...'));
      let ok = false;
      try {
        ok = await nativeBinaryManager.ensureInstalledAndConfigured();
      } catch (err: any) {
        console.warn('[VibeZoo] 네이티브 설치 예외:', err?.message);
      }
      if (ok) {
        vscode.window.showInformationMessage(vscode.l10n.t('✅ VibeZoo: Native binary installed & configured (stdio · 6 tools).'));
        statusBar.setLastError(undefined);
        subagentsProvider?.startHealthCheck();
      } else {
        const failure = vscode.l10n.t('❌ VibeZoo: Native install failed. Check that vibezoo.exe is available.').replace('vibezoo.exe', nativeBinaryName());
        vscode.window.showErrorMessage(failure);
        // 스피너 해제 + 마지막 에러 표시 (_refreshDisplay 갱신)
        statusBar.setLastError(failure);
      }
    })
  );

  // Instant Rewind (선택적 sessionName 인자 — YOLO History TreeItem에서 전달)
  context.subscriptions.push(
    vscode.commands.registerCommand('vibezoo.instantRewind', async (sessionName?: string) => {
      if (!isYoloEnabled() || !yocto) {
        vscode.window.showWarningMessage(vscode.l10n.t('VibeZoo: YOLO safety net is disabled.'));
        return;
      }
      try {
        const result = await yocto.instantRewind(sessionName);
        vscode.window.showInformationMessage(
          vscode.l10n.t('YOLO Rewind complete: {0}/{1} files restored ({2}ms)', result.restoredFiles, result.totalFiles, result.durationMs)
        );
      } catch (err: any) {
        vscode.window.showErrorMessage(vscode.l10n.t('Rewind failed: {0}', err.message));
      }
    })
  );

  // Toggle YOLO Mode — 실제 ON/OFF 토글 (FIX-073)
  context.subscriptions.push(
    vscode.commands.registerCommand('vibezoo.toggleYolo', async () => {
      if (!isYoloEnabled()) {
        vscode.window.showWarningMessage(vscode.l10n.t('VibeZoo: YOLO safety net is disabled.'));
        return;
      }
      if (!gitStash) return;

      if (gitStash.isInYoloMode()) {
        const keepLabel = vscode.l10n.t('Keep changes');
        const restoreLabel = vscode.l10n.t('Restore stash');
        const choice = await vscode.window.showWarningMessage(
          vscode.l10n.t('VibeZoo: Exit YOLO mode? Choose how to handle changes made during YOLO.'),
          { modal: true },
          keepLabel,
          restoreLabel
        );
        if (choice !== keepLabel && choice !== restoreLabel) {
          return; // 취소 — YOLO 모드 유지
        }
        await gitStash.exitYolo(choice === keepLabel);
        statusBar.setYoloStatus(false);
        return;
      }

      const entered = await gitStash.enterYolo();
      if (entered) {
        statusBar.setYoloStatus(true);
      }
    })
  );

  // Scan Project Tree
  context.subscriptions.push(
    vscode.commands.registerCommand('vibezoo.scanProject', async () => {
      await treeScanner.rescan();
      const tree = treeScanner.getTreeForPrompt();
      const doc = await vscode.workspace.openTextDocument({
        content: tree,
        language: 'markdown',
      });
      await vscode.window.showTextDocument(doc, { preview: true });
    })
  );

  // Open Whiteboard
  context.subscriptions.push(
    vscode.commands.registerCommand('vibezoo.openWhiteboard', () => {
      visualPanels.openWhiteboard();
    })
  );

  // Open UI Preview
  context.subscriptions.push(
    vscode.commands.registerCommand('vibezoo.openUIPreview', () => {
      visualPanels.openUIPreview();
    })
  );

  // Open Dashboard
  context.subscriptions.push(
    vscode.commands.registerCommand('vibezoo.openDashboard', () => {
      visualPanels.openDiagram('Orchestra Dashboard');
    })
  );

  // Open Drop Zone
  context.subscriptions.push(
    vscode.commands.registerCommand('vibezoo.openDropzone', () => {
      visualPanels.openDropzone();
    })
  );

  // Open Error Dashboard (P3)
  context.subscriptions.push(
    vscode.commands.registerCommand('vibezoo.openErrorDashboard', () => {
      visualPanels.openErrorDashboard();
      markErrorsAsSeen(Date.now());
    })
  );

  // Configure Error Dashboard Auto-Open (P3)
  context.subscriptions.push(
    vscode.commands.registerCommand('vibezoo.configureErrorDashboard', async () => {
      const config = vscode.workspace.getConfiguration('vibezoo');
      const currentAutoOpen = config.get<string>('errorCollection.autoOpenDashboard', 'never');
      const currentNotify = config.get<boolean>('errorCollection.notifyOnCritical', true);

      // labels are localized, so selection is matched by `key`, never by label text
      type DashboardItem = vscode.QuickPickItem & { key: 'never' | 'onCritical' | 'always' | 'notifyToggle' };
      const items: DashboardItem[] = [
        {
          key: 'never',
          label: vscode.l10n.t('$(circle-slash) Never (Default)'),
          description: vscode.l10n.t('Do not auto-open the error dashboard webview (Status Bar only)'),
          picked: currentAutoOpen === 'never'
        },
        {
          key: 'onCritical',
          label: vscode.l10n.t('$(flame) On New Critical Error'),
          description: vscode.l10n.t('Auto-open the dashboard webview only when a new critical error occurs'),
          picked: currentAutoOpen === 'onCritical'
        },
        {
          key: 'always',
          label: vscode.l10n.t('$(pinned) Always'),
          description: vscode.l10n.t('Always auto-open the dashboard webview whenever critical errors exist'),
          picked: currentAutoOpen === 'always'
        },
        {
          key: 'notifyToggle',
          label: currentNotify
            ? vscode.l10n.t('$(bell-dot) Critical Error Notification Popup: Enabled')
            : vscode.l10n.t('$(bell-slash) Critical Error Notification Popup: Disabled'),
          description: currentNotify
            ? vscode.l10n.t('Click to disable the critical error detection popup')
            : vscode.l10n.t('Click to enable the critical error detection popup')
        }
      ];

      const selected = await vscode.window.showQuickPick(items, {
        placeHolder: vscode.l10n.t('Select VibeZoo Error Dashboard auto-open behavior')
      });

      if (!selected) return;

      if (selected.key === 'never') {
        await config.update('errorCollection.autoOpenDashboard', 'never', vscode.ConfigurationTarget.Global);
        vscode.window.showInformationMessage(vscode.l10n.t('✅ VibeZoo: Error Dashboard auto-open disabled (Never).'));
      } else if (selected.key === 'onCritical') {
        await config.update('errorCollection.autoOpenDashboard', 'onCritical', vscode.ConfigurationTarget.Global);
        vscode.window.showInformationMessage(vscode.l10n.t('✅ VibeZoo: Error Dashboard will auto-open only when a new critical error occurs.'));
      } else if (selected.key === 'always') {
        await config.update('errorCollection.autoOpenDashboard', 'always', vscode.ConfigurationTarget.Global);
        vscode.window.showInformationMessage(vscode.l10n.t('✅ VibeZoo: Error Dashboard will always auto-open while critical errors exist.'));
      } else if (selected.key === 'notifyToggle') {
        await config.update('errorCollection.notifyOnCritical', !currentNotify, vscode.ConfigurationTarget.Global);
        const stateLabel = !currentNotify ? vscode.l10n.t('enabled') : vscode.l10n.t('disabled');
        vscode.window.showInformationMessage(vscode.l10n.t('✅ VibeZoo: Critical error notification popup {0}.', stateLabel));
      }
    })
  );

  // Show Agent Info (TreeView 아이템 클릭 시) — B14: 포트 필드 없음
  context.subscriptions.push(
    vscode.commands.registerCommand('vibezoo.showAgentInfo', (node: any) => {
      if (node?.name) {
        const detail = node.detail || node.currentTask || node.status || 'ready';
        vscode.window.showInformationMessage(
          vscode.l10n.t('🔍 {0}: {1}', node.name, detail)
        );
      }
    })
  );


  // VibeZoo: Help
  context.subscriptions.push(
    vscode.commands.registerCommand('vibezoo.showHelp', async () => {
      const help = [
        vscode.l10n.t('# 🚀 VibeZoo v{0}', version),
        '',
        vscode.l10n.t('## Shortcuts'),
        vscode.l10n.t('| Key | Function |'),
        '|:---|:---|',
        vscode.l10n.t('| **Ctrl+Shift+Z** | Instant Rewind |'),
        vscode.l10n.t('| **Ctrl+Shift+B** | Open Whiteboard |'),
        '',
        vscode.l10n.t('## Commands (`Ctrl+Shift+P`)'),
        vscode.l10n.t('| Command | Function |'),
        '|:---|:---|',
        vscode.l10n.t('| `VibeZoo: Install Native Binary` | Install/upgrade vibezoo.exe |').replace('vibezoo.exe', nativeBinaryName()),
        vscode.l10n.t('| `VibeZoo: Open Whiteboard` | 🎨 Collaborate with AI drawing |'),
        vscode.l10n.t('| `VibeZoo: Open UI Preview` | 🖼️ React/Vue Live Preview |'),
        vscode.l10n.t('| `VibeZoo: Instant Rewind` | ⏪ YOLO Instant Recovery |'),
        vscode.l10n.t('| `VibeZoo: Self Check` | 🔍 Native stdio diagnostics |'),
        vscode.l10n.t('| `VibeZoo: Verify Foundation` | 🔍 State Diagnostics |'),
        '',
        vscode.l10n.t('## MCP Tools (Zoo Code Chat · stdio, zero ports)'),
        vscode.l10n.t('| `vz_code_graph` | outline / references / call_graph / dependencies / impact |'),
        vscode.l10n.t('| `vz_refactor` | patch / rename_symbol (AST-safe) |'),
        vscode.l10n.t('| `vz_audit` | file / diff (secrets + complexity gate) |'),
        vscode.l10n.t('| `vz_whiteboard` | draw / read / capture |'),
        vscode.l10n.t('| `vz_inspect_file` | list_uploads / analyze (SSA vision) |'),
        vscode.l10n.t('| `vz_web` | search / fetch (SSRF-hardened) |'),
        '',
        vscode.l10n.t('## Auto Features'),
        vscode.l10n.t('- 📸 yocto Backup (Real-time save of file changes)'),
        vscode.l10n.t('- 🐞 Error Collection (registry.json polling)'),
      ].join('\n');
      const doc = await vscode.workspace.openTextDocument({ content: help, language: 'markdown' });
      await vscode.window.showTextDocument(doc, { preview: false });
    })
  );


  // ── Deferred 1500ms (§8.3): 무거운 초기화 ────────────────
  deferredTimer = setTimeout(() => {
    deferredTimer = undefined;
    void (async () => {
      // 1) 네이티브 바이너리 자동 설치/설정 (install --tools zoo-code --json)
      let installOk = false;
      try {
        installOk = await nativeBinaryManager.ensureInstalledAndConfigured();
        if (!installOk) {
          console.warn('[VibeZoo] 네이티브 자동 설치 실패 (설치 미완료)');
        }
      } catch (err: any) {
        console.warn('[VibeZoo] 네이티브 자동 설치 실패:', err?.message);
      }

      // 1b) 첫 실행 알림 — 설치 성공 시에만 ready, 실패 시 Install Native Binary 액션
      try {
        await showFirstRunNotice(context, installOk);
      } catch (err: any) {
        console.warn('[VibeZoo] 첫 실행 알림 실패 (비치명적):', err?.message);
      }

      // 2) 프로젝트 .roo/mcp.json shadowing 엔트리 정리
      try {
        const mcpService = new McpConfigService();
        mcpService.logGlobalStatus();
        const folders = vscode.workspace.workspaceFolders;
        if (folders?.[0]) {
          mcpService.cleanProjectMcp(folders[0].uri.fsPath, 'vibezoo');
        }
      } catch (err: any) {
        console.warn('[VibeZoo] 프로젝트 MCP 정리 실패 (비치명적):', err?.message);
      }

      // 3) Native 상태 트리 주기 갱신 시작
      try {
        subagentsProvider?.startHealthCheck();
      } catch (err: any) {
        console.warn('[VibeZoo] Native 상태 갱신 시작 실패 (비치명적):', err?.message);
      }

      // 4) ProjectTreeScanner 백그라운드 초기화
      try {
        await treeScanner.initialize(context);
      } catch (err: any) {
        console.warn('[VibeZoo] TreeScanner 초기화 실패 (비치명적):', err?.message);
      }

      // 5) VisualVibePanels 파일 감시 시작
      try {
        visualPanels.activate();
      } catch (err: any) {
        console.warn('[VibeZoo] VisualVibePanels 활성화 실패 (비치명적):', err?.message);
      }

      // 6) Error Collection 시작
      try {
        activateErrorCollection(context, statusBar);
      } catch (err: any) {
        console.warn('[VibeZoo] ErrorCollection 활성화 실패 (비치명적):', err?.message);
      }


      // 7) 활성화 완료 후 SelfCheck 백그라운드 실행
      try {
        const selfChecker = new SelfChecker(version, nativeBinaryManager);
        const report = await selfChecker.runAll();
        const failedCount = report.checks.filter(c => c.status === 'failed').length;
        const warnCount = report.checks.filter(c => c.status === 'warning').length;
        if (failedCount > 0 || warnCount > 0) {
          console.log(`[VibeZoo] SelfCheck 실행 완료: failed=${failedCount}, warnings=${warnCount}`);
          for (const check of report.checks) {
            if (check.autoRecoverable && check.status === 'failed') {
              selfChecker.autoRecover(check).then((recovered) => {
                if (recovered) {
                  console.log(`[VibeZoo] ✅ SelfCheck 자동 복구 성공: ${check.name}`);
                }
              }).catch(() => {});
            }
          }
        } else {
          console.log('[VibeZoo] ✅ SelfCheck: 모든 진단 통과');
        }
      } catch (err: any) {
        console.warn('[VibeZoo] SelfCheck 실행 실패 (비치명적):', err?.message);
      }
    })();
  }, 1500);

  // 1500ms 지연 타이머 정리 등록 (deactivate/구독 해제 시 clearTimeout)
  context.subscriptions.push({
    dispose: () => {
      if (deferredTimer) {
        clearTimeout(deferredTimer);
        deferredTimer = undefined;
      }
    },
  });

  console.log('[VibeZoo] ✅ 활성화 완료');
}

// ── Deactivate ───────────────────────────────────────────────

export function deactivate(): void {
  console.log('[VibeZoo] 비활성화');

  if (deferredTimer) {
    clearTimeout(deferredTimer);
    deferredTimer = undefined;
  }
  subagentsProvider?.dispose();
  subagentsProvider = undefined;
  treeScanner?.dispose();
  yocto?.dispose();
  yocto = undefined;
  gitStash = undefined;
  visualPanels?.dispose();
  statusBar?.dispose();
  if (activeExtensionId) {
    _activeExtensions.delete(activeExtensionId);
    activeExtensionId = undefined;
  }
}

// ── Helpers ─────────────────────────────────────────────────

function ensureDirectories(): void {
  const dirs = [
    path.join(os.homedir(), '.zoo-code', 'yocto'),
  ];
  for (const dir of dirs) {
    fs.mkdirSync(dir, { recursive: true });
  }

  const folders = vscode.workspace.workspaceFolders;
  if (folders?.[0]) {
    fs.mkdirSync(path.join(folders[0].uri.fsPath, '.zoo'), { recursive: true });
  }
}

function ensureTemplates(extensionPath: string): void {
  const folders = vscode.workspace.workspaceFolders;
  if (!folders?.[0]) return;
  ensureWorkspaceTemplates(folders[0].uri.fsPath, extensionPath);
}
