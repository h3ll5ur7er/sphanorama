# 0110 — The sensor is a witness between neighbours

**Status:** accepted; amended by [0112](0112-a-match-may-lie-where-a-near-thing-does.md); amends [0066](0066-refine-fits-the-focal-length-from-the-ring.md) and
[0095](0095-spread-features-a-tight-prior-and-a-solver-that-drops-a-wrong-pair.md)

## Context

The first sphere from a real phone showed the same things twice, 19 degrees apart. Drawn rooms do so too, with a
compass that is bent differently in each direction and a phone 25 cm out (`support/bent_compass.h`).

- **The solver left out two right pairs.** At arm's length every pair is a little out, a ring adds that up, and
  the link that is judged against the rest looks as wrong as all of them. Without it the ring opens there.
- **A photo that matched nothing** was put where the sensor had it from north, beside photos that were not.
- **The lens stayed a guess** unless the pairs said it to 0.2%, though a guess is easily 8% out.

## Decision

1. **A pair is left out only if the sensor does not take its side:** the turn between the two poses is not 6
   degrees nearer to the pair than to what the others say. The sensor can be out too, so where it kept a pair they
   are judged without it as well, and the answer that calls fewer pairs wrong is taken.
2. **The turn between two neighbours' poses joins the solve** where no chain of pairs joins them, or the pairs
   leave them 6 degrees from it. It counts for a tenth of a good pair, less where loops show the pairs to be
   exact, and less the further it is out.
3. **The lens is fitted first, to all pairs and these turns,** and the pairs are judged under it. It is taken when
   it is good to 3%.
4. **A match may be 22 degrees from the sensor in heading and 15 in tilt,** since steel does not bend gravity. At
   28 degrees lookalikes a cell apart got in.

## Consequences

The share of borders where the room jumps by more than 3 degrees, and what one in a hundred exceeds
(`support/border_steps.h`):

| Phone 25 cm out | Before | After |
| --- | --- | --- |
| Furnished room, compass bent by up to 20° | 6%, 17.8° | 0%, 2.4° |
| Bare office, sensor right | 42%, 12.0° | 5%, 4.0° |
| Bare office, compass bent by up to 20° | 38%, 15.5° | 27%, 7.3° |

- **A single ring believes the sensor about the lens.** Where the heading breaks by 10 degrees along one, it now
  tears by 11, if the phone turned about its own lens. From 15 cm out it is better than before all the same, and
  such breaks are rare since ADR 0109.
- The check for a slightly wrong lens model is gone. A distortion that nobody reports puts the lens of a weak loop
  1.6% (`k1` -0.01) to 5% (-0.03) out.
- One light pair that alone joins two parts is moved by the sensor, by up to as much as that is out.

## Rejected alternatives

- **The sensor's turns everywhere, lightly.** Where the pairs were exact it bent them by up to 2 degrees.
- **Looking for a match only where the sensor allows one.** It nearly doubled the cost of matching and put no
  photo better.
