# 0112 — A match may lie where a near thing does

**Status:** accepted; amends [0056](0056-accepted-is-a-weak-edge-not-a-refusal.md),
[0095](0095-spread-features-a-tight-prior-and-a-solver-that-drops-a-wrong-pair.md) and
[0110](0110-the-sensor-is-a-witness-between-neighbours.md), and takes up what the last one rejected

## Context

We have a first recording of a real capture: 32 photos of a furnished room, the phone held in the hand. Of the 90
pairs of photos that overlap, 32 were matched, many by eight or ten points, so the photos fell into 9 pieces.
The same thing lay 3.2 degrees apart where two photos met, as a mean over the borders.

A phone in a hand is carried along as it turns, and between two photos most of such a room moves by one to three
degrees beside the rest. We let a match be 0.35 degrees off, which fits a tripod. So of every pair we kept the few
things that lie at one distance, and most pairs had too few.

## Decision

1. **A match may be 3 degrees off, or six times what the others are, whichever is less,** and 0.35 in any case. The
   search looks for the turn that most matches lie close to, not the one that the most fit at all.
2. **1250 points a photo,** and not 500.
3. **A match is looked for within 27 degrees of where the sensor has it,** as far as the two bounds of ADR 0110
   together turn a pair, and has to be the nearest both ways. The ratio test can be laxer for it: 0.8, not 0.75.
4. **A pair is accepted when a third of its matches agree,** not a fifth. In a picture with one busy spot wrong
   matches lie close together, and a wide gate takes that for agreement: up to a quarter of them. Of the pairs of
   the real room the worst has two in five.
5. **A pair counts for half as much at the most,** since all its matches are off alike where the phone moved. The
   sensor's turn between two neighbours counts for what it did, so for a fifth of a good pair now.
6. **A pair is left out when it is four times as far from what the others say as they are from each other once it is
   gone.** It was three times, with the pair among them. On an arm the errors of a ring add up at the link that is
   judged, and that left out 28 right pairs in 63 drawn captures.

## Consequences

| | Before | After |
| --- | --- | --- |
| Real capture: pairs matched, pieces | 32 of 90, 9 | 56 of 90, 3 |
| Real capture: mean step at a border | 3.2° | 1.7° |
| A ring without an arm, ORB: median, worst | 0.042°, 0.168° | 0.027°, 0.056° |

The steps in the real capture are measured by 15,600 matches of another, slower matcher that knows nothing of ours.
What is left of them is the arm's, and no turn takes it back. ADR 0113 does.

How many of the borders jump by more than 3 degrees, in four to twelve captures of each drawn room, with ADR 0113:

| | Before | After |
| --- | --- | --- |
| Furnished, 25 cm out | 1.3% | 0% |
| Bare office, 25 cm out | 40% | 28% |
| Office with tiles of 10 and 20 cm | 41%, 25% | 25%, 17% |
| Kitchen, all doors alike | 5% | 4% |
| Kitchen, 25 cm out, doors of 60 and 45 cm | 12%, 10% | 13%, 12% |

- **Where things look alike, one photo can lean.** In 9 of 28 tiled captures the worst photo was more than 6 degrees out,
  once 12 and once 18, and before it was 5.3 at most. In the kitchen it is 8, and was 4. A wrong pair that alone joins a photo
  on has nothing to contradict it. Asking more agreement of a pair the further it is from the sensor kept the
  photos upright, and made the borders of the tiled rooms as bad as before and the kitchen worse.
- **A kitchen from an arm's length is a little worse.** Most of what is on a door fits the next one, so such a pair has
  a majority. Twice the weight for the sensor would help there, and tears a ring open where the compass is bent by
  30 degrees.
- **AKAZE is less exact,** 0.033° to 0.041° in the ring, because a match has to be the nearest both ways. The app
  uses ORB.
- Building a sphere of 38 photos takes nearly a quarter more work, ADR 0113 included, and the longest step an eighth.
- The recording shows somebody's home, so it is not in this repository, and no test says when its figures get
  worse. Drawn rooms with an arm stand in for it.

## Rejected alternatives

- **Solving for all matches of all pairs at once,** after the pairs. By itself it brought the steps down to 1.3
  degrees. With ADR 0113 it made no difference, and the worst borders of the drawn rooms twice as bad.
- **Fewer candidates for a photo's points,** which is where most of the time goes. With four times as many as are kept,
  and not ten, the real capture's steps are twice as large.
