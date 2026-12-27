# 0111 — A preview is evened out, and its photos fade into each other

**Status:** accepted; amended by [0113](0113-photos-meet-half-way.md); amends [0068](0068-a-preview-is-composed-from-the-frames-it-is-handed.md), which
drew hard borders on purpose, [0098](0098-a-preview-is-painted-in-pieces-each-photo-read-once.md), whose
pieces change, and [0101](0101-a-preview-pixel-is-the-mean-of-what-it-covers.md)

## Context

A phone exposes and tints every photo by itself. In the first real capture neighbours differ by up to five
times in brightness, photos are darker in their corners, and every border is a jagged step.

## Decision

**One gain for each photo and colour, and one falloff for the lens,** solved together from what the photos
show of the same directions. They multiply light and not levels. What is burnt out or black says little, and
so does a photo that disagrees with the others. The falloff is held to none until a ring of photos says
otherwise. Seven tenths of the gains that most photos about there have are given back, or the window's side
burns out and the other goes black.

**Two bands.** What is coarser than two degrees fades over the whole overlap, between photos that show the
same thing there. More than a quarter of the way from black to white apart is something else. That is as it is seen
and not as a logarithm: a phone lifts the shadows of one photo to twice those of the next. Detail changes over
within a dozen pixels.

**One curve near white.** Where a photo holds more light than white was, all photos give up some of theirs
above level 180 for it. A thousandth of the sphere does not count, or a lamp would dim everything. What is burnt
out stays white, unless another photo knows how much light there was.

**The build glances at each photo while it reads its features,** in a new call, `Glance`. So nothing is read
from the disk twice.

## Consequences

How much the light changes across a border by itself, in the drawn rooms of `whole_capture_preview_test.cpp`,
0.1 being a tenth:

| | before | now | photos of one exposure, before |
| --- | --- | --- | --- |
| Office | 0.22 | 0.015 | 0.013 |
| Office by day, at arm's length | 0.46 | 0.033 | 0.020 |
| The same, shadows lifted in some photos | 0.34 | 0.049 | |
| Furnished room by day, a degree out | 0.28 | 0.086 | 0.091 |
| Office with things 1.2 m away, by day, at arm's length | 0.44 | 0.073 | 0.11 |

- Beside near things about 2% of the wall is more than 15 levels off, where the photos are cut. With the light
  of all photos mixed it is 11%.
- Of the view out of the office window 3% comes out white, which its photo held. Without the curve it is
  72%. What was white is 222 for it.
- Painting 38 photos takes 9.0 thousand million instructions, and took 12.3: the averaging is quicker. The
  download grows by 20 KB, the longest poll by 2%.
- A build keeps 0.9 MB beside the frame store, and 1.5 MB more for one step.
- Photos that agree come out as before, to a quarter of a level on average.

## Rejected alternatives

- **Reading each photo again** needs no new call, and is 38 more reads: 0.2 s on a desktop computer.
- **A third band** made the steps 2 to 8% smaller, for sixteen times the blocks.
- **Borders led to where two photos agree** broke a third fewer edges in the office, and none fewer in the
  furnished room.
