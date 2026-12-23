# 0095 — Spread features, a tight prior, and a solver that drops a wrong pair

**Status:** accepted; supersedes [0067](0067-a-device-keeps-its-lens-and-a-fit-must-beat-it.md); amends
[0052](0052-opencv-enters-the-core-behind-a-build-flag.md),
[0056](0056-accepted-is-a-weak-edge-not-a-refusal.md),
[0064](0064-the-solver-chooses-each-pieces-gauge-every-sweep.md),
[0065](0065-refine-solves-rotations-and-passes-the-lens-through.md) and
[0066](0066-refine-fits-the-focal-length-from-the-ring.md)

## Context

`whole_capture_test.cpp` captures drawn rooms over a whole sphere and measures how far each frame is out.

- ORB kept the 500 strongest corners, often all on one poster. A sparse office placed 12 of 32 frames.
- A pair could be 45 degrees from the sensor. Two copies of a picture a cell apart are 36.
- One pair 12 degrees wrong moved the worst frame from 0.2 degrees to 5.
- With the phone held 20 cm out, the fitted focal length was 1.12 times the true one.

## Decision

1. **ORB's features are spread over the frame.** The 500 kept are shared between the cells of a grid.
2. **A pair more than 15 degrees from the sensor is refused.** That is under half a cell, and over what a
   sensor, a guessed lens and an arm's length put a right pair out by.
3. **A match agrees within 0.35 degrees,** whatever the frame's size.
4. **A pair counts for what its matches fix:** how many they are and how far they spread, up to five
   matches' worth, since a wrong lens puts every match out alike.
5. **The solver leaves out a pair the others contradict,** one at a time, and solves again. A pair is judged by
   how far it is from a solve made without it. At most one in ten goes, and `pairsLeftOut` counts them.
6. **A pair nothing checks stays.** It may be all that joins two pieces.
7. **The focal length fitted is a scale for this capture,** `focalScale`. It takes up the arm's length too,
   so a device keeps no lens.

## Consequences

- The office places 29 frames, and no wrong pair is accepted in any of the rooms.
- Finding features takes up to 25 ms longer a frame.
- A compass that swings more than 15 degrees between neighbouring cells costs their pair.
- A wrong pair on a chain, or in a loop nothing crosses, still bends the sphere.

## Rejected alternative

**Leave out the pair the solve leaves worst.** A heavy wrong pair bends its neighbours instead of itself. In the
furnished room this took out five right pairs and left a frame 11 degrees out.
