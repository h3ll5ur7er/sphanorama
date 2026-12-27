# 0101 — A preview pixel is the mean of what it covers

**Status:** accepted; amends [0068](0068-a-preview-is-composed-from-the-frames-it-is-handed.md), which
sampled a frame at one point for each pixel; amended by
[0098](0098-a-preview-is-painted-in-pieces-each-photo-read-once.md), which cuts the painting up by frame
and not into bands, and by [0111](0111-a-preview-is-evened-out-and-its-photos-fade.md), which keeps more
beside the picture

## Context

A preview is 2048 pixels wide and a frame of a phone has more detail than that, so one pixel of the preview
covers several of the frame. Reading one point of them kept the sensor's whole noise and drew stripes that
are not in the scene where the detail is finer than a pixel. The first full build also took seconds, most of
them spent asking every pixel what a whole row or a whole frame shares.

## Decision

A preview pixel is the mean of what it covers of its frame. Each source pixel counts by the area of it that
is inside. Where a pixel covers one source pixel or less, this is the bilinear sample of ADR 0068.

The tests average the photograph over each pixel too, and compare with that:

| | one point | mean |
| --- | --- | --- |
| Mean error at the true rotations, bytes | 1.79 | 0.31 |
| Fine stripes, levels away from their average | 74.5 | 31.1 |
| What is left of sensor noise with a deviation of 10 | 6.7 | 2.7 |

A tenth of a degree of error reads 1.90, so the bounds are 1.2 for the mean error and 8 for the 99th
percentile.

## Consequences

- 38 frames at 2048 wide take 0.6 s of WebAssembly on a desktop computer, where they took 4.5 s. The work
  before the averaging brought it to 0.4 s with the same bytes, and the averaging took 0.2 s back.
- The preview keeps about 190 bytes for each frame while it draws, where ADR 0068 says sixty.
- A lens with tangential distortion takes the slow way, 10 s or more. No camera model in the app has one.
- The picture is drawn row by row and nothing is kept between rows, so a full-size render can be cut into
  bands.

## Rejected alternative

**Halve each frame until it is no finer than the preview, then sample.** It is what a texture unit does, and
cheaper for a large reduction. It blurs where the reduction is not a power of two: 1.87 against 0.22 in the
same test of a room.
