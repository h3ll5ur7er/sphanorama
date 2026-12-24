# 0108 — A contract field has somebody who fills it and somebody who reads it

**Status:** accepted; extends [0089](0089-contracts-declare-only-what-is-called.md), amends
[0016](0016-pose-state-is-a-value-the-manager-owns.md),
[0025](0025-a-sample-says-whether-its-rate-was-measured.md) and
[0044](0044-a-capture-needs-a-motion-sensor.md)

## Context

[ADR 0089](0089-contracts-declare-only-what-is-called.md) took out the methods that nothing calls. The types
kept the same kind of thing. Some fields were never filled, such as the tiles of a panorama. Some were filled
and never read, such as whether the camera has a torch. The acceleration in every sensor sample was a zero
that somebody could take for a reading.

## Decision

**A field, or a value of an enum, comes into a contract with the code that fills it and the code that reads
it.** Both ship; a test is neither.

Gone by that rule:

- `CaptureGuidance.stability`, and with it `IPoseEngine::Stability`. The dwell (ADR
  [0043](0043-the-dwell-that-fires-a-burst-is-the-cores.md)) says when a burst may fire.
- From `ImuSample` the acceleration and the magnetometer, from `PoseSample` `visuallyCorrected`.
- `PoseMode`, and with it the mode and the capability that a `PoseState` carried. `Initial` takes nothing.
- `CoverageState.coveredSolidAngleFraction` and `underOverlapped`, `BuildProgress.tilesReady` and
  `tilesTotal`, `PanoramaRef.tileSize` and `tiles`, `CameraCapabilities.supportsTorch`.
- The build stages for exposure, ghosts, seams and blending.

What stays, though nothing that ships fills it or reads it:

- **What a match and a solve say of themselves,** in `PairwiseResult` and `GlobalSolution`. The accuracy tests
  read it, and they are how a change to the solver is judged.
- **The lens's distortion and rolling shutter** in `Intrinsics`. No browser reports them, but the camera model
  works them in (ADR [0046](0046-the-lens-is-a-utility-and-an-uninvertible-pixel-is-refused.md)), and the
  drawn rooms have them.
- **What a caller can ask for and is refused:** the other values of `TessellationStrategy`, `QualityTier` and
  `Projection`. A refusal is an answer.
- **`CapturePlanSpec.motion`.** The documents on people's phones hold it.

## Consequences

- A sensor sample crosses into the core as 11 numbers and not 18, in a layout with a new number.
- A full-size build, when it comes, adds its stages and tiles in the commits that make them.
- The page names each stage in words, and the type check fails if one is missing.
- No check holds the rule. A script by name finds too much that is fine.

## Rejected alternative

**Keep the stages and tiles, because phase 2 needs them.** It will need something, and the shape is a guess
until then. ADR 0089 names three contracts that were drawn ahead of their code, and each changed when it came.
