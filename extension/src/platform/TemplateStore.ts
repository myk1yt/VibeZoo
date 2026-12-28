// VibeZoo: workspace starter templates, bundled inside the extension at <extensionPath>/templates.
// Templates must resolve from the extension itself: in a packaged VSIX the extension lives in
// <extensionsDir>/<publisher.name>-<version>/, so a __dirname/../../templates path would escape it.

import * as fs from 'fs';
import * as path from 'path';

export interface WorkspaceTemplate {
  /** Path relative to <extensionPath>/templates */
  templateRelPath: string;
  /** Path relative to the workspace root */
  workspaceRelPath: string;
}

export const WORKSPACE_TEMPLATES: readonly WorkspaceTemplate[] = [
  { templateRelPath: '.yoloignore', workspaceRelPath: '.yoloignore' },
  { templateRelPath: path.join('.zoo', 'config.json'), workspaceRelPath: path.join('.zoo', 'config.json') },
  { templateRelPath: 'vscode-settings.json', workspaceRelPath: path.join('.vscode', 'settings.json') },
];

/** Absolute path of a bundled template under <extensionPath>/templates. */
export function resolveTemplatePath(extensionPath: string, templateRelPath: string): string {
  return path.join(extensionPath, 'templates', templateRelPath);
}

/**
 * Copies missing starter files into a workspace. Existing files are never overwritten.
 * Returns the absolute paths of the files that were copied.
 */
export function ensureWorkspaceTemplates(workspaceRoot: string, extensionPath: string): string[] {
  const copied: string[] = [];
  for (const def of WORKSPACE_TEMPLATES) {
    const dest = path.join(workspaceRoot, def.workspaceRelPath);
    if (fs.existsSync(dest)) continue;
    const src = resolveTemplatePath(extensionPath, def.templateRelPath);
    if (!fs.existsSync(src)) continue;
    fs.mkdirSync(path.dirname(dest), { recursive: true });
    fs.copyFileSync(src, dest);
    copied.push(dest);
  }
  return copied;
}
