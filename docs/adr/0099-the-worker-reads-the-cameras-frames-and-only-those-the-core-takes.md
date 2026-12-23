# 0099 — The worker reads the camera's frames, and only those the core takes

**Status:** accepted; amends [0021](0021-the-pixel-path-crosses-by-transfer-and-lands-in-the-frame-store.md)

## Context

While a burst fires, the page drew the viewfinder into a canvas on every tick and read the pixels back. That
blocks the page for 15 ms a frame, and for 80 with the processor slowed four times, and the guide stands still
meanwhile. A burst read 10 to 25 frames so and kept five.

ADR 0021 left this on the page because `MediaStreamTrackProcessor` is missing in Safari. It is not needed: a
`VideoFrame` can be made from the `<video>` itself and handed to a worker. The core asks for a frame from inside a
call and cannot wait (ADR 0018), and drawing one on an `OffscreenCanvas` and reading it back needs no waiting.

## Decision

**The page sends the browser's own frame, and the worker reads it when the core asks.** One goes with every
tick of a burst, because only the core knows, inside the tick, whether it takes one. The others are never read.

**A picture is for one tick.** It is sent straight before the tick and closed straight after. One kept longer
would pass for a new photo, and a camera stops when too many of its frames are held.

**The page's canvas stays as the other way,** for a browser that lacks any part of this. The worker says at
boot whether it can read a frame, after reading one that it made. If a camera's frame then fails it, or comes out
blank, that burst is dropped and the page keeps to its canvas. The page also takes the canvas where a frame cannot be
made or handed over, where its shape is not the video's, and where the browser's frames have no `rotation`: Safari
turns a video that it draws, but not a frame of it, so in one landscape every photo would be upside down. Both ways reduce and convert with the same few lines, and a browser test compares what the core
stores.

## Consequences

- A frame costs the page 0.1 ms. The worker reads five a burst, for some 20 ms each.
- A tick without a picture finds none, where it used to find the last one. So a muted camera needs no empty
  frame.
- **An iPhone gains nothing yet.** The release branches of WebKit that we read (`safari-7622` to `safari-7626`)
  know no rotation of a frame, so there the page reads back as before.
- It was tried in Chromium only.

## Rejected alternative

**Reading each frame as it arrives in the worker.** The core's call would be shorter by one readback. But it
reads two to five times what the core takes, on the thread that has to answer the guide.
