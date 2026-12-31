// VibeZoo: first-run notifications.
// "VibeZoo ready" is shown only after ensureInstalledAndConfigured() succeeded.
// On failure the extension offers an "Install Native Binary" action instead.

import * as vscode from 'vscode';
import { nativeBinaryName } from '../shared/nativeBinary';

export const WELCOME_SHOWN_KEY = 'vibezoo.welcomeShown';

export type FirstRunOutcome = 'ready' | 'already-shown' | 'install-failed';

/**
 * Shows the first-run notification for the install outcome.
 * - installOk true: "VibeZoo ready" (once per profile)
 * - installOk false: error notification with an action button that runs vibezoo.installNative
 */
export async function showFirstRunNotice(
  context: vscode.ExtensionContext,
  installOk: boolean,
): Promise<FirstRunOutcome> {
  if (!installOk) {
    const installAction = vscode.l10n.t('Install Native Binary');
    const choice = await vscode.window.showErrorMessage(
      vscode.l10n.t('❌ VibeZoo: Native binary install failed. Click "Install Native Binary" to install vibezoo.exe.').replace('vibezoo.exe', nativeBinaryName()),
      installAction,
    );
    if (choice === installAction) {
      await vscode.commands.executeCommand('vibezoo.installNative');
    }
    return 'install-failed';
  }

  if (context.globalState.get<boolean>(WELCOME_SHOWN_KEY)) {
    return 'already-shown';
  }
  await context.globalState.update(WELCOME_SHOWN_KEY, true);

  const viewHelpAction = vscode.l10n.t('View Help');
  const choice = await vscode.window.showInformationMessage(
    vscode.l10n.t('🎉 VibeZoo ready! Ctrl+Shift+P → VibeZoo: Help'),
    viewHelpAction,
    vscode.l10n.t('Close'),
  );
  // Compare against the action title we passed: the API returns the displayed (localized) label.
  if (choice === viewHelpAction) {
    await vscode.commands.executeCommand('vibezoo.showHelp');
  }
  return 'ready';
}
