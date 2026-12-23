/**
 * The viewfinder's picture on its way to the core (ADR 0099).
 *
 * The browser's own frame is handed to the worker, which reads the pixels of the few that the core
 * takes. Where a browser cannot do that, the page draws the picture and reads it back itself, and the
 * core gets the same one.
 */

/**
 * The longest edge a frame is reduced to: a memory budget. RGBA is four bytes a pixel, so a phone's
 * 4000×3000 would be 48 MB a frame, and a burst of five 240 MB against a heap ceiling of 128. The page
 * asks the camera for this same edge, so that nothing is reduced where the camera can do it.
 */
export const GRAB_MAX_EDGE = 1280;

/** A canvas to draw a picture on and read it back from, so that what is around it needs no browser. */
export interface DrawTarget {
  /** From then on it shows this and nothing else: zeros, where the browser draws nothing. */
  draw(source: CanvasImageSource, width: number, height: number): void;
  read(width: number, height: number): Uint8ClampedArray;
}

/** RGBA8, tightly packed: `PixelFormat::RGBA8` and a stride of `width * 4`, as the core reads it. */
export interface GrabbedFrame {
  width: number;
  height: number;
  bytes: Uint8Array;
}

/** Where a picture goes, either way. */
export interface FrameTaker {
  pushFrame(frame: GrabbedFrame): void;
  pushVideoFrame(frame: VideoFrame): void;
  /** Whether what is on the other side can read a `VideoFrame`, as far as it has found. */
  readsVideoFrames(): boolean;
}

/** HTMLMediaElement.HAVE_CURRENT_DATA — there is a frame at the current position. */
const HAVE_CURRENT_DATA = 2;

export function fitWithin(width: number, height: number, maxEdge: number) {
  const longest = Math.max(width, height);
  if (longest <= maxEdge) return { width, height };
  const scale = maxEdge / longest;
  // Rounded, then floored at one: a 4000×1 frame would otherwise scale to a height of zero and
  // produce an allocation of nothing that still claims to be a frame.
  return {
    width: Math.max(1, Math.round(width * scale)),
    height: Math.max(1, Math.round(height * scale)),
  };
}

/** The one way from a picture to pixels, so that both sides reduce and convert it alike. */
function readBack(
  target: DrawTarget,
  source: CanvasImageSource,
  from: { width: number; height: number },
): GrabbedFrame {
  const { width, height } = fitWithin(from.width, from.height, GRAB_MAX_EDGE);
  target.draw(source, width, height);
  const pixels = target.read(width, height);
  return { width, height, bytes: new Uint8Array(pixels.buffer, pixels.byteOffset, pixels.length) };
}

/**
 * Hands over the browser's own frame of this video, and says whether it did.
 *
 * Tried each time rather than looked up: the class can be there without taking a video, and a frame
 * without crossing to a worker.
 */
function handOver(video: HTMLVideoElement, taker: FrameTaker): boolean {
  let frame: VideoFrame | null = null;
  try {
    // Safari keeps how the phone is held beside the pixels. It turns a video it draws, and not a frame of
    // that video, so a picture taken upside down stays so. A browser whose frames know turns both.
    if (!('rotation' in VideoFrame.prototype)) return false;
    frame = new VideoFrame(video);
    // The camera may have been turned since the video last said its size.
    if (frame.displayWidth !== video.videoWidth || frame.displayHeight !== video.videoHeight) return false;
    taker.pushVideoFrame(frame);
    return true;
  } catch {
    return false;
  } finally {
    // One that was handed over is not this side's any more, and closing it does nothing. The camera
    // stops after a few that are left open.
    frame?.close();
  }
}

/** Sends what a video shows now. Nothing where it shows nothing, since a blank would be scored as a photo. */
export function createFrameSender(taker: FrameTaker, target: DrawTarget) {
  return (video: HTMLVideoElement): void => {
    if (video.readyState < HAVE_CURRENT_DATA) return;
    const { videoWidth: width, videoHeight: height } = video;
    if (width <= 0 || height <= 0) return;
    if (taker.readsVideoFrames() && handOver(video, taker)) return;
    taker.pushFrame(readBack(target, video, { width, height }));
  };
}

/**
 * What reads the browser's frames in this context, or null where that does not work. One is made and
 * read to find out, because a browser can have each of the three parts without the others.
 */
export function createVideoFrameReader(
  makeTarget: () => DrawTarget = offscreenTarget,
): ((frame: VideoFrame) => GrabbedFrame) | null {
  let trial: VideoFrame | null = null;
  try {
    const target = makeTarget();
    const read = (frame: VideoFrame) => {
      const grabbed = readBack(target, frame, { width: frame.displayWidth, height: frame.displayHeight });
      // The darkest picture is opaque, so this ends at its first pixel.
      if (!grabbed.bytes.some((byte) => byte !== 0)) throw new Error('the browser drew nothing of a frame');
      return grabbed;
    };
    trial = new VideoFrame(new Uint8Array(2 * 2 * 4).fill(255), {
      format: 'RGBA',
      codedWidth: 2,
      codedHeight: 2,
      timestamp: 0,
    });
    read(trial);
    return read;
  } catch {
    return null;
  } finally {
    trial?.close();
  }
}

const offscreenTarget = () => canvasDrawTarget(new OffscreenCanvas(1, 1));

/** The real target: a 2D canvas kept for the session, resized as the frame size demands. */
export function canvasDrawTarget(canvas: HTMLCanvasElement | OffscreenCanvas): DrawTarget {
  const context = canvas.getContext('2d', { willReadFrequently: true }) as
    | CanvasRenderingContext2D
    | OffscreenCanvasRenderingContext2D
    | null;
  if (context === null) throw new Error('this browser would not give a 2D canvas context');
  return {
    draw(source, width, height) {
      // Resizing clears the canvas and allocates it again, so only when the size changed.
      if (canvas.width !== width) canvas.width = width;
      if (canvas.height !== height) canvas.height = height;
      context.clearRect(0, 0, width, height);
      context.drawImage(source, 0, 0, width, height);
    },
    read: (width, height) => context.getImageData(0, 0, width, height).data,
  };
}
