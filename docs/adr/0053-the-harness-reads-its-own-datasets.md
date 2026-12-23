# 0053 — The harness reads its own datasets, against a fixture its own writer produced

**Status:** accepted; extends the exception boundary of
[0052](0052-opencv-enters-the-core-behind-a-build-flag.md)

## Context

`tools/synth_dataset.py` writes frames and their true rotations (ADR 0050), and `rotation_scoring`
says how wrong a set of rotations is (ADR 0049). Nothing in C++ read a dataset, so the number Phase 2
ends on could not be computed.

## Decision

- `core/test/support/synthetic_dataset` reads a dataset into a frame store: the lens, each frame and
  the rotation it was taken at.
- It changes nothing. The lens is handed over unexamined, since checking it against our projection
  would rejoin what ADR 0050 keeps apart. A quaternion keeps the sign the file spells.
- A file that is nearly right is refused, one with bytes to spare included. So is any rotation
  convention but the exact text expected: a dataset written the other way round loads and scores
  cleanly, wrong by an inverse. The other conventions are read past, unchecked.
- `core/test/data/synthetic-ring-4`, four 48 by 36 frames, is committed as a format fixture, so the
  loader is checked against bytes its writer wrote and not its author's idea of the format. A
  measurement dataset may not be committed: it is megabytes, and a snapshot of a generator that moves.
- JSON is read by `cv::FileStorage`. Registration is the only user and already needs OpenCV.
- The loader and its tests compile with `-fexceptions`, because OpenCV reports failure by throwing,
  and the loader turns that into a `Result`. No test inherits the core's `-fno-exceptions`, so the
  flag is insurance.

## Consequences

- The format is written in two languages and changes in both. The generator's suite re-renders the
  fixture and compares every byte, so a change fails there first, and in C++ once the fixture is
  regenerated. A numpy release that moves a pixel fails it too, and the answer is to regenerate.
- The frames belong to the caller, who must `Forget` each.

## Rejected alternative

**Generate the fixture at build time.** The native tests would not build without `uv` and numpy.
Generating at test time is a third way, taken for measurements by ADR 0055.
**A JSON parser of our own.** A second parser to get wrong, for a build that has no use for it.
