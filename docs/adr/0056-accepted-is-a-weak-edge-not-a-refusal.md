# 0056 — `accepted` says a minority backs the answer, and a refusal says there is no answer

**Status:** accepted; amended by [0112](0112-a-match-may-lie-where-a-near-thing-does.md); narrowed by
[0065](0065-refine-solves-rotations-and-passes-the-lens-through.md), whose `Refine` leaves an
unaccepted pair out rather than weighing it weakly; amended by [0095](0095-spread-features-a-tight-prior-and-a-solver-that-drops-a-wrong-pair.md),
under which a match agrees within 0.35 degrees rather than three pixels, and two matches are drawn at a
time rather than three

## Context

`PairwiseResult::accepted` had no stated meaning, and was set from the count that already decides a
refusal, so it was true on every answer. An answer existing and an answer being well supported do
come apart. On a twelve-frame checkerboard ring ORB fails three pairs of eleven. Two return a
rotation, with 20 matches of 141 and 13 of 154 behind it, and the third returns nothing. The true
rotation has no more to show: 19 of 141, 13 of 154 and 11 of 128. The scene repeats, so most matches
are wrong.

## Decision

- A **refusal**, `RegistrationFailed`, says these frames do not go together: too few matches, or no
  rotation that `kMinimumCorrespondences` of them agree on.
- **`accepted == false`** says a rotation was found and a minority backs it. A caller may read it, and
  a solve should weigh it lightly or not at all.
- `accepted` needs that same count, which every answer has, and `kInlierFraction`, 0.2, of the
  matches. A wrong match falls inside the three-pixel radius about once in 10,000, so any share is
  structure. The gate is not the middle of the 0.08 to 0.38 measured, which the next dataset moves.
- `correspondences` is reported beside `inliers`, so a caller can judge the share for itself.

## Consequences

- A detector that declined every pair would score a perfect zero, so the accuracy test also counts
  the pairs that registered.
- `kInlierFraction` also sizes the RANSAC search, at a cubic cost: 574 draws and about 20 ms a call
  at 0.2, 4.6 million draws and 15 seconds at 0.01.
- A half-turn alias gathers a real minority. The prior's bound excludes it, not this gate.
- The counts under the true rotation came from a probe that is not in the tree, so no test
  reproduces them.

## Rejected alternative

**Refuse the pairs a minority backs.** The two answers are right to a tenth of a degree. Whether a
weak pair is worth using depends on the rest of the graph, which the engine cannot see, so it
reports the strength and the caller decides.
