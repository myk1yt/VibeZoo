export function nativeBinaryName(platform: NodeJS.Platform = process.platform): string {
  return platform === 'win32' ? 'vibezoo.exe' : 'vibezoo';
}
