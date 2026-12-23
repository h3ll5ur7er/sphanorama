# 0105 — The arrow leads on from a finished cell

**Status:** accepted; extends [0028](0028-markers-are-drawn-in-the-box-the-video-is-painted-in.md) and
[0041](0041-aim-decides-which-cell-a-burst-belongs-to.md); extended by
[0106](0106-a-retake-opens-its-cell-until-a-burst-fills-it.md)

## Context

Guidance names the cell the camera is in, whether or not that cell has its photos, so that the target does
not move under a still phone (ADR 0041). The arrow showed the way to that cell alone, and never to one
that has its photos (ADR 0028). So after each cell there was no arrow: the next cell is outside the
picture, and nothing said which way it is until the camera had left the one it was in.

## Decision

Once the cell that guidance names has its photos, the arrow points at the nearest cell that has none.

- Nearest by the angle between directions, which is how `Locate` chooses once the camera leaves the cell.
  Following the arrow therefore makes guidance name the cell it pointed at.
- `CoverageState.holes` says which cells have none. The page adds no rule about what counts as done.
- There is no arrow when that cell's ring is on the screen, nor when no cell is left. A ring in the part of
  the frame that the window crops away is not on the screen.
- While the camera stays in one cell, the arrow stays with the cell it chose. Two can be as near as each
  other, and a trembling hand would turn the arrow back and forth.

## Consequences

- `targetNode`, the line of text and the cell a burst goes to are as they were.
- The rule is now written twice, in the core and in the page: the nearest, and before that the nearest of the
  cells asked for again (ADR 0106). One with more to it, for example along a ring, needs the field turned down
  below.

## Rejected alternatives

**A `nextNode` in `CaptureGuidance`.** It would keep the rule in one place. It costs a contract change and a
field on every tick, for an answer the page can already read off the plan and the coverage.

**Have `Locate` name the next cell as soon as one is done.** ADR 0027 did, and the target then moved while the
phone was still, which put photos in the wrong cells.
