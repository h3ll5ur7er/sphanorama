# 0103 — A photo is stored at three eighths of its size

**Status:** accepted; amends [0020](0020-the-spill-destination-is-a-seam-inside-the-frame-store.md) and
[0021](0021-the-pixel-path-crosses-by-transfer-and-lands-in-the-frame-store.md)

## Context

A photo was stored as it is in memory, as RGBA. That is 4.9 MB at 1280 × 960 and 934 MB for a sphere of 38
cells, and each capture now keeps its files (ADR 0097).

## Decision

**The frame store packs a photo on its way to the disk and unpacks it on its way back.** It keeps the
brightness of each pixel and one colour for every four, which is NV12. That is 1.84 MB a photo and 350 MB a
sphere. Whoever pins a photo gets RGBA, as before. The page asks the core how much a photo takes.

**A photo changes once, when it is stored.** From then on every reader gets the same bytes, on later pages
too. Packed a second time it could change again, where a colour is at the end of its range. So the store never
writes back a photo that was only read.

**What is no opaque RGBA photo is stored bit for bit.** So is every photo of an earlier version: its length
says what it is, and it stays as it is beside new ones.

## Consequences

- Brightness comes back within about one level, and grey exactly. Only where a square of four mixes a strong
  colour with black, white or its opposite can it be further out, by 47 levels at the very worst. The features
  and the scores read only brightness: on four rendered rooms as many photos are placed, and as well, as before.
- Colour is off by one to three levels on average, and by up to 47 at a hard edge in a strongly coloured room.
- In Chromium on a desktop, a tick that stores a photo takes about 8.5 ms instead of 10, since less is written.
  Reading one back takes one or two milliseconds more.
- The buffer for packing, 1.8 MB, is there beside the ceiling: a full heap has to be able to empty itself.

## Rejected alternative

**JPEG,** for all photos or for those that lost their burst. At quality 95 a sphere takes some 100 MB. But it
takes 30 ms to write a photo and 29 to read it, against 3 and 2, and at every quality from 80 to 95 one of
the hard rooms fails the limits of its test. Nobody would know the size of a photo before it is taken, so the
page could not say how much room is needed. For the losers alone a sphere still takes 240 MB.
