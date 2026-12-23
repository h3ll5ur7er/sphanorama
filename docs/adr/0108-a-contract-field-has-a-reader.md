# 0108 — A contract field has somebody who fills it and somebody who reads it

**Status:** accepted; extends [0089](0089-contracts-declare-only-what-is-called.md)

## Context

[ADR 0089](0089-contracts-declare-only-what-is-called.md) took out the methods that nothing calls. The types
kept the same kind of thing. Some fields were never filled, such as the tiles of a panorama. Some were filled
and never read, such as whether the camera has a torch. One was not what it said: `coveredSolidAngleFraction`
was the number of finished cells over the number of all cells, and no angle.

## Decision

**The rule for methods holds for fields and for the values of an enum:** something that ships fills it, and
something that ships reads it. A test is neither.

Gone by that rule:

- `CaptureGuidance.stability`, and with it `IPoseEngine::Stability`. It was to say when a burst may fire. The
  dwell (ADR [0043](0043-the-dwell-that-fires-a-burst-is-the-cores.md)) says that now, and counts the
  time a cell is held.
- `CoverageState.coveredSolidAngleFraction` and `underOverlapped`.
- `BuildProgress.tilesReady` and `tilesTotal`, `PanoramaRef.tileSize` and `tiles`.
- The build stages for exposure, ghosts, seams and blending.
- `CameraCapabilities.supportsTorch`.

What a solve says of itself in `GlobalSolution` stays, though mostly tests read it. The accuracy tests are its
reader: they are how a change to the solver is judged.

## Consequences

- The core no longer works out, for every reading of the sensor, a number that nobody looked at.
- A full-size build, when it comes, adds its stages and tiles in the commits that make them.
- The page names each stage in words, and the type check now fails if one is missing.

## Rejected alternative

**Keep the stages and tiles, because phase 2 needs them.** It will need something, and the shape is a guess
until then. ADR 0089 names three contracts that were drawn ahead of their code, and each changed when it came.
