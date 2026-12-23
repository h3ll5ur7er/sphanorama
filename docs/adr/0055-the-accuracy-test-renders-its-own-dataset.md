# 0055 — The accuracy test renders its own dataset and skips without the generator

**Status:** accepted

## Context

Phase 2's number needs frames large enough for a detector to find features in, and the committed
`synthetic-ring-4` is 48 by 36. ADR 0053 allows a committed format fixture and not a committed
measurement dataset. It also rejected generating at build time, because a checkout without `uv` would
not build.

## Decision

- An accuracy test renders its own dataset when it runs. It calls `tools/synth_dataset.py` through
  `uv` and the `datasets` group, writes into a temporary directory, reads it with the loader,
  measures, and deletes it.
- It runs the generator as a program. A C++ copy inside the test would be the shared code that ADR
  0050 exists to prevent.
- Without `uv`, the group or the network the test skips, and says what was missing. A skipped
  measurement is not a passing one, so with
  `SPHANORAMA_REQUIRE_ACCURACY=1`, which the gate sets, it fails instead.

## Consequences

- The measurement is slow for a unit test: four to six seconds a detector, most of it rendering.
- The number of frames and their size are in the test. The field of view, 66 by 50 degrees, is a
  default of the generator, so a change to one line of Python moves every accuracy figure.

## Rejected alternative

**Render once for the whole suite.** Faster, and it joins three cases through a directory that
outlives them, so one can pass because of what another left behind.
**Commit a larger dataset.** The C++ would go on passing against bytes that no writer produces any
more.
