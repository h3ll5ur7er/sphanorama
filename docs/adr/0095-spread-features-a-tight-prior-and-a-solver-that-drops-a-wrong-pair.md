# 0095 — Spread features, a tight prior, and a solver that drops a wrong pair

**Status:** accepted; amended by [0110](0110-the-sensor-is-a-witness-between-neighbours.md) and [0112](0112-a-match-may-lie-where-a-near-thing-does.md); supersedes [0067](0067-a-device-keeps-its-lens-and-a-fit-must-beat-it.md); amends
[0056](0056-accepted-is-a-weak-edge-not-a-refusal.md),
[0064](0064-the-solver-chooses-each-pieces-gauge-every-sweep.md),
[0065](0065-refine-solves-rotations-and-passes-the-lens-through.md) and
[0066](0066-refine-fits-the-focal-length-from-the-ring.md)

## Context

`whole_capture_test.cpp` measures how far each frame of a drawn room is out.

- ORB kept the 500 strongest corners, often on one poster. An office placed 12 of 32 frames.
- A pair could be 45 degrees from the sensor. Two copies of a picture a cell apart are 36.
- One pair 12 degrees wrong moved the worst frame from 0.2 degrees to 5.
- With the phone held 20 cm out, the fitted focal length was 12% too long.

## Decision

1. **ORB's 500 features are spread over the frame,** a share to each grid cell.
2. **A pair more than 15 degrees from the sensor is refused,** under half a cell and over what sensor, lens
   and arm usually add up to.
3. **A match agrees within 0.35 degrees,** whatever the frame's size.
4. **A pair counts for what its matches fix,** by number and spread, up to five matches' worth, since a
   wrong lens puts every match out alike.
5. **After each sweep one linear solve turns all frames at once,** so light pairs settle.
6. **The solver leaves out a pair the others contradict,** judged by how far it is from a solve without
   it, and again under the lens fitted. At most one in ten goes, counted in `pairsLeftOut`.
7. **A pair nothing checks stays,** as does a loop that does not say which is wrong.
8. **The focal length fitted is a scale for this capture,** `focalScale`. It takes up the arm's length too,
   so a device keeps no lens.

## Consequences

- The office places 29 frames, and no wrong pair is accepted in any room.
- Features take up to 25 ms longer a frame.
- A solve takes five sweeps, which withdraws the counts in 0062 and 0064.
- A compass that swings over 15 degrees between neighbours costs their pair.
- A wrong pair on a chain or in an uncrossed loop still bends the sphere, as do two of a frame's four
  that agree.

## Rejected alternative

**Leave out the pair the solve leaves worst.** A heavy wrong pair bends its neighbours. In the
furnished room that dropped five right pairs and left a frame 11 degrees out.
