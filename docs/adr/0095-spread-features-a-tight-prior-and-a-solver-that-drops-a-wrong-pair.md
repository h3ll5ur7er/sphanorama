# 0095 — Spread features, a tight prior, and a solver that drops a wrong pair

**Status:** accepted; supersedes [0067](0067-a-device-keeps-its-lens-and-a-fit-must-beat-it.md); amends
[0052](0052-opencv-enters-the-core-behind-a-build-flag.md),
[0065](0065-refine-solves-rotations-and-passes-the-lens-through.md) and
[0066](0066-refine-fits-the-focal-length-from-the-ring.md)

## Context

`whole_capture_test.cpp` captures drawn rooms over a whole sphere and measures how far each frame ends up
from where it was. Three things went wrong in them.

- ORB kept the 500 strongest corners, and one poster could hold them all. A sparse office placed 12 of its
  32 frames.
- A pair could be 45 degrees from the sensor. Two copies of a picture, one cell apart, are 36.
- One pair 12 degrees wrong moved the worst frame of a sphere from 0.2 degrees to 5.
- With the phone held 20 cm out, the fitted focal length was 1.12 times the true one, and a phone was to
  keep it for its next capture.

## Decision

1. **ORB's features are spread over the frame.** A lower threshold finds faint corners, and the 500 kept are
   shared between the cells of a grid. The count and the memory are the same.
2. **A pair more than 15 degrees from the sensor is refused.** That is under half a cell, and over what a
   sensor, a guessed lens and an arm's length put a right pair out by.
3. **The solver leaves out a pair the others contradict,** one at a time, and solves again. A pair is judged by
   how far it is from a solve made without it. At most one in ten goes, and `pairsLeftOut` counts them.
4. **A pair nothing checks stays.** It may be all that joins two pieces, or be in a loop that does not close
   without saying where.
5. **The focal length fitted is a scale for this capture,** `focalScale`. It takes up the arm's length as well
   as a lens guessed wrong, so a device keeps no lens and every capture starts from the guess.

## Consequences

- The office places 29 of 32 frames, and no wrong pair is left in any of the rooms.
- Finding the features takes about 25 ms longer for a frame full of texture, on a desktop.
- A compass that swings more than 15 degrees between two neighbouring cells costs their pair.
- A wrong pair on a chain, or in a loop nothing crosses, still bends the sphere.

## Rejected alternative

**Leave out the pair the solve leaves worst.** A heavy wrong pair bends its neighbours instead of itself. Tried
on the furnished room, this took out five right pairs, cut a frame loose, and left it 11 degrees out.
