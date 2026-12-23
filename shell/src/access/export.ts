/**
 * The page's half of `IExportAccess`: gives a file that the core wrote to the person who asked for it.
 * It goes to the phone's share sheet or its downloads, and the app sends it nowhere.
 */
import type { ExportedFile } from './export-host';

/** What became of a file. After `late` it is still here, and the browser wants a new press for it. */
export type HandedOver = 'shared' | 'saved' | 'cancelled' | 'late';

type Browser = Partial<Pick<Navigator, 'canShare' | 'share'>>;

/** Whether this browser gives a picture to its share sheet. Many share links and no files. */
export function canShareFiles(browser: Browser = navigator): boolean {
  try {
    const picture = new File([new Uint8Array([0xff, 0xd8, 0xff])], 'sphere.jpg', { type: 'image/jpeg' });
    return browser.share !== undefined && (browser.canShare?.({ files: [picture] }) ?? false);
  } catch {
    return false;
  }
}

function save(file: File): void {
  const link = document.createElement('a');
  link.href = URL.createObjectURL(file);
  link.download = file.name;
  link.click();
  // The browser goes on reading the file after the click returns, and says nothing when done.
  setTimeout(() => {
    URL.revokeObjectURL(link.href);
  }, 60_000);
}

/** One file to hand over, as often as it is asked for. Call what this answers inside the press. */
export function createHandOver(
  { name, type, share, bytes }: ExportedFile,
  browser: Browser = navigator,
): () => Promise<HandedOver> {
  const file = new File([bytes], name, { type });
  let refused = false;
  return async () => {
    if (share) {
      try {
        await browser.share!({ files: [file] });
        return 'shared';
      } catch (cause) {
        const why = cause instanceof Error ? cause.name : '';
        if (why === 'AbortError') return 'cancelled';
        // The press was too long ago, which the next one puts right. Some browsers say the same of a share
        // that they will never allow, so a second refusal is not asked about again.
        if (why === 'NotAllowedError' && !refused) {
          refused = true;
          return 'late';
        }
        console.error('sphanorama: the file could not be shared, so it is saved', cause);
      }
    }
    save(file);
    return 'saved';
  };
}
