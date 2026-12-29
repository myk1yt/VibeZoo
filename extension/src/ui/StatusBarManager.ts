// VibeZoo: StatusBar 통합 관리자
// VibeZoo 상태, YOLO 모드, 권장 모드 제안 표시
//
// ★ 중요: setActive()와 다른 상태 표시가 서로의 tooltip을 덮어쓰지 않도록
//   _baseTooltip(기본 메시지)을 별도로 관리한다.
//
// ★ v0.13.0: NotificationThrottle 통합 — 모든 showInformationMessage /
//   showWarningMessage 호출부에 throttle 적용

import * as vscode from 'vscode';

// ── NotificationThrottle ──────────────────────────────────────

export class NotificationThrottle {
  private static _history: Map<string, { lastShown: number; count: number }> = new Map();
  private static _minuteCount: number[] = [];
  private static readonly SAME_MSG_WINDOW_MS = 3000;   // 동일 메시지 3초 내 중복 → 무시
  private static readonly MAX_PER_MINUTE = 10;           // 분당 최대 10회

  /**
   * 메시지가 throttle 조건을 통과하면 true 반환.
   * @param message 표시할 메시지
   * @param useStatusBarFallapthrottle 초과 시 StatusBar로 대체 표시
   */
  static shouldAllow(message: string): boolean {
    const now = Date.now();
    const key = message.substring(0, 50); // 앞 50자 기준

    // 1. 동일 메시지 3초 내 중복 체크
    const existing = this._history.get(key);
    if (existing && (now - existing.lastShown) < this.SAME_MSG_WINDOW_MS) {
      existing.count++;
      return false;
    }

    // 2. 분당 최대 10회 제한
    this._minuteCount = this._minuteCount.filter(t => now - t < 60000);
    if (this._minuteCount.length >= this.MAX_PER_MINUTE) {
      console.warn(`[NotificationThrottle] 분당 ${this.MAX_PER_MINUTE}회 초과 — 메시지 무시: "${message.substring(0, 50)}..."`);
      return false;
    }

    // 통과 — 기록
    this._history.set(key, { lastShown: now, count: 1 });
    this._minuteCount.push(now);

    // 오래된 기록 정리 (5분)
    if (this._history.size > 100) {
      const cutoff = now - 300000;
      for (const [k, v] of this._history) {
        if (v.lastShown < cutoff) this._history.delete(k);
      }
    }

    return true;
  }

  /** 정보 메시지 표시 (throttle 적용) */
  static showInfo(message: string, ...items: string[]): Thenable<string | undefined> {
    if (!this.shouldAllow(message)) {
      // 초과 시 StatusBar 텍스트로 대체
      vscode.window.setStatusBarMessage(`$(warning) ${message.substring(0, 60)}`, 5000);
      return Promise.resolve(undefined);
    }
    return vscode.window.showInformationMessage(message, ...items);
  }

  /** 경고 메시지 표시 (throttle 적용) */
  static showWarning(message: string, ...items: string[]): Thenable<string | undefined> {
    if (!this.shouldAllow(message)) {
      vscode.window.setStatusBarMessage(`$(error) ${message.substring(0, 60)}`, 5000);
      return Promise.resolve(undefined);
    }
    return vscode.window.showWarningMessage(message, ...items);
  }

  /** 에러 메시지 표시 (throttle 적용) */
  static showError(message: string, ...items: string[]): Thenable<string | undefined> {
    if (!this.shouldAllow(message)) {
      vscode.window.setStatusBarMessage(`$(error) ${message.substring(0, 60)}`, 5000);
      return Promise.resolve(undefined);
    }
    return vscode.window.showErrorMessage(message, ...items);
  }

  /** throttle 상태 리셋 (테스트 및 재시작용) */
  static reset(): void {
    this._history.clear();
    this._minuteCount = [];
  }
}

// ── StatusBarManager ─────────────────────────────────────────

export class StatusBarManager {
  private item: vscode.StatusBarItem;
  private modeSuggestionTimer: NodeJS.Timeout | null = null;
  private savedText: string = '';
  private savedTooltip: string = '';
  private _yoloActive: boolean = false;

  /** packageJSON.version 주입본 (없으면 툴팁에서 버전 표기를 생략) */
  private _version: string;

  /** P4: 에러 카운트 표시 */
  private _errorCount: number = 0;
  private _criticalErrorCount: number = 0;

  /** setActive()로 설정된 base tooltip */
  private _baseTooltip: string = vscode.l10n.t('VibeZoo: Active');

  /** ★ Task 6: 마지막 에러 메시지 (tooltip에 표시) */
  private _lastError: string | undefined;

  constructor(packageJSON?: { version?: string }) {
    this._version = typeof packageJSON?.version === 'string' ? packageJSON.version : '';
    this.item = vscode.window.createStatusBarItem(
      vscode.StatusBarAlignment.Right,
      100
    );
    this.item.command = 'vibezoo.verifyFoundation';
  }

  /** ★ Task 6: 마지막 에러 설정 (undefined = 에러 없음) */
  setLastError(error?: string): void {
    this._lastError = error;
    this._refreshDisplay();
  }

  /** 에러 카운트 업데이트 (P4) */
  setErrorCount(total: number, critical: number): void {
    this._errorCount = total;
    this._criticalErrorCount = critical;
    this._refreshDisplay();
  }

  /** 내부: _baseTooltip + YOLO/에러 상태로 tooltip 재구성 */
  private _composeTooltip(): string {
    let tooltip = this._baseTooltip;
    if (this._yoloActive) {
      tooltip += vscode.l10n.t(' | YOLO: ON');
    }
    // ★ Task 6: 마지막 에러가 있으면 tooltip에 표시
    if (this._lastError) {
      tooltip += vscode.l10n.t('\n❌ Last Error: {0}', this._lastError);
    }
    return tooltip;
  }

  /** 상태바 텍스트 구성 (네이티브 stdio — 포트 없음) */
  private _composeText(): string {
    if (this._yoloActive) {
      return vscode.l10n.t('$(flame) VibeZoo YOLO');
    }
    return vscode.l10n.t('🐾 VibeZoo');
  }

  /** 내부: _composeText() + 에러 카운트 반영 (P4) */
  private _refreshDisplay(): void {
    let text = this._composeText();

    // 에러 카운트 표시 (0이면 숨김)
    if (this._errorCount > 0) {
      const icon = this._criticalErrorCount > 0 ? '$(error)' : '$(warning)';
      text += ` ${icon} ${this._errorCount}`;
    }

    this.item.text = text;
    let tooltip = this._composeTooltip();
    if (this._errorCount > 0) {
      tooltip += vscode.l10n.t(' | Errors: {0} (Critical: {1})', this._errorCount, this._criticalErrorCount);
    }
    this.item.tooltip = tooltip;
    this.item.show();
  }

  /** VibeZoo 활성 상태 표시 (네이티브 stdio — 포트 미사용) */
  setActive(active: boolean): void {
    if (active) {
      this._baseTooltip = vscode.l10n.t(
        'VibeZoo Native C++20 {0}(6 core vz_* tools · stdio)',
        this._version ? `v${this._version} ` : ''
      );
      this.item.backgroundColor = undefined;
    } else {
      this._baseTooltip = vscode.l10n.t('VibeZoo: Inactive');
      this.item.backgroundColor = undefined;
    }
    this._refreshDisplay();
  }

  /** YOLO 모드 상태 표시 */
  setYoloStatus(active: boolean): void {
    this._yoloActive = active;
    this._refreshDisplay();
    if (active) {
      this.item.backgroundColor = new vscode.ThemeColor('statusBarItem.errorBackground');
    } else {
      this.item.backgroundColor = undefined;
    }
  }

  /** 권장 모드 제안 (5초 후 자동 복구) */
  suggestMode(mode: string, reason: string): void {
    if (this.modeSuggestionTimer) clearTimeout(this.modeSuggestionTimer);

    this.savedText = this.item.text;
    this.savedTooltip = String(this.item.tooltip);

    this.item.text = vscode.l10n.t('$(gear) Suggested: {0}', mode);
    this.item.tooltip = vscode.l10n.t('VibeZoo: {0}', reason);

    this.modeSuggestionTimer = setTimeout(() => {
      this.modeSuggestionTimer = null;
      this.item.text = this.savedText || this._composeText();
      this.item.tooltip = this.savedTooltip || this._composeTooltip();
    }, 5000);
  }

  /** 진행 중인 작업 표시 */
  showProgress(message: string): void {
    this.item.text = `$(sync~spin) ${message}`;
  }

  dispose(): void {
    if (this.modeSuggestionTimer) clearTimeout(this.modeSuggestionTimer);
    this.item.dispose();
  }
}
