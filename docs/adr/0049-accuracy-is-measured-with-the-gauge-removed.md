# 0049 — Accuracy is measured with the gauge removed, and the median is the number

**Status:** accepted; the eigensolver it chose moved into `core/src/utilities/quaternion_average` by
[0062](0062-the-rotation-solver-is-a-utility-and-the-eigensolver-moves-into-the-core.md)

## Context

Phase 2 ends on a median registration error, and nobody had said what error means. A panorama is
built from how frames sit relative to each other, so its world frame is arbitrary: turn every frame
by one common rotation, the gauge, and it is the same panorama. Compared frame by frame, a perfect
reconstruction facing 30 degrees away reads 30 degrees wrong on every frame, as a broken one would.

## Decision

- Find the common rotation that best carries the estimates onto the truth, remove it, and report the
  angle left on each frame. Best is Markley's chordal average, in which `q` and `-q` count the same.
- The headline is the median, with the mean and the maximum beside it.
- Cyclic Jacobi finds that average, not power iteration. On sets of unrelated rotations, 5,000 at
  each size, power iteration used up 200 iterations 4.8% of the time at 4 frames, 13.9% at 12, 29.6%
  at 32 and 45.6% at 60, a real sphere's size. With half the set exact it was 1.9% at worst. Jacobi
  does not depend on the gap between eigenvalues: typically four sweeps and rarely six, of 24
  allowed. A first, smaller run published five sweeps everywhere, and was wrong.
- It is test support, `core/test/support/rotation_scoring`, since nothing shipped reads it.

## Consequences

- One frame always scores zero, and two share their error evenly, so a dataset needs frames that
  overlap. Two frames exactly a half turn out have no single best alignment, and the score says so.
- The median is steadier than the mean and not immune, since a bad frame drags the alignment of all.
  One frame turned 120 degrees moves it 6.59 degrees at 9 frames, 1.68 at 31 and 0.83 at 61.
- The score is relative. It says nothing about heading or level.

## Rejected alternative

**Score consecutive pairs.** It needs no alignment, and it hides drift: pairs right to 0.1 degrees
can close a loop 5 degrees out. **Pin the first frame to its truth.** Its error then lands on every
other frame. **An SVD.** It needs OpenCV for forty lines of Jacobi.
