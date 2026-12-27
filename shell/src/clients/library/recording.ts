/**
 * Saves a stored capture as one file, for a developer to replay (docs/05 §5.6). It goes to the
 * browser's downloads and nowhere else.
 */
import type { ProjectId } from '../../../../contracts/ts/contracts';

/** What there is of a capture on this phone. */
export interface Recording {
  documents: ReadonlyMap<string, string>;
  photos: ReadonlyMap<number | string, Blob>;
}

const BLOCK = 512;

/** What stands before a file in a tar archive, in its `ustar` form. */
function header(name: string, size: number): Uint8Array<ArrayBuffer> {
  const block = new Uint8Array(BLOCK);
  const put = (at: number, text: string) => {
    block.set(new TextEncoder().encode(text), at);
  };
  const octal = (value: number, digits: number) => `${value.toString(8).padStart(digits, '0')}\0`;
  put(0, name);
  put(100, octal(0o644, 7));
  put(108, octal(0, 7));
  put(116, octal(0, 7));
  put(124, octal(size, 11));
  put(136, octal(0, 11));
  // The sum of this block, taken with spaces where the sum goes.
  put(148, ' '.repeat(8));
  put(156, '0');
  put(257, 'ustar');
  // Its version, after the zero that ends the name.
  put(263, '00');
  put(
    148,
    octal(
      block.reduce((sum, byte) => sum + byte, 0),
      6,
    ),
  );
  return block;
}

export function tar(files: Iterable<readonly [name: string, bytes: Blob]>): Blob {
  const parts: BlobPart[] = [];
  for (const [name, bytes] of files) {
    parts.push(header(name, bytes.size), bytes, new Uint8Array(-bytes.size & (BLOCK - 1)));
  }
  return new Blob([...parts, new Uint8Array(2 * BLOCK)], { type: 'application/x-tar' });
}

/** Hands the capture to the browser as a download, and answers what to say about it. */
export function saveRecording(project: ProjectId, { documents, photos }: Recording): string {
  if (photos.size === 0) return 'There are no photos of that capture on this phone to save.';
  const link = document.createElement('a');
  // Never revoked: nobody is told when the browser has read a gigabyte, and it holds none of it.
  link.href = URL.createObjectURL(
    tar([
      ...[...documents].map(([name, text]) => [`documents/${name}`, new Blob([text])] as const),
      ...[...photos].map(([frame, bytes]) => [`photos/${frame}`, bytes] as const),
    ]),
  );
  link.download = `sphanorama-${project}.tar`;
  link.click();
  return `Saving the session and its ${photos.size} photos as ${link.download}.`;
}
