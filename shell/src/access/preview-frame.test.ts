// The viewfinder's picture on its way to the core (ADR 0099): what size it is given, which of the two
// ways it goes, and that no frame of the camera's stays open. That both ways give the same pixels takes a
// browser, and is tested there.
import { afterEach, describe, expect, it, vi } from 'vitest';

import {
  GRAB_MAX_EDGE,
  createFrameSender,
  createVideoFrameReader,
  type DrawTarget,
  type FrameTaker,
  type GrabbedFrame,
} from './preview-frame';

afterEach(() => {
  vi.unstubAllGlobals();
});

/** A canvas that records what it was asked to draw and returns pixels of a known colour. */
function fakeCanvas(fill = 0x40) {
  const draws: { width: number; height: number }[] = [];
  const target: DrawTarget = {
    draw(_source, width, height) {
      draws.push({ width, height });
    },
    read: (width, height) => new Uint8ClampedArray(width * height * 4).fill(fill),
  };
  return { target, draws };
}

/** A <video> as this file uses one: two dimensions and a readiness flag. */
const video = (videoWidth: number, videoHeight: number, readyState = 2) =>
  ({ videoWidth, videoHeight, readyState }) as HTMLVideoElement;

/**
 * The browser's class, with a frame of the given size, or the video's. Every one that was made is kept.
 * `turned` is whether it knows how the phone was held.
 */
function browserFrames(size?: { width: number; height: number }, turned = true) {
  const made: { closed: boolean }[] = [];
  class Frame {
    closed = false;
    displayWidth: number;
    displayHeight: number;
    constructor(
      source: { videoWidth?: number; videoHeight?: number },
      init: { codedWidth?: number; codedHeight?: number } = {},
    ) {
      this.displayWidth = size?.width ?? source.videoWidth ?? init.codedWidth ?? 0;
      this.displayHeight = size?.height ?? source.videoHeight ?? init.codedHeight ?? 0;
      made.push(this);
    }
    close() {
      this.closed = true;
    }
  }
  if (turned) Object.defineProperty(Frame.prototype, 'rotation', { get: () => 0 });
  vi.stubGlobal('VideoFrame', Frame);
  return made;
}

function taker(reads: boolean) {
  const grabbed: GrabbedFrame[] = [];
  const frames: VideoFrame[] = [];
  const it: FrameTaker = {
    pushFrame: (frame) => {
      grabbed.push(frame);
    },
    pushVideoFrame: (frame) => {
      frames.push(frame);
    },
    readsVideoFrames: () => reads,
  };
  return { it, grabbed, frames };
}

describe("sending the viewfinder's picture", () => {
  it("hands over the browser's own frame, and reads nothing back", () => {
    const made = browserFrames();
    const { target, draws } = fakeCanvas();
    const to = taker(true);
    createFrameSender(to.it, target)(video(640, 480));
    expect(to.frames).toEqual(made);
    expect(to.grabbed).toEqual([]);
    expect(draws).toEqual([]);
  });

  it('closes its own hold on every frame, whatever became of it', () => {
    // A camera has a handful of buffers, and one that is never closed is one less.
    const { target } = fakeCanvas();
    const sent = browserFrames();
    createFrameSender(taker(true).it, target)(video(640, 480));
    const lying = browserFrames({ width: 480, height: 640 });
    createFrameSender(taker(true).it, target)(video(640, 480));
    const refused = browserFrames();
    createFrameSender(
      {
        ...taker(true).it,
        pushVideoFrame() {
          throw new Error('DataCloneError');
        },
      },
      target,
    )(video(640, 480));
    for (const made of [sent, lying, refused]) {
      expect(made.map((frame) => frame.closed)).toEqual([true]);
    }
  });

  it.each([
    [
      'the worker cannot read a frame',
      () => {
        browserFrames();
        return taker(false);
      },
    ],
    ['the browser has no such frames', () => taker(true)],
    [
      'a frame does not know how the phone was held, and could be upside down',
      () => {
        browserFrames(undefined, false);
        return taker(true);
      },
    ],
    [
      'a frame of this video lies on its side',
      () => {
        browserFrames({ width: 3000, height: 4000 });
        return taker(true);
      },
    ],
    [
      'a frame cannot be handed to a worker',
      () => {
        browserFrames();
        const to = taker(true);
        to.it.pushVideoFrame = () => {
          throw new Error('DataCloneError');
        };
        return to;
      },
    ],
  ])('sends the pixels where %s', (_why, given) => {
    const { target } = fakeCanvas(0x7f);
    const to = given();
    createFrameSender(to.it, target)(video(4000, 3000));
    expect(to.frames).toEqual([]);
    expect(to.grabbed).toHaveLength(1);
    const [{ width, height, bytes }] = to.grabbed;
    expect([width, height]).toEqual([GRAB_MAX_EDGE, (GRAB_MAX_EDGE * 3) / 4]);
    expect(bytes).toHaveLength(width * height * 4);
    expect(bytes[0]).toBe(0x7f);
  });

  it('gives each one its own buffer, because the last was transferred away', () => {
    const { target } = fakeCanvas();
    const to = taker(false);
    const send = createFrameSender(to.it, target);
    send(video(640, 480));
    send(video(640, 480));
    expect(to.grabbed[1].bytes.buffer).not.toBe(to.grabbed[0].bytes.buffer);
  });

  it('sends nothing while the video shows nothing', () => {
    // Drawing it would give a blank, and a blank that is scored looks like a capture that happened.
    browserFrames();
    const { target } = fakeCanvas();
    const to = taker(true);
    const send = createFrameSender(to.it, target);
    send(video(640, 480, 0));
    send(video(0, 0));
    expect([to.frames, to.grabbed]).toEqual([[], []]);
  });
});

describe('reading a frame in the worker', () => {
  const frame = (displayWidth: number, displayHeight: number) =>
    ({ displayWidth, displayHeight }) as VideoFrame;

  it('reduces it to the long edge, whichever way the phone is held, and no smaller one', () => {
    browserFrames();
    const { target, draws } = fakeCanvas();
    const read = createVideoFrameReader(() => target)!;
    draws.length = 0;
    const got = [frame(4000, 3000), frame(3000, 4000), frame(320, 240)].map(read);
    expect(got.map(({ width, height }) => [width, height])).toEqual([
      [GRAB_MAX_EDGE, 960],
      [960, GRAB_MAX_EDGE],
      [320, 240],
    ]);
    expect(draws).toEqual(got.map(({ width, height }) => ({ width, height })));
    expect(got[0].bytes).toHaveLength(GRAB_MAX_EDGE * 960 * 4);
  });

  it('refuses one that nothing was drawn of', () => {
    // A browser that cannot convert a camera's frame may say nothing, and a blank would be scored as a photo.
    browserFrames();
    let shows = 0x40;
    const read = createVideoFrameReader(() => ({
      draw() {},
      read: (width, height) => new Uint8ClampedArray(width * height * 4).fill(shows),
    }))!;
    expect(read(frame(4, 3)).bytes[0]).toBe(0x40);
    shows = 0;
    expect(() => read(frame(4, 3))).toThrow();
  });

  it('is not offered where a frame cannot be made, cannot be drawn, or draws nothing', () => {
    expect(
      createVideoFrameReader(() => fakeCanvas().target),
      'no such class',
    ).toBeNull();
    const made = browserFrames();
    expect(
      createVideoFrameReader(() => {
        throw new Error('no OffscreenCanvas here');
      }),
    ).toBeNull();
    expect(
      createVideoFrameReader(() => ({
        ...fakeCanvas().target,
        draw() {
          throw new TypeError('not a CanvasImageSource');
        },
      })),
    ).toBeNull();
    expect(createVideoFrameReader(() => fakeCanvas(0).target)).toBeNull();
    expect(createVideoFrameReader(() => fakeCanvas().target)).not.toBeNull();
    // Of the three that got as far as a frame.
    expect(made.map(({ closed }) => closed)).toEqual([true, true, true]);
  });
});
