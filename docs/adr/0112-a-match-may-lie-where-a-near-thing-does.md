# 0112 — A match may lie where a near thing does

**Status:** accepted; amends [0056](0056-accepted-is-a-weak-edge-not-a-refusal.md), [0095](0095-spread-features-a-tight-prior-and-a-solver-that-drops-a-wrong-pair.md)
and [0110](0110-the-sensor-is-a-witness-between-neighbours.md), and takes up what the latter rejected

## Context

We have a first recording of a real capture: 32 photos of a furnished room, the phone held in the hand. Of the 90
pairs of photos that overlap, 32 were matched, many by eight or ten points, so the photos fell into 9 pieces.
The same thing lay 3.2 degrees apart where two photos met, as a mean over the borders.

It is not for want of things to match. A phone in a hand is carried along as it turns, and between two photos
most of such a room moves by one to three degrees beside the rest. We let a match be 0.35 degrees off, which fits
a tripod. So of every pair we kept the few things that lie at one distance, and most pairs had too few.

## Decision

1. **A match may be 3 degrees off, or six times what the others are, whichever is less.** Never less than the 0.35.
   So where the photos do agree, a wrong match two degrees off is still a wrong one. The search looks for the turn
   that the matches fit best, not the one that the most fit at all.
2. **1250 points a photo,** and not 500.
3. **A match is looked for where the sensor allows one,** as far as a pair may turn at all, and it has to be the
   nearest both ways. The ratio test can be laxer for it: 0.8, and not 0.75.
4. **A pair is accepted when a third of its matches agree,** and not a fifth. What is matched wrongly in a picture
   with one busy spot lies close together, and a wide gate takes that for agreement: a quarter of the matches did so
   between two pictures of a browser's made-up camera. Of the pairs in the real room the worst has two in five.
5. **A pair counts for half as much at the most.** All its matches are off alike where the phone moved, and by
   more than before.

## Consequences

| | Before | After |
| --- | --- | --- |
| Real capture: pairs matched, pieces | 32 of 90, 9 | 56 of 90, 3 |
| Real capture: mean step at a border | 3.2° | 1.6° |
| Bare office, 25 cm out: pairs, pieces | 22 of 90, 13 | 29 of 90, 8 |
| A ring without an arm: median, worst | 0.042°, 0.168° | 0.031°, 0.060° |

The steps in the real capture are measured by 15,600 matches of another, slower matcher that knows nothing of ours.

- Building a sphere of 38 photos takes a fifth more work: matching half as much again, finding the points a tenth
  more. The longest single step is a tenth longer.
- What is left at the borders is the arm's, and no turn takes it back. ADR 0113 does.

The recording shows somebody's home, so it is not in this repository, and no test can say when these figures
get worse. Drawn rooms with an arm stand in for it.

## Rejected alternatives

- **Solving for all matches of all pairs at once,** after the pairs. By itself it brought the steps down to 1.3
  degrees. With ADR 0113 it made no difference, and it made the worst borders of the drawn rooms twice as bad.
- **Solving for where the phone was too.** Nothing needs it while the picture has one point of view, and in a room
  that is almost bare too little matches to say.
