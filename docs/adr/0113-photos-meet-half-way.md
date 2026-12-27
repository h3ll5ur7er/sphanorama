# 0113 — Where two photos show a thing apart, they meet half way

**Status:** accepted; amends [0068](0068-a-preview-is-composed-from-the-frames-it-is-handed.md) and
[0111](0111-a-preview-is-evened-out-and-its-photos-fade.md)

## Context

Photos from a phone in a hand are taken from different places. However well they are turned, a shelf lies in one
photo a degree or two beside where the next has it, and the picture is cut there. In the real capture of ADR 0112
that is 1.7 degrees at a border, as a mean, and nothing that turns whole photos gets under 1.1.

## Decision

**Each photo is shifted, direction by direction, so that the photos which match there show a thing in one place.** In
every direction the shifts are the ones that bring all matched pairs together best, each photo holding its own place by
how near its middle the thing is, as for the light (ADR 0111). So where one photo fades into the next both show the
thing in the same place, a third one that has matched nothing has no say in it, and in a photo's own middle nothing
moves.

How far apart two photos have a thing is known at their matches. Between those it is a weighted mean, where a
match five degrees away counts for a quarter, and a photo holds its place with a fifth of a match. With
less the borders come out a little better, and the picture begins to fold over.

**What two photos have more than 4 degrees apart is two things,** and is not brought together. The solve keeps a wrong
pair that nothing contradicts, and bending two cupboard doors onto each other tears the kitchen.

**`GlobalSolution` carries the matches it was solved from** (`matched`), which is a change of contract. The solver
knows which pairs it believes, and the painter must not guess.

`SharedPlaces` works the shifts out on a grid of 4 degrees, inside the composition engine.

## Consequences

| How far the room jumps at a border | Turned only | Shifted too |
| --- | --- | --- |
| Real capture: mean, median | 1.7°, 1.5° | 0.6°, 0.2° |
| Furnished room, 25 cm out, sensor 3° out: nine in ten | 1.7° | 0.3° |
| Bare office, 25 cm out, sensor 3° out: nine in ten | 4.6° | 4.5° |

- It helps where two photos match, and not where nothing does: a wall without a mark, or one whose parts all look
  alike.
- A straight edge near the phone can come out slightly curved between two photos. It was cut before.
- A thing in front of another moves with it where both are within a few degrees. A thin thing near the phone can
  still show twice.
- Painting takes nearly a quarter more work.

## Rejected alternatives

- **The mean of what all photos there say,** without solving for it. A third photo that had matched neither of two kept
  them up to a third of the way apart, and the furnished room's borders came out twice as far apart.
- **A seam led round what does not agree.** It hides a cut where there is a plain wall to hide it in, and these
  photos disagree along the whole border. It may still come on top.
- **Handing the matches to the painter beside the solution.** Then a caller has to know which pairs were believed.
