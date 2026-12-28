// VibeZoo: VS Code Extension — 통합 진입점
// Zoo Code 소스 코드를 전혀 수정하지 않는 독립 동반자 확장.
// Native C++20 단일 바이너리(vibezoo.exe) 기준으로 재구성 (§8.3):
//   - eager activate() < 25ms: StatusBar + NativeBinaryManager(동기 서브프로세스 0) + 명령/트리 등록
//   - deferred 1500ms: ensureInstalledAndConfigured, Guard.git, VisualVibePanels, ErrorCollection

import * as vscode from 'vscode';
import * as fs from 'fs';
import * as path from 'path';
import * as os from 'os';
import { StatusBarManager } from './ui/StatusBarManager';
import { ActiveSubagentsProvider, YoloHistoryProvider, SessionResumeProvider } from './ui/TreeViewProviders';
import { registerBuildTaskProvider } from './flow/BuildTaskProvider';
import { activateProjectDetector } from './flow/ProjectDetector';
import { ProjectTreeScanner } from './flow/ProjectTreeScanner';
import { YoctoManager } from './safety/YoctoManager';
import { ConfigService } from './config/ConfigService';
import { GuardGitManager } from './safety/GuardGitManager';
import { setGuardGitManager, setReinstallBinaryFn, SelfChecker } from './safety/SelfCheck';
import { GitStashManager } from './safety/GitStashManager';
import { ContextIndicator, ExplainLessSuggestor, SessionResume, EmotionalDetector } from './context/ContextIntelligence';
import { NativeBinaryManager } from './native/NativeBinaryManager';
import { VisualVibePanels } from './visual/VisualVibePanels';
import { activateErrorCollection, markErrorsAsSeen, resetErrorRegistry } from './flow/ErrorCollection';
import { McpConfigService } from './mcp/McpConfigService';
import { ensureWorkspaceTemplates } from './platform/TemplateStore';
import { showFirstRunNotice } from './ui/FirstRunNotice';

// ── 중복 활성화 방지 ───────────────────────────────────────
const _activeExtensions = new Set<string>();

let statusBar: StatusBarManager;
let yocto: YoctoManager | undefined;
let gitStash: GitStashManager | undefined;
let yoloSafetyInitialized = false;
let guardGit: GuardGitManager | undefined;
let treeScanner: ProjectTreeScanner;
let contextIndicator: ContextIndicator;
let explainLess: ExplainLessSuggestor;
let sessionResume: SessionResume;
let emotionalDetector: EmotionalDetector;
let nativeBinaryManager: NativeBinaryManager;
let visualPanels: VisualVibePanels;

// ── Activate ─────────────────────────────────────────────────

export async function activate(context: vscode.ExtensionContext): Promise<void> {
  // ── 중복 활성화 방지 ─────────────────────────────────────
  const extId = context.extension.id; // "local.vibezoo" 등
  if (_activeExtensions.has(extId)) {
    console.warn(`[VibeZoo] 중복 activate 감지 (${extId}) — 무시합니다.`);
    return;
  }
  _activeExtensions.add(extId);

  const version: string = context.extension?.packageJSON?.version ?? '0.17.0';
  console.log(`[VibeZoo] 🚀 활성화 시작... (v${version})`);

  // ── Eager (<25ms synchronous budget) ─────────────────────
  ensureDirectories();
  ensureTemplates(context.extensionPath);

  statusBar = new StatusBarManager();
  // VibeZoo는 항상 active (네이티브 바이너리 상태와 무관)
  statusBar.setActive(true);

  // NativeBinaryManager — 생성만 하고 동기 서브프로세스는 실행하지 않음
  nativeBinaryManager = new NativeBinaryManager(context);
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

  // ── Wave 2: YOLO Safety Net (lazy onWillSaveTextDocument 프록시) ──
  const yoloEnabled = vscode.workspace.getConfiguration('vibezoo').get('yolo.enabled', true);
  const ensureYoloSafetyNet = (): void => {
    if (!yoloEnabled || yoloSafetyInitialized) return;
    yoloSafetyInitialized = true;
    yocto = new YoctoManager();
    yocto.activate(context);
    gitStash = new GitStashManager();
  };
  context.subscriptions.push(
    vscode.workspace.onWillSaveTextDocument(() => { ensureYoloSafetyNet(); })
  );

  // ── Wave 3: Context Intelligence ─────────────────────────
  contextIndicator = new ContextIndicator();
  explainLess = new ExplainLessSuggestor();
  sessionResume = new SessionResume();
  emotionalDetector = new EmotionalDetector();

  // ── TreeView Providers ──────────────────────────────────
  const subagentsProvider = new ActiveSubagentsProvider();
  subagentsProvider.setNativeBinaryManager(nativeBinaryManager);
  const yoloHistoryProvider = new YoloHistoryProvider();
  const sessionResumeProvider = new SessionResumeProvider();

  // SessionResumeProvider에 SessionResume.refresh() 연결
  sessionResumeProvider.setRefreshFn(() => sessionResume.refresh());

  context.subscriptions.push(
    vscode.window.registerTreeDataProvider('vibezoo.activeSubagents', subagentsProvider)
  );
  context.subscriptions.push(
    vscode.window.registerTreeDataProvider('vibezoo.yoloHistory', yoloHistoryProvider)
  );
  context.subscriptions.push(
    vscode.window.registerTreeDataProvider('vibezoo.sessionResume', sessionResumeProvider)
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
          lines.push(vscode.l10n.t('   Run "VibeZoo: Install Native Binary" to install vibezoo.exe'));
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
      const ok = await nativeBinaryManager.ensureInstalledAndConfigured();
      if (ok) {
        vscode.window.showInformationMessage(vscode.l10n.t('✅ VibeZoo: Native binary installed & configured (stdio · 6 tools).'));
        statusBar.setLastError(undefined);
        subagentsProvider.startHealthCheck();
      } else {
        vscode.window.showErrorMessage(vscode.l10n.t('❌ VibeZoo: Native install failed. Check that vibezoo.exe is available.'));
      }
    })
  );

  // Instant Rewind (선택적 sessionName 인자 — YOLO History TreeItem에서 전달)
  context.subscriptions.push(
    vscode.commands.registerCommand('vibezoo.instantRewind', async (sessionName?: string) => {
      ensureYoloSafetyNet();
      if (!yocto) {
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

  // Toggle YOLO Mode
  context.subscriptions.push(
    vscode.commands.registerCommand('vibezoo.toggleYolo', async () => {
      ensureYoloSafetyNet();
      if (!gitStash) {
        vscode.window.showWarningMessage(vscode.l10n.t('VibeZoo: YOLO safety net is disabled.'));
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

      const items: vscode.QuickPickItem[] = [
        {
          label: '$(circle-slash) Never (기본값)',
          description: '에러 대시보드 webview를 자동으로 열지 않음 (Status Bar만 표기)',
          picked: currentAutoOpen === 'never'
        },
        {
          label: '$(flame) On New Critical Error',
          description: '새로운 Critical 에러 발생 시에만 대시보드 webview 자동 열기',
          picked: currentAutoOpen === 'onCritical'
        },
        {
          label: '$(pinned) Always',
          description: 'Critical 에러 존재 시 창을 켤 때마다 항상 대시보드 webview 자동 열기',
          picked: currentAutoOpen === 'always'
        },
        {
          label: currentNotify ? '$(bell-dot) Critical 에러 알림 팝업: 활성화됨' : '$(bell-slash) Critical 에러 알림 팝업: 비활성화됨',
          description: currentNotify ? '클릭 시 Critical 에러 감지 팝업을 비활성화합니다' : '클릭 시 Critical 에러 감지 팝업을 활성화합니다'
        }
      ];

      const selected = await vscode.window.showQuickPick(items, {
        placeHolder: 'VibeZoo Error Dashboard 자동 열기 동작 선택'
      });

      if (!selected) return;

      if (selected.label.includes('Never')) {
        await config.update('errorCollection.autoOpenDashboard', 'never', vscode.ConfigurationTarget.Global);
        vscode.window.showInformationMessage('✅ VibeZoo: Error Dashboard 자동 열기가 비활성화되었습니다 (Never).');
      } else if (selected.label.includes('On New Critical Error')) {
        await config.update('errorCollection.autoOpenDashboard', 'onCritical', vscode.ConfigurationTarget.Global);
        vscode.window.showInformationMessage('✅ VibeZoo: 새로운 Critical 에러 발생 시에만 Error Dashboard가 자동으로 열립니다.');
      } else if (selected.label.includes('Always')) {
        await config.update('errorCollection.autoOpenDashboard', 'always', vscode.ConfigurationTarget.Global);
        vscode.window.showInformationMessage('✅ VibeZoo: Critical 에러 존재 시 항상 Error Dashboard가 자동으로 열립니다.');
      } else if (selected.label.includes('Critical 에러 알림 팝업')) {
        await config.update('errorCollection.notifyOnCritical', !currentNotify, vscode.ConfigurationTarget.Global);
        vscode.window.showInformationMessage(`✅ VibeZoo: Critical 에러 알림 팝업이 ${!currentNotify ? '활성화' : '비활성화'}되었습니다.`);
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

  // Show Session Resume — TreeView로 대체되어 Webview를 열지 않음
  // 대신 VibeZoo 사이드바의 "Session Resume" 뷰를 포커스
  context.subscriptions.push(
    vscode.commands.registerCommand('vibezoo.showSessionResume', async () => {
      // Session Resume 데이터 새로고침 후 TreeView에 포커스
      await sessionResume.refresh();
      await sessionResumeProvider.refresh();
      vscode.commands.executeCommand('vibezoo.sessionResume.focus');
    })
  );

  // VibeZoo: Help
  context.subscriptions.push(
    vscode.commands.registerCommand('vibezoo.showHelp', async () => {
      const help = [
        `# 🚀 VibeZoo v${version}`,
        '',
        vscode.l10n.t('## Shortcuts'),
        vscode.l10n.t('| Key | Function |'),
        '|:---|:---|',
        vscode.l10n.t('| **Ctrl+Shift+Z** | Instant Rewind |'),
        vscode.l10n.t('| **Ctrl+Shift+R** | Session Resume |'),
        '| **Ctrl+Shift+B** | Open Whiteboard |',
        '',
        vscode.l10n.t('## Commands (`Ctrl+Shift+P`)'),
        vscode.l10n.t('| Command | Function |'),
        '|:---|:---|',
        vscode.l10n.t('| `VibeZoo: Install Native Binary` | Install/upgrade vibezoo.exe |'),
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
        '- 🛡️ Guard.git (.git directory ACL protection)',
        vscode.l10n.t('- 🐞 Error Collection (registry.json polling)'),
      ].join('\n');
      const doc = await vscode.workspace.openTextDocument({ content: help, language: 'markdown' });
      await vscode.window.showTextDocument(doc, { preview: false });
    })
  );

  // ── Guard.git 명령어 등록 ──────────────────────────────
  context.subscriptions.push(
    vscode.commands.registerCommand('vibezoo.toggleGuardGit', async () => {
      if (!guardGit) {
        vscode.window.showWarningMessage(vscode.l10n.t('VibeZoo: Guard.git is not initialized.'));
        return;
      }
      if (guardGit.isEnabled()) {
        const result = await guardGit.disable();
        if (result.success) {
          vscode.window.showInformationMessage(vscode.l10n.t('🛡️ Guard.git: Protection disabled.'));
        } else {
          vscode.window.showErrorMessage(vscode.l10n.t('Guard.git disable failed: {0}', result.error || 'Unknown error'));
        }
      } else {
        const result = await guardGit.enable();
        if (result.success) {
          vscode.window.showInformationMessage(vscode.l10n.t('🛡️ Guard.git: .git directory is now protected.'));
        } else {
          vscode.window.showErrorMessage(vscode.l10n.t('Guard.git enable failed: {0}', result.error || 'Unknown error'));
        }
      }
    })
  );

  // ── Deferred 1500ms (§8.3): 무거운 초기화 ────────────────
  setTimeout(() => {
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
        subagentsProvider.startHealthCheck();
      } catch (err: any) {
        console.warn('[VibeZoo] Native 상태 갱신 시작 실패 (비치명적):', err?.message);
      }

      // 4) YOLO 세이프티 넷 + 히스토리 로드
      try {
        ensureYoloSafetyNet();
        if (yocto) {
          const sessions = yocto.listSessions();
          for (const s of sessions) {
            yoloHistoryProvider.addSnapshot(s);
          }
        }
      } catch (err: any) {
        console.warn('[VibeZoo] YOLO 초기화 실패 (비치명적):', err?.message);
      }

      // 5) ProjectTreeScanner 백그라운드 초기화
      try {
        await treeScanner.initialize(context);
      } catch (err: any) {
        console.warn('[VibeZoo] TreeScanner 초기화 실패 (비치명적):', err?.message);
      }

      // 6) Guard.git 활성화 (설정된 경우)
      try {
        if (ConfigService.getGuardEnabled()) {
          guardGit = new GuardGitManager();
          guardGit.bindStatusBar(statusBar);
          setGuardGitManager(guardGit);

          // TreeView에 Guard 노드 등록 (activate 성공 여부와 무관)
          guardGit.onChange((summary) => {
            subagentsProvider.setGuardGitStatus(summary.overall);
          });

          await guardGit.activate(context, yocto ?? null);

          if (ConfigService.getGuardAutoEnable()) {
            const result = await guardGit.enable();
            if (!result.success) {
              console.warn('[Guard.git] 자동 활성화 실패:', result.error);
              vscode.window.showWarningMessage(
                vscode.l10n.t('Guard.git auto-activation failed: {0}', result.error || 'Unknown error')
              );
            }
          }
          // enable()이 과거 예외로 'error'를 남겼어도 ACL 실측으로 회복
          await guardGit.reconcileErrors();
        }
      } catch (err: any) {
        console.warn('[VibeZoo] Guard.git 활성화 실패 (비치명적):', err);
      }

      // 7) VisualVibePanels 파일 감시 시작
      try {
        visualPanels.activate();
      } catch (err: any) {
        console.warn('[VibeZoo] VisualVibePanels 활성화 실패 (비치명적):', err?.message);
      }

      // 8) Error Collection 시작
      try {
        activateErrorCollection(context, statusBar);
      } catch (err: any) {
        console.warn('[VibeZoo] ErrorCollection 활성화 실패 (비치명적):', err?.message);
      }

      // 9) Session 자동 복원
      try {
        if (vscode.workspace.getConfiguration('vibezoo').get('session.autoResume', true)) {
          await sessionResume.refresh();
          await sessionResumeProvider.refresh();
        }
      } catch (err: any) {
        console.warn('[VibeZoo] Session 자동 복원 실패 (비치명적):', err?.message);
      }

      // 10) 활성화 완료 후 SelfCheck 백그라운드 실행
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

  console.log('[VibeZoo] ✅ 활성화 완료');
}

// ── Deactivate ───────────────────────────────────────────────

export function deactivate(): void {
  console.log('[VibeZoo] 비활성화');

  treeScanner?.dispose();
  yocto?.dispose();
  // Guard.git ACL 원복
  guardGit?.disable().catch(err =>
    console.warn('[Guard.git] deactivate 원복 실패:', err)
  );
  sessionResume?.dispose();
  visualPanels?.dispose();
  statusBar?.dispose();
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
