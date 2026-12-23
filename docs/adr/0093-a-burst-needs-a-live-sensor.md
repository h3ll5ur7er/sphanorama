# 0093 — A burst needs a live sensor, and a refused spill is said

**Status:** accepted

## Context

A pose keeps its confidence after the sensor behind it stops. The dwell already refused to count a tick
with no reading, since the phone may have left the cell. The burst did not: it went on taking frames and
filed them on the armed cell with full confidence, wherever the phone had gone.

## Decision

A burst is armed, and each of its frames taken, only while the last reading is under 250 ms old. Older,
the arm answers `NotAimed`, and a running burst ends as it does when the camera leaves the cell
([ADR 0075](0075-a-burst-frame-is-taken-only-on-its-cell.md)): `TooFast`, and nothing it took is kept.

A sensor reports every 16 ms or so, and the pose engine calls the same gap a stall. The bound has to be
shorter than a burst, about 470 ms, or it never acts.

## Consequences

- A phone on a tripod may report nothing for a while, as some browsers send an orientation only when it
  has changed. Its bursts are then dropped. The dwell, which counts only readings, already hardly fires
  there. The bound has not been tried on a phone.

## Rejected

- **Lowering the pose's confidence as it ages.** The planner, the dwell and the solve read that number
  too, and each would need its own idea of how old is too old.
