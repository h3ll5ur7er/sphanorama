# 0057 — The first accuracy figures measured the prior, and the retraction lives here

**Status:** accepted

## Context

The roadmap's first accuracy table gave medians of 0.063 degrees for AKAZE, 0.099 for ORB and 0.124
for SIFT. **Those figures are withdrawn.** The harness handed `EstimatePairwise` the true step as its
sensor prior, and the fit starts its search from the prior, so the answer was right before a pixel
was read. Replacing the whole estimator with `return the prior` scored 0.0000 for every detector, and
on 31 steps of 33 the real search had never beaten the prior. The table measured how good the prior
was.

With the prior three degrees out, ORB's and SIFT's medians moved and AKAZE's did not at three digits.
ORB also fell from eleven registered pairs to eight. That is not evidence of the fault: it came from
ADR 0056's new meaning of `accepted`, in the same change.

The roadmap then grew a paragraph above the new table about a table no longer there.

## Decision

A withdrawn measurement is recorded in an ADR: the figures, how they were made and how the fault
showed. The document that carried them keeps the live figure and a pointer. That holds wherever the
figure was published, a source comment included.

## Consequences

- A document gets shorter when a figure in it is corrected, and says only what is true now.
- The retraction is one link away. Somebody checking a claim will follow it, and somebody planning
  work need not read it.
- Every accuracy harness puts its priors three degrees out, and a test asserts that they are.

## Rejected alternative

**Leave the retraction beside the table.** Nobody could miss it there, and whoever quoted a figure
would have just read that an earlier one was false. But a roadmap is read to decide what to do next,
and it would grow by a paragraph with every correction.
