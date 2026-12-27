# 0098 — A preview is painted in pieces, each photo read once

**Status:** accepted; amends [0068](0068-a-preview-is-composed-from-the-frames-it-is-handed.md) and
[0101](0101-a-preview-pixel-is-the-mean-of-what-it-covers.md), which paint it in one call, and
[0070](0070-a-build-reads-the-capture-and-is-paced-by-poll.md), where it was one step; amended by
[0111](0111-a-preview-is-evened-out-and-its-photos-fade.md), under which one step prepares the picture and not
eight

## Context

A build does one step per `Poll`, so that a burst waits for a step and never for a build. The preview was
one step, and the longest: 0.8 s for 32 photos on a desktop computer, more on a phone. The progress stood
still for all of it.

## Decision

**A preview has two kinds of piece.** First, which photo colours each pixel, for some rows of the picture
at a time. That is geometry and reads no photo. Then one photo at a time, painted wherever it was chosen.
A build gives the first kind eight steps and the second one for each photo.

**What is done so far is a value the manager keeps,** `PreviewDraft`, as ADR 0016 has it: the engine
still holds nothing. The picture is the build's to forget, however the build ends.

**Nothing is pinned between two pieces,** and a photo is back in its tier. A photo spilled in the meantime
is read from there. One that a retake removed, or another capture opened in between, fails the build with
the store's `NotFound`.

## Consequences

| 32 stored photos, 2048 wide | one call | pieces |
| --- | --- | --- |
| Longest step, native | 809 ms | 48 ms |
| Longest step, WebAssembly | 760 ms | 48 ms |
| All of it, native | 809 ms | 791 ms |
| All of it, WebAssembly | 760 ms | 776 ms |

Medians of twelve runs, which differ more than the last two rows.

- The picture is the same, byte for byte, however many rows a piece has.
- The page lets go of the core 39 times more.
- Between pieces the picture's bytes also say which photo colours what, so nobody is handed it until then.

## Rejected alternative

**Paint bands of rows.** A photo spans many rows, so each band reads most of them from the disk again: 84
reads for eight bands and 146 for sixteen, where one call makes 32. At 4.5 to 6 ms a read, and more from a
phone's disk, sixteen bands take two thirds as long again.
