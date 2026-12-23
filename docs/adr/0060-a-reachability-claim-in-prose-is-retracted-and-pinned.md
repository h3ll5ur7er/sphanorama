# 0060 — The refused-row reachability figure was wrong, and is pinned by a test now

**Status:** accepted; the half-pixel offset it gave, 0.0581 degrees, retracted by
[0061](0061-the-half-pixel-convention-gap-is-measured-and-kept.md), which measures 0.0805

## Context

The registration engine keeps a row for a keypoint the lens cannot unproject, because dropping it
shifts every later match: a perfect registration came back 8.2257 degrees out. A comment argued that
such keypoints are real with two figures: a 78-degree lens with `k1 = -0.20` refuses about 4% of its
frame, and a 100-degree one with `k1 = -0.35` refuses 38.8%. The second is wrong. It is 66.8%, at any
frame size, and nothing could fail on it.

## Decision

- 38.8% is withdrawn. The figures are 4.5% and 66.8%.
- **A figure this repository publishes is asserted where it is produced.**
  `Unproject.TheTwoLensesTheEngineCitesRefuseTheFractionsItCites` holds both to half a point, 2.95
  times their spread across frame sizes and a fifty-sixth of the error it caught. Writing this
  retraction made three wrong figures of its own: those two multiples, first given as "four times"
  and "a tenth" without dividing, and the half-pixel offset above. That is the argument for a test.

## Consequences

- No dataset rendered here reaches the refused row. The renderer refuses a frame with a pixel that
  has no ray, so its lens answers every pixel centre, whatever the distortion. On a 66 by 50 degree
  lens the first centre goes at `k1 = -0.2334` and the frame's corner, where a keypoint at (0, 0) is
  read, at -0.23178. Only a lens between the two could reach it.
- Both lenses are needed. Swapping `fx` and `fy` leaves the wider at 66.7552% and moves the other
  from 4.4740% to 3.3854%.

## Rejected alternative

**Correct the number and say nothing.** It is the whole argument for the row's flag, so it is
published whichever file it sits in. **Argue without figures.** "A wide phone lens refuses 4.5% of
its frame" is an argument, and "some lenses refuse some pixels" is not.
