# 0061 — The half-pixel convention gap is measured, and kept until its cost can be paid

**Status:** accepted

## Context

`camera_model` puts a pixel's centre at a half-integer and OpenCV's keypoints put it at an integer.
`ReadBearings` passes keypoints through, so every bearing is of a point (-0.5, -0.5) pixels away. On
the accuracy dataset's lens, 640 by 480 at 66 by 50 degrees, `fx` 492.757 and `fy` 514.682:

- a bearing moves 0.0805 degrees at the centre and 0.0494 at a corner;
- a fitted rotation absorbs most of that. Over every pixel centre both frames see after 30 degrees
  about `y`, 160,000 of them, the error left at each shift is:

  | -0.50 | -0.25 | +0.00, today | +0.25 | +0.50, exact |
  | ----- | ----- | ------------ | ----- | ------------ |
  | 0.021008° | 0.015752° | 0.010498° | 0.005248° | 0.000000° |

  On the committed 48 by 36 lens, 7 degrees about `y` and 1,488 centres, it is 0.054141 degrees
  today and 0.108482 at -0.50; about `x`, 1,470 centres and 0.027560.

Correcting it makes five published figures of six worse, and ORB fails both of its bounds:

| detector | median, today and corrected | max, today and corrected |
| -------- | --------------------------- | ------------------------ |
| ORB | 0.1009°, 0.2929° | 0.1551°, 0.4713° |
| AKAZE | 0.0612°, 0.0562° | 0.1330°, 0.2566° |
| SIFT | 0.0239°, 0.0626° | 0.0435°, 0.1062° |

The gap runs against each detector's own localisation bias. SIFT's median is lowest near a shift of
0, ORB's near +0.25, at 0.0918 degrees, and AKAZE's at +0.50 or past it.

## Decision

Keep the gap. A correction needs a dataset whose feature positions are known, to separate the two
errors. It then moves in one commit with everything listed under "Where else the table is written" in
`registration_accuracy_test.cpp`. The shift table lives here and in the tests that assert it, and
nowhere else.

## Consequences

- The accuracy table compares detectors on equal terms. It is not yet a clean statement of how well
  a rotation is found.
- A red ORB after the correction is not a worse estimator.
- A failing shift test means this ADR is superseded, not edited.

## Rejected alternative

**Correct it and loosen the bounds.** Two gates against regression, spent on a change meant to
improve things. **Correct it and leave the suite red.** The next real failure would be invisible.
**Move the renderer half a pixel.** The dataset would be wrong so that the engine looks right.
