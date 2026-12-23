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
`NotAimed`, and a running burst is dropped with `SensorSilent`, also if the readings have come back. The
pose engine calls the same gap a stall, and a longer bound would outlast a burst. It is not `TooFast`,
because a phone lying still can fall silent, and must not be told that it moved.

**One photo is written a tick, and the session document after the last.** Two rules follow, so that a tab
killed at any moment leaves a capture that resumes:

- the document names no photo that has not been offered to the disk;
- a photo that reached the disk is deleted only once no document names it. A retake that cannot be written
  down is refused and keeps its photos. One that adds to a full cell pushes the worst photos out of it: the
  document goes on naming those until the new ones are on the disk.

The tick that says `SphereDone`, one that fails, `End` and a retake write everything at once. `End` also
offers what the disk had refused once more, and gives up what it refuses again: that cell has its older
photos back, or is open on a resume.

**Guidance says how saving goes:** `Saved`, `Saving` or `NotSaving`. A refused write is tried again every
five seconds.

**`Resume` asks the store for each photo** and reopens the cells that have none. A store that cannot
answer reopens nothing.

## Consequences

- The page keeps ticking while guidance says `Saving`, and says so when it is `NotSaving`. That goes on
  after the capture has stopped, for a page out of sight and a complete sphere too: with the last tick
  goes the last chance to save. It needs neither a camera nor a paint.
- A tab killed within a few ticks of `CellDone` loses that cell. A build waits until those ticks are over,
  since it reads the document. A pick made in them does not find the cell yet.
- A phone on a tripod may report nothing for a while, since some browsers send an orientation only when
  it has changed. Its bursts are then dropped.
- Neither bound has been tried on a phone.

## Rejected

- **Lowering the pose's confidence as it ages.** The planner and the solve read that number too.
- **Failing the tick on a refused write.** The cell is captured, and a build in this tab has its photos.
