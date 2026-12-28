// VibeZoo Wave 3: Context Intelligence
// 로컬 세션 파일 기반 freshness 표시, 세션 복원, 설명 패턴 감지, 감정 신호 분석
// (Crow Memory는 standalone MCP로 Zoo Code가 관리 — VibeZoo는 HTTP로 접근하지 않는다)

import * as vscode from 'vscode';
import * as fs from 'fs';
import * as path from 'path';
import * as os from 'os';
import { SessionSummary } from '../types';

export class ContextIndicator {
  /** Crow Context 복합 지표 계산 및 StatusBar 표시 */
  async getFreshnessStatus(): Promise<{ percentage: number; icon: string }> {
    // crow.db 접근 가능 여부 + 최근 접근 시간 기반 추정 (read-only)
    const stat = await this.tryStatCrowBin();
    if (!stat) return { percentage: 0, icon: '$(error)' };

    const hoursSinceAccess = (Date.now() - stat.atimeMs) / 3600000;
    const recency = Math.max(0, 1 - hoursSinceAccess / 168); // 7일 후 0%
    const percentage = Math.round(recency * 100);

    const icon = percentage > 70 ? '$(check)' : percentage > 30 ? '$(warning)' : '$(error)';
    return { percentage, icon };
  }

  /** read-only stat(): ~/.crow-memory/crow.db (fallback ~/.zoo-code/crow/crow.bin) */
  private async tryStatCrowBin(): Promise<{ atimeMs: number } | null> {
    try {
      const crowDb = path.join(os.homedir(), '.crow-memory', 'crow.db');
      if (fs.existsSync(crowDb)) {
        return fs.statSync(crowDb);
      }
    } catch { /* fall through */ }
    try {
      const legacyBin = path.join(os.homedir(), '.zoo-code', 'crow', 'crow.bin');
      if (fs.existsSync(legacyBin)) {
        return fs.statSync(legacyBin);
      }
    } catch { /* ignore */ }
    return null;
  }
}

export class ExplainLessSuggestor {
  private recentMessages: string[] = [];
  private readonly MAX_HISTORY = 10;

  /** 사용자 입력에서 반복 설명 패턴 감지 */
  analyze(message: string): string | null {
    this.recentMessages.push(message);
    if (this.recentMessages.length > this.MAX_HISTORY) {
      this.recentMessages.shift();
    }

    // Detect recurring keywords
    const patterns = [
      { keywords: ['zustand', 'redux', 'state management'], suggestion: 'State management: use Zustand' },
      { keywords: ['try-catch', 'error', 'error handling'], suggestion: 'Error handling: try-catch wrapping' },
      { keywords: ['tailwind', 'css', 'style'], suggestion: 'Style: use Tailwind CSS' },
      { keywords: ['async', 'await', 'asynchronous'], suggestion: 'Async: use async/await pattern' },
    ];

    for (const pattern of patterns) {
      const count = this.recentMessages.filter((msg) =>
        pattern.keywords.some((kw) => msg.toLowerCase().includes(kw.toLowerCase()))
      ).length;

      if (count >= 3) {
        return `💡 Repetitive explanation detected: '${pattern.suggestion}'. Should we add this to system_prompt.md?`;
      }
    }

    return null;
  }
}

export class EmotionalDetector {
  private rejectionPatterns = [
    { keywords: ['no', 'nope', 'incorrect', 'not what i meant'], weight: 0.6 },
    { keywords: ['don\'t do that', 'stop', "don't", 'halt'], weight: 0.8 },
    { keywords: ['do it again', 'retry', 'again', 'redo'], weight: 0.5 },
    { keywords: ['this is wrong', 'wrong', 'not this'], weight: 0.9 },
  ];

  private consecutiveRejections: number = 0;

  /** Analyze emotional signals in user message */
  analyze(message: string): { tone: 'neutral' | 'frustrated' | 'satisfied' | 'urgent'; rejectionStreak: number } {
    const isRejection = this.rejectionPatterns.some((pattern) =>
      pattern.keywords.some((kw) => message.toLowerCase().includes(kw.toLowerCase()))
    );

    // Positive keywords override rejections
    if (this.isPositive(message)) {
      this.consecutiveRejections = 0;
    } else if (isRejection) {
      this.consecutiveRejections++;
    } else {
      // Keep neutral messages from resetting streak instantly
      if (this.consecutiveRejections > 0) {
        this.consecutiveRejections = Math.max(0, this.consecutiveRejections - 1);
      }
    }

    let tone: 'neutral' | 'frustrated' | 'satisfied' | 'urgent' = 'neutral';
    if (this.consecutiveRejections >= 3) tone = 'frustrated';
    else if (this.consecutiveRejections >= 1) tone = 'urgent';
    else if (this.isPositive(message)) tone = 'satisfied';

    return { tone, rejectionStreak: this.consecutiveRejections };
  }

  private isPositive(message: string): boolean {
    const positive = ['good', 'thanks', 'perfect', 'exactly', 'great', 'awesome', 'thank you'];
    return positive.some((p) => message.toLowerCase().includes(p.toLowerCase()));
  }
}
