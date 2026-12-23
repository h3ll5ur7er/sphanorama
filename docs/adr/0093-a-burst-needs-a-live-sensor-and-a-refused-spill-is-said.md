# 0093 — A burst needs a live sensor, and a refused spill is said

**Status:** accepted; amends [0023](0023-a-committed-cell-is-cooled-by-the-session.md),
[0029](0029-a-session-is-resumed-by-the-manager-that-owns-one.md) and
[0075](0075-a-burst-frame-is-taken-only-on-its-cell.md)

## Context

A pose keeps its confidence after the sensor stops. A burst went on filing frames on the armed cell
wherever the phone had gone.

A full disk refused every photo and nobody was told. A resume then came back with cells marked captured
and no photos behind them. And a finished burst wrote five photos in one tick, which stopped the page for
a fifth of a second.

## Decision

**A burst is armed, and goes on, only while readings are under 250 ms apart.** Otherwise the arm answers
`NotAimed`, and a running burst is dropped with `TooFast`, also if the readings have come back. The pose
engine calls the same gap a stall, and a longer bound would outlast a burst.

**One photo is written a tick, and the session document after the last.** Two rules follow, so that a tab
killed at any moment leaves a capture that resumes:

- the document names no photo that has not been offered to the disk;
- a photo is deleted only once no document names it. A retake that cannot be written down is refused and
  keeps its photos.

The tick that says `SphereDone`, one that fails, `End` and a retake write everything at once.

**Guidance says how saving goes:** `Saved`, `Saving` or `NotSaving`. A refused write is tried again every
five seconds.

**`Resume` asks the store for each photo** and reopens the cells that have none. A store that cannot
answer reopens nothing.

## Consequences

- The page keeps ticking while guidance says `Saving`, and says so when it is `NotSaving`.
- A tab killed within a few ticks of `CellDone` loses that cell. A build or a pick made in those ticks
  does not find it yet, since both read the document.
- A phone on a tripod may report nothing for a while, since some browsers send an orientation only when
  it has changed. Its bursts are then dropped.
- Neither bound has been tried on a phone.

## Rejected

- **Lowering the pose's confidence as it ages.** The planner and the solve read that number too.
- **Failing the tick on a refused write.** The cell is captured, and a build in this tab has its photos.
