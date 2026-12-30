// VibeZoo v0.17.0: SelfCheck — 시스템 자가진단 + AlarmMonitor
// Native C++20 바이너리 기준으로 재구성 (§8.1C):
//   - checkBridgeConnectivity()/checkCrowHealth() → nativeBinaryManager.runDoctor()
//   - standalone Crow Memory는 read-only stat()로만 정보 표시 (절대 실패 아님)
//   - mcp_settings.json은 6-tool stdio 엔트리 + legacy 키 0개 검증
//   - setRestartBridgeFn → setReinstallBinaryFn (바이너리 재설치)
//
// AlarmMonitor:
//   60초 슬라이딩 윈도우로 알람 횟수 추적
//   30회/분 초과 → 강제 throttle + 로그 경고

import * as vscode from 'vscode';
import * as fs from 'fs';
import * as path from 'path';
import * as os from 'os';
import { McpConfigService } from '../mcp/McpConfigService';
import { SelfCheckReport, SelfCheckItem } from '../types';
import { NativeBinaryManager } from '../native/NativeBinaryManager';
import { workspaceKey, vibezooHome } from '../shared/workspaceKey';
import { getGlobalMcpSettingsPath } from '../platform/VscodePaths';
import { nativeBinaryName } from '../shared/nativeBinary';

// ── AlarmMonitor ──────────────────────────────────────────────

export class AlarmMonitor {
  private alarmLog: { timestamp: number; message: string }[] = [];
  private readonly WINDOW_MS = 60_000; // 60초 슬라이딩 윈도우
  private readonly MAX_ALARMS = 30;     // 분당 30회
  private _throttled = false;
  private _throttleUntil = 0;

  /** 알람 등록. true 반환 = 제한 초과로 무시됨 */
  record(message: string): boolean {
    const now = Date.now();

    // throttle 상태 체크
    if (this._throttled) {
      if (now < this._throttleUntil) {
        console.warn(`[AlarmMonitor] THROTTLED: ${message}`);
        return true; // 무시됨
      }
      this._throttled = false;
    }

    // 슬라이딩 윈도우 정리
    this.alarmLog = this.alarmLog.filter(e => now - e.timestamp < this.WINDOW_MS);

    this.alarmLog.push({ timestamp: now, message });

    // 임계값 초과 체크
    if (this.alarmLog.length > this.MAX_ALARMS) {
      this._throttled = true;
      this._throttleUntil = now + 30_000; // 30초 강제 throttle
      console.error(
        `[AlarmMonitor] CRITICAL: 분당 ${this.alarmLog.length}회 알람 발생! 30초간 throttle. 마지막 메시지: ${message}`
      );
      return true; // 무시됨
    }

    return false; // 정상 등록
  }

  get throttled(): boolean {
    if (this._throttled && Date.now() >= this._throttleUntil) {
      this._throttled = false;
    }
    return this._throttled;
  }

  get recentAlarmCount(): number {
    const now = Date.now();
    this.alarmLog = this.alarmLog.filter(e => now - e.timestamp < this.WINDOW_MS);
    return this.alarmLog.length;
  }

  reset(): void {
    this.alarmLog = [];
    this._throttled = false;
    this._throttleUntil = 0;
  }
}

// ── 전역 싱글톤 인스턴스 ──────────────────────────────────────

export const alarmMonitor = new AlarmMonitor();

// ── NativeBinaryManager 싱글톤 접근자 ───────────────────────

let _nativeBinaryManager: NativeBinaryManager | null = null;

/** NativeBinaryManager 인스턴스 등록 (extension.ts에서 호출) */
export function setNativeBinaryManager(mgr: NativeBinaryManager | null): void {
  _nativeBinaryManager = mgr;
}

/** NativeBinaryManager 인스턴스 조회 */
export function getNativeBinaryManager(): NativeBinaryManager | null {
  return _nativeBinaryManager;
}

// ── 네이티브 바이너리 재설치 콜백 ───────────────────────────

let _reinstallBinaryFn: (() => Promise<boolean>) | null = null;

/**
 * 네이티브 바이너리 재설치 함수 등록 (extension.ts의 NativeBinaryManager 연결).
 * SelfChecker.autoRecover()가 Native Binary 실패 시 이 함수를 호출한다.
 */
export function setReinstallBinaryFn(fn: (() => Promise<boolean>) | null): void {
  _reinstallBinaryFn = fn;
}

/** 네이티브 바이너리 재설치 함수 조회 */
export function getReinstallBinaryFn(): (() => Promise<boolean>) | null {
  return _reinstallBinaryFn;
}

// ── SelfChecker ───────────────────────────────────────────────

export class SelfChecker {
  private version: string;
  private nativeBinary: NativeBinaryManager | null;

  constructor(version = '0.17.0', nativeBinary?: NativeBinaryManager | null) {
    this.version = version;
    this.nativeBinary = nativeBinary ?? _nativeBinaryManager;
  }

  /** 모든 진단 실행 */
  async runAll(): Promise<SelfCheckReport> {
    const checks: SelfCheckItem[] = [];

    // 병렬 실행 가능한 체크
    const results = await Promise.allSettled([
      this.checkNativeBinary(),
      this.checkCrowCompanion(),
      this.checkMcpConfig(),
      this.checkWhiteboardFiles(),
      this.checkYoctoDirectory(),
      this.checkZooCodeCompatibility(),
      this.checkNotificationHealth(),
    ]);

    for (const result of results) {
      if (result.status === 'fulfilled') {
        checks.push(result.value);
      } else {
        checks.push({
          name: 'Unknown Check',
          status: 'failed',
          message: vscode.l10n.t('Check failed with exception: {0}', String(result.reason)),
        });
      }
    }

    // 종합 상태 판정
    const failures = checks.filter(c => c.status === 'failed').length;
    const warnings = checks.filter(c => c.status === 'warning').length;
    let overall: SelfCheckReport['overall'] = 'healthy';
    if (failures > 0) overall = 'critical';
    else if (warnings > 0) overall = 'degraded';

    const report: SelfCheckReport = {
      overall,
      checks,
      timestamp: Date.now(),
      version: this.version,
    };

    console.log(`[SelfCheck] ✅ 진단 완료: overall=${overall}, checks=${checks.length}, failures=${failures}, warnings=${warnings}`);
    return report;
  }

  /** `vibezoo doctor --json` 기반 네이티브 바이너리 진단 */
  async checkNativeBinary(): Promise<SelfCheckItem> {
    const base: SelfCheckItem = {
      name: 'Native Binary',
      status: 'passed',
      message: vscode.l10n.t('vibezoo.exe OK').replace('vibezoo.exe', nativeBinaryName()),
    };

    const mgr = this.nativeBinary ?? _nativeBinaryManager;
    if (!mgr) {
      base.status = 'failed';
      base.message = vscode.l10n.t('NativeBinaryManager not initialized');
      base.autoRecoverable = true;
      return base;
    }

    try {
      const doctor = await mgr.runDoctor(true); // 캐시 강제 갱신
      if (!doctor) {
        base.status = 'failed';
        base.message = vscode.l10n.t('vibezoo.exe binary not found (install required)').replace('vibezoo.exe', nativeBinaryName());
        base.autoRecoverable = true;
        return base;
      }

      const failedChecks = (doctor.checks ?? []).filter(c => c.status === 'fail');
      if (doctor.overall === 'critical' || failedChecks.length > 0) {
        base.status = 'failed';
        base.message = vscode.l10n.t('doctor overall={0}, failed checks: {1}', doctor.overall, failedChecks.length) +
          (failedChecks[0] ? vscode.l10n.t(': {0} — {1}', failedChecks[0].id, failedChecks[0].message) : '');
        base.autoRecoverable = true;
        return base;
      }

      base.detail = `binary=${doctor.binary_path}, tools=${doctor.tool_count}, overall=${doctor.overall}`;
      if (doctor.overall === 'degraded') {
        base.status = 'warning';
        base.message = vscode.l10n.t('vibezoo.exe running (with warnings)').replace('vibezoo.exe', nativeBinaryName());
      }
      return base;
    } catch (err: any) {
      base.status = 'failed';
      base.message = vscode.l10n.t('doctor execution failed: {0}', err.message);
      base.autoRecoverable = true;
      return base;
    }
  }

  /** Standalone Crow Memory — read-only 감지 (정보 표시만, 실패 아님) */
  async checkCrowCompanion(): Promise<SelfCheckItem> {
    const base: SelfCheckItem = {
      name: 'Crow Memory Companion',
      status: 'passed',
      message: vscode.l10n.t('Standalone Crow Memory detected (managed independently by Zoo Code)'),
    };

    try {
      const crowHome = path.join(os.homedir(), '.crow-memory');
      const binName = process.platform === 'win32' ? 'crow.exe' : 'crow';
      const binPath = path.join(crowHome, 'bin', binName);
      const dbPath = path.join(crowHome, 'crow.db');

      const binExists = fs.existsSync(binPath);
      const dbExists = fs.existsSync(dbPath);

      if (!binExists) {
        base.status = 'passed';
        base.message = vscode.l10n.t('Crow Memory not installed (optional — does not affect VibeZoo)');
        base.detail = `expected: ${binPath}`;
        return base;
      }

      base.detail = `bin=${binPath} (${fs.existsSync(dbPath) ? vscode.l10n.t('crow.db exists') : vscode.l10n.t('crow.db missing')})`;
      return base;
    } catch (err: any) {
      base.status = 'warning';
      base.message = vscode.l10n.t('Error detecting Crow Memory: {0}', err.message);
      return base;
    }
  }

  /** 글로벌 mcp_settings.json — 6-tool stdio 엔트리 + legacy 키 0개 검증 */
  async checkMcpConfig(): Promise<SelfCheckItem> {
    const base: SelfCheckItem = {
      name: 'MCP Configuration',
      status: 'passed',
      message: vscode.l10n.t('Global MCP config OK (stdio · 6 tools)'),
    };

    const LEGACY_KEYS = ['url', 'type', 'headers', 'oauth', 'transport', 'global', 'autoStart', 'autoStartCommand', 'autoApprove'];

    try {
      const service = new McpConfigService();
      const config = service.readGlobalMcp();

      if (!config) {
        base.status = 'warning';
        base.message = vscode.l10n.t('Cannot read global MCP config file');
        base.autoRecoverable = true;
        return base;
      }

      if (!config.mcpServers) {
        base.status = 'failed';
        base.message = vscode.l10n.t('Global config missing mcpServers key');
        base.autoRecoverable = true;
        return base;
      }

      const vibezooConfig: any = config.mcpServers.vibezoo;
      if (!vibezooConfig) {
        base.status = 'failed';
        base.message = vscode.l10n.t('Global config missing vibezoo server definition');
        base.autoRecoverable = true;
        return base;
      }

      // stdio 엔트리 검증
      if (typeof vibezooConfig.command !== 'string' || !vibezooConfig.command) {
        base.status = 'failed';
        base.message = vscode.l10n.t('vibezoo entry missing command (stdio required)');
        base.autoRecoverable = true;
        return base;
      }

      if (!Array.isArray(vibezooConfig.args) || vibezooConfig.args.length !== 1 || vibezooConfig.args[0] !== 'serve-stdio') {
        base.status = 'failed';
        base.message = vscode.l10n.t('vibezoo entry args is not ["serve-stdio"]');
        base.autoRecoverable = true;
        return base;
      }

      // legacy 키 검증
      const legacyPresent = LEGACY_KEYS.filter(k => k in vibezooConfig);
      if (legacyPresent.length > 0) {
        base.status = 'failed';
        base.message = vscode.l10n.t('vibezoo entry contains legacy keys: {0}', legacyPresent.join(', '));
        base.autoRecoverable = true;
        return base;
      }

      // alwaysAllow 검증: 신규 기본은 읽기 전용 vz_code_graph 단일 항목.
      // 사용자가 추가 항목을 허용한 것은 실패 사유가 아니다.
      const allow: unknown = vibezooConfig.alwaysAllow;
      if (!Array.isArray(allow) || !allow.includes('vz_code_graph')) {
        base.status = 'failed';
        base.message = vscode.l10n.t('vz_code_graph missing from alwaysAllow');
        base.autoRecoverable = true;
        return base;
      }

      // 중복 서버 정의 검사 — 파싱된 JS 객체에서는 중복 키가 붕괴되므로
      // raw 텍스트에서 "vibezoo" 객체 정의가 2회 이상 나타나는지 정규식으로 검사한다.
      const serverKeys = Object.keys(config.mcpServers);
      try {
        const rawText = fs.readFileSync(getGlobalMcpSettingsPath(), 'utf-8');
        const vibezooDefs = rawText.match(/"vibezoo"\s*:\s*\{/g) || [];
        if (vibezooDefs.length > 1) {
          base.status = 'warning';
          base.message = vscode.l10n.t('vibezoo server defined more than once');
          return base;
        }
      } catch { /* 파일 없음/읽기 실패 시 중복 검사 생략 */ }

      base.detail = vscode.l10n.t('Servers: {0}', serverKeys.join(', '));
      return base;
    } catch (err: any) {
      base.status = 'failed';
      base.message = vscode.l10n.t('mcp_settings.json parse error: {0}', err.message);
      base.autoRecoverable = true;
      return base;
    }
  }

  /** 화이트보드 JSON 파일 무결성 */
  async checkWhiteboardFiles(): Promise<SelfCheckItem> {
    const base: SelfCheckItem = {
      name: 'Whiteboard Files',
      status: 'passed',
      message: vscode.l10n.t('Whiteboard files OK'),
    };

    try {
      // Workspace-scoped like VisualVibePanels (ASCII fold + realpath + ~/.vibezoo
      // default); legacy home file as fallback.
      const ws = vscode.workspace.workspaceFolders?.[0]?.uri.fsPath;
      let wbFile: string;
      if (ws) {
        wbFile = path.join(vibezooHome(), 'workspaces', workspaceKey(ws), 'whiteboard.json');
      } else {
        wbFile = path.join(os.homedir(), '.vibezoo-whiteboard.json');
      }
      if (!fs.existsSync(wbFile)) {
        base.status = 'passed';
        base.message = vscode.l10n.t('No whiteboard file (fresh state)');
        return base;
      }

      const raw = fs.readFileSync(wbFile, 'utf-8');
      JSON.parse(raw); // 유효성 검사만
      return base;
    } catch (err: any) {
      base.status = 'warning';
      base.message = vscode.l10n.t('Whiteboard JSON parse error: {0}', err.message);
      return base;
    }
  }

  /** 백업 디렉토리 권한/공간 확인 */
  async checkYoctoDirectory(): Promise<SelfCheckItem> {
    const base: SelfCheckItem = {
      name: 'Yocto Backup Directory',
      status: 'passed',
      message: vscode.l10n.t('Backup directory OK'),
    };

    try {
      const yoctoDir = path.join(os.homedir(), '.zoo-code', 'yocto');
      if (!fs.existsSync(yoctoDir)) {
        base.status = 'warning';
        base.message = vscode.l10n.t('yocto directory does not exist (needs to be created)');
        base.autoRecoverable = true;
        return base;
      }

      // 쓰기 권한 확인
      const testFile = path.join(yoctoDir, '.selfcheck-tmp');
      fs.writeFileSync(testFile, 'test', 'utf-8');
      fs.unlinkSync(testFile);

      // 디스크 공간 확인: Node 18.15+ statfsSync(bavail * bsize)로 실제 여유 공간을
      // 읽는다. Windows NTFS에서 statSync(root).size는 항상 0이므로 절대 사용하지 않는다.
      let freeBytes = 0;
      try {
        const rootDir = path.parse(yoctoDir).root;
        if (typeof fs.statfsSync === 'function') {
          const s = fs.statfsSync(rootDir);
          freeBytes = Number(s.bavail) * Number(s.bsize);
        } else {
          const st = fs.statSync(rootDir);
          freeBytes = st.size > 0 ? st.size : 1_073_741_824; // NTFS 0은 신뢰하지 않음
        }
        if (!Number.isFinite(freeBytes) || freeBytes <= 0) {
          freeBytes = 1_073_741_824; // 판정 불가 시 1GB 기본값
        }
      } catch {
        freeBytes = 1_073_741_824; // fallback
      }

      if (freeBytes < 104_857_600) { // 100MB 미만
        base.status = 'warning';
        base.message = vscode.l10n.t('Low disk space: {0}MB', (freeBytes / 1024 / 1024).toFixed(0));
        return base;
      }

      base.detail = vscode.l10n.t('Directory: {0}', yoctoDir);
      return base;
    } catch (err: any) {
      base.status = 'failed';
      base.message = vscode.l10n.t('yocto directory check failed: {0}', err.message);
      return base;
    }
  }

  /** Zoo Code 확장 호환성 확인 */
  async checkZooCodeCompatibility(): Promise<SelfCheckItem> {
    const base: SelfCheckItem = {
      name: 'Zoo Code Compatibility',
      status: 'passed',
      message: vscode.l10n.t('Zoo Code extension compatibility OK'),
    };

    try {
      const zooExt = vscode.extensions.getExtension('zoocodeorganization.zoo-code');
      if (!zooExt) {
        base.status = 'warning';
        base.message = vscode.l10n.t('Zoo Code extension not installed (optional)');
        return base;
      }

      const version = zooExt.packageJSON?.version || 'unknown';
      base.detail = vscode.l10n.t('Version: {0}', version);
      return base;
    } catch (err: any) {
      base.status = 'warning';
      base.message = vscode.l10n.t('Error checking Zoo Code: {0}', err.message);
      return base;
    }
  }

  /** 알람 카운터 헬스 체크 */
  async checkNotificationHealth(): Promise<SelfCheckItem> {
    const base: SelfCheckItem = {
      name: 'Notification Health',
      status: 'passed',
      message: vscode.l10n.t('Alarm system OK'),
    };

    try {
      const recentCount = alarmMonitor.recentAlarmCount;
      const isThrottled = alarmMonitor.throttled;

      if (isThrottled) {
        base.status = 'warning';
        base.message = vscode.l10n.t('Alarms being throttled (recent {0}/min)', recentCount);
        return base;
      }

      if (recentCount > 20) {
        base.status = 'warning';
        base.message = vscode.l10n.t('High alarm frequency: {0} recent alarms', recentCount);
        return base;
      }

      base.detail = vscode.l10n.t('Recent alarms: {0} (limit: 30/min)', recentCount);
      return base;
    } catch (err: any) {
      base.status = 'failed';
      base.message = vscode.l10n.t('Alarm system check failed: {0}', err.message);
      return base;
    }
  }

  /** 감지된 문제 자동 복구 시도 */
  async autoRecover(failure: SelfCheckItem): Promise<boolean> {
    if (!failure.autoRecoverable) return false;

    console.log(`[SelfCheck:Recovery] 자동 복구 시도: ${failure.name} — ${failure.message}`);

    try {
      switch (failure.name) {
        case 'Native Binary': {
          const reinstallFn = getReinstallBinaryFn();
          if (reinstallFn) {
            console.log('[SelfCheck:Recovery] 네이티브 바이너리 재설치 시도 (vibezoo install)');
            return await reinstallFn();
          }
          return false;
        }

        case 'MCP Configuration': {
          return await this.autoConfigureMCP();
        }

        case 'Yocto Backup Directory': {
          const yoctoDir = path.join(os.homedir(), '.zoo-code', 'yocto');
          fs.mkdirSync(yoctoDir, { recursive: true });
          return true;
        }

        default:
          return false;
      }
    } catch (err) {
      console.error(`[SelfCheck:Recovery] 복구 실패: ${failure.name}`, err);
      return false;
    }
  }

  /** MCP 설정 자동 복구 — McpConfigService 위임. 성공 시 true, 실패 시 false. */
  private async autoConfigureMCP(): Promise<boolean> {
    try {
      const folders = vscode.workspace.workspaceFolders;
      const service = new McpConfigService();

      // 글로벌 설정 로깅 (참고 전용)
      service.logGlobalStatus();

      // 무조건 글로벌 설정 작성 (canonical stdio 엔트리)
      service.writeGlobalMcp();

      if (folders?.[0]) {
        const root = folders[0].uri.fsPath;
        // 프로젝트 레벨 shadowing 엔트리 제거
        service.cleanProjectMcp(root, 'vibezoo');
      }

      console.log('[SelfCheck:Recovery] ✅ MCP 설정 복구 완료 (McpConfigService)');
      return true;
    } catch (err: any) {
      console.error(`[SelfCheck:Recovery] MCP 설정 복구 실패: ${err.message}`);
      return false;
    }
  }

  /** 자가진단 결과를 마크다운으로 포맷팅 */
  formatReport(report: SelfCheckReport): string {
    const lines: string[] = [];
    lines.push(vscode.l10n.t('# 🔍 VibeZoo Self Check Report'));
    lines.push(vscode.l10n.t('> Version: {0} | Timestamp: {1}', report.version, new Date(report.timestamp).toISOString()));
    lines.push('');

    const overallIcon = report.overall === 'healthy' ? '✅' : report.overall === 'degraded' ? '⚠️' : '❌';
    lines.push(vscode.l10n.t('## Overall Status: {0} {1}', overallIcon, report.overall.toUpperCase()));
    lines.push('');

    lines.push(vscode.l10n.t('## Checks'));
    lines.push('');

    for (const check of report.checks) {
      const icon = check.status === 'passed' ? '✅' : check.status === 'warning' ? '⚠️' : '❌';
      lines.push(vscode.l10n.t('### {0} {1}', icon, check.name));
      lines.push(vscode.l10n.t('**Status**: {0}', check.status));
      lines.push(vscode.l10n.t('**Message**: {0}', check.message));
      if (check.detail) lines.push(vscode.l10n.t('**Detail**: {0}', check.detail));
      if (check.autoRecoverable) lines.push(vscode.l10n.t('**Auto-Recoverable**: Yes'));
      lines.push('');
    }

    const failed = report.checks.filter(c => c.status === 'failed').length;
    const warnings = report.checks.filter(c => c.status === 'warning').length;
    if (failed > 0 || warnings > 0) {
      lines.push(vscode.l10n.t('## Recommendations'));
      lines.push('');
      if (failed > 0) lines.push(vscode.l10n.t('- ❌ {0} failed item(s) — retry auto-recoverable items with the "VibeZoo: Self Check" command', failed));
      if (warnings > 0) lines.push(vscode.l10n.t('- ⚠️ {0} warning(s) — check manually if needed', warnings));
      lines.push('');
    }

    lines.push('---');
    lines.push(vscode.l10n.t('*Report generated by VibeZoo SelfChecker v{0}*', report.version));
    return lines.join('\n');
  }
}
