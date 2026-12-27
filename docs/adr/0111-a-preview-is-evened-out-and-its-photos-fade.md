# 0111 — A preview is evened out, and its photos fade into each other

**Status:** accepted; amends [0068](0068-a-preview-is-composed-from-the-frames-it-is-handed.md), which
drew hard borders on purpose, [0098](0098-a-preview-is-painted-in-pieces-each-photo-read-once.md), whose
pieces change, and [0101](0101-a-preview-pixel-is-the-mean-of-what-it-covers.md)

## Context

A phone exposes and tints every photo by itself. In the first real capture neighbours differ by up to five
times in brightness, photos are darker in their corners, and every border is a jagged step.

## Decision

**One gain for each photo and colour, and one falloff for the lens,** solved together from what the photos
show of the same directions. They multiply light and not levels, as an exposure does. Burnt out and black
parts count for little, and so does a photo that disagrees with the others. The falloff is held to none until
a ring of photos says otherwise. Seven tenths of the gains, as most photos about there have them, are given
back as a mean over a quarter of the sphere, or the window's side burns out and the other goes black.

**Two bands.** What is coarser than two degrees fades over the whole overlap, from the photos that show the
same thing there: light more than half a logarithm apart is of something else. Detail changes over within a
dozen pixels.

**The build glances at each photo while it reads its features,** 32 by 24 blocks of it, in a new call,
`Glance`. So nothing is read from the disk twice.

## Consequences

How much the light changes across a border by itself, in the drawn rooms of `whole_capture_preview_test.cpp`,
0.1 being a tenth:

| | before | now | photos of one exposure, before |
| --- | --- | --- | --- |
| Office | 0.22 | 0.015 | 0.013 |
| Office by day, at arm's length | 0.46 | 0.035 | 0.020 |
| Furnished room by day, a degree out | 0.28 | 0.087 | 0.091 |
| Office with things 1.2 m away, by day, at arm's length | 0.44 | 0.076 | 0.11 |

- Without the coarse fade the office by day has 0.048 instead of 0.030.
- Beside near things 1.7% of the wall is more than 15 levels off, where the photos are cut. It was 11% while
  the light of all photos was mixed, whatever they showed.
- Painting 38 photos takes 8.3 thousand million instructions, and took 12.3: the averaging is quicker. The
  glances take 1.0. The longest poll grows by 2%, the download by 9.5 KB.
- A build keeps 0.7 MB beside the frame store, and 1 MB more for one step.
- Photos that agree come out as before, to a quarter of a level on average.

## Rejected alternatives

- **Reading each photo again** needs no new call, and is 38 more reads: 0.2 s on a desktop computer.
- **A third band** made the steps 2 to 8% smaller, for sixteen times the blocks.
- **Borders led to where two photos agree** broke a third fewer edges in the office, and none fewer in the
  furnished room.
