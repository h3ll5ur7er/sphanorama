# 0096 — A burst is ranked as a whole

**Status:** accepted; a score no longer has an `exposureAgreement`, since nothing showed it, and a contract
declares only what is read ([0089](0089-contracts-declare-only-what-is-called.md))

## Context

A frame was scored as it arrived, against the frames before it, and `Rank` sorted by those scores. The
first had nothing to disagree with, so its exposure agreed perfectly, and an odd one taken first came
out best.

Sharpness, the variance of a Laplacian, grows with the square of the exposure, and not every phone holds
that (ADR 0031). In a rendered room, a smeared frame at 1.5 times the exposure scored 1469 against 1136
for the sharp one, and was kept (`whole_capture_burst_test.cpp`). The phone's turn rate was not read.

## Decision

`Score` measures one frame: its sharpness and its mean brightness. `Rank` judges the set:

- **Sharpness** is divided by the brightness squared. A frame less than half as bright as the brightest is
  divided as if it were half, because its noise would pass for detail.
- **Exposure** is the mean difference from all the others.
- **Stillness** falls with the pose's turn rate, to a half at 0.27 rad/s. A frame with no measured rate
  counts as still as the rest are on average.

A frame with neither light nor detail in it comes last, whatever these say.

`SelectionPolicy` holds these three weights. Those for motion blur, alignment, movers and pose accuracy
go, because nothing read them.

## Consequences

- The order of capture changes nothing, except between equals.
- Each frame is read once. Scoring a retake no longer brings the cell's spilled frames back into memory,
  which ADR 0023 and ADR 0037 give as a reason. The cooling and the limit of eight stay.
- `sharpness` in a stored capture means what it did. One stored without a brightness is taken to be
  as bright as the rest are on average.
- The agreements in ADR 0031 (1.00, 1.00, 0.67, 0.78, 0.84) are what two frames at one exposure and three
  at another give. They do not show a meter settling.
- `exposureAgreement` in a score still compares with earlier frames only, for display.
- The half and the 0.27 rad/s are estimates. An exposure time would replace the second, and no camera port
  reports one.

## Rejected alternative

**Divide by the brightness in `Score`.** The limit for dark frames would be a fixed level, and in a dim room
every frame is below it. New scores would also not compare with stored ones.

**Scale the sharpness by the stillness.** A frame that came out sharp in a turn then loses to one that is
mostly noise.
