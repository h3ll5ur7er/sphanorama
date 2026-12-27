/**
 * A stored capture made small enough to send to somebody: of each cell only the photo that a build uses,
 * as a JPEG (docs/05 §5.6).
 */
import type { Recording } from './recording';

interface Size {
  width: number;
  height: number;
}

type Encode = (pixels: Uint8ClampedArray<ArrayBuffer>, size: Size) => Promise<Blob>;

/**
 * The photo that `PanoramaBuildManager::Start` takes of each cell, by its number, out of those that are
 * `kept`: a full disk refuses some, and a capture that is opened again goes on without them.
 */
export function chosenPhotos(
  documents: ReadonlyMap<string, string>,
  kept: Pick<ReadonlySet<number>, 'has'>,
): Map<number, Size> {
  const cells = new Map<string, { id: string; photo: number; size: Size; measured: boolean }[]>();
  for (const line of (documents.get('session') ?? '').split('\n')) {
    const field = line.split(' ');
    if (field[0] !== 'candidate' || !kept.has(Number(field[3]))) continue;
    const [, id, cell, photo, , , width, height] = field;
    const photos = cells.get(cell) ?? [];
    photos.push({
      id,
      photo: Number(photo),
      size: { width: Number(width), height: Number(height) },
      measured: Number(field[19]) > 0,
    });
    cells.set(cell, photos);
  }
  const chosen = new Map<number, Size>();
  for (const [cell, photos] of cells) {
    const picked = documents.get(`selection/${cell}`);
    const { photo, size } =
      photos.find(({ id }) => id === picked) ?? photos.find(({ measured }) => measured) ?? photos[0];
    chosen.set(photo, size);
  }
  return chosen;
}

/** A stored photo's pixels: brightness and two colours at a quarter of the pixels, or four bytes each. */
export function pixelsOf(stored: Uint8Array, { width, height }: Size): Uint8ClampedArray<ArrayBuffer> {
  const pixels = new Uint8ClampedArray(width * height * 4);
  if (stored.length >= pixels.length) {
    pixels.set(stored.subarray(0, pixels.length));
    return pixels;
  }
  // A pair of pixels has one colour, the last one of an odd row too.
  const across = width + (width & 1);
  for (let y = 0; y < height; ++y) {
    for (let x = 0; x < width; ++x) {
      const level = stored[y * width + x];
      const colour = width * height + (y >> 1) * across + (x & ~1);
      const blue = stored[colour] - 128;
      const red = stored[colour + 1] - 128;
      const at = (y * width + x) * 4;
      pixels[at] = level + 1.402 * red;
      pixels[at + 1] = level - 0.344136 * blue - 0.714136 * red;
      pixels[at + 2] = level + 1.772 * blue;
      pixels[at + 3] = 255;
    }
  }
  return pixels;
}

const asJpeg: Encode = async (pixels, { width, height }) => {
  const canvas = document.createElement('canvas');
  canvas.width = width;
  canvas.height = height;
  canvas.getContext('2d')?.putImageData(new ImageData(pixels, width, height), 0, 0);
  const picture = await new Promise<Blob | null>((made) => canvas.toBlob(made, 'image/jpeg', 0.9));
  if (picture === null) throw new Error('this browser made no picture of a photo');
  return picture;
};

export async function smallCopy(
  { documents, photos }: { documents: ReadonlyMap<string, string>; photos: ReadonlyMap<number, Blob> },
  encode: Encode = asJpeg,
): Promise<Recording> {
  const pictures = new Map<string, Blob>();
  // One after the other, because a photo unpacked is five megabytes.
  for (const [photo, size] of chosenPhotos(documents, photos)) {
    const stored = photos.get(photo);
    if (stored === undefined) continue;
    pictures.set(
      `${photo}.jpg`,
      await encode(pixelsOf(new Uint8Array(await stored.arrayBuffer()), size), size),
    );
  }
  return { documents, photos: pictures };
}
