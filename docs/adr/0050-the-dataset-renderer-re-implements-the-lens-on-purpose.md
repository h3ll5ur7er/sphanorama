# 0050 — The dataset renderer re-implements the lens on purpose, and numpy arrives in a group

**Status:** accepted; accuracy is measured in a photograph rather than its procedural panorama since
[0059](0059-the-measurement-is-made-in-a-photograph.md)

## Context

Scoring registration needs frames whose rotations are known. The core's `camera_model` already has
the projection, but a dataset rendered through the code under test hides any error the two share: a
wrong convention would render wrong, register wrong in the compensating way, and score perfect.
Rendering is also per-pixel work, and the checkers use the standard library alone (ADR 0048).

## Decision

- `tools/synth_dataset.py` implements the lens, its inverse, rotations and the panorama mapping.
- It is a close port of the core, not an independent derivation. Agreement means something because
  both suites assert the same hand-worked decimals, derived from neither. One point misses a sign
  error in another quadrant, so the distortion is pinned at fifteen points over five lens families.
- A port is complete or not attempted. Ported without the core's fold guards, the inverse answered
  468 of 3,072 pixels with invented directions, and a round trip cannot see that.
- A lens is refused if `unproject` finds no ray at any pixel centre. A sampled whole-lens test was
  deleted: it passed `k1 = -1, k2 = 0.3`, where 48,108 of 307,200 pixels have no ray, and refused
  `k1 = 2, k2 = -1`, where all have one.
- numpy lives in the opt-in `datasets` group. Frames are binary P6 beside a `truth.json`.

## Consequences

- Tolerances are in degrees. One written in colour components let a render 0.086 degrees out pass.
- `k1 = -0.28` alone folds inside a 66 by 50 degree frame: the lens reaches a distorted radius of
  0.7275 and the corner sits at 0.8104. The positive `k2` of a real calibration moves the fold out.
- A frame costs about 430 MiB and 11 seconds a megapixel, so this is a 640 by 480 tool.
- Noise, blur, rolling-shutter skew, exposure ramps, bursts and movers are not rendered. Each is a
  step of its own.

## Rejected alternative

**Call `camera_model` through a binding.** One implementation, and the shared error cancels.
**numpy in `dependencies`.** A 16 MB wheel in every CI job for one step.
**OpenCV's `cv2.projectPoints`.** A second large dependency, whose inverse is wrong on a wide lens
(ADR 0046).
