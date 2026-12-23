# 0059 — The measurement is made in a photograph, and the photograph says where it came from

**Status:** accepted; the checker that enforced the record is retired by
[0090](0090-six-checkers-are-retired.md)

## Context

The accuracy ring was rendered from a checkerboard. A checkerboard is periodic, so a match onto the
wrong square is agreed on by as many neighbours as the right one, and it is sharper than anything a
lens sees. A photograph is not, but a picture with no author, licence or origin has to be deleted
later, with everything measured in it. ADR 0053's rule against committed measurement datasets does
not reach it: at 179 KB it is small, and it is an input that should stay fixed.

## Decision

- Accuracy is measured in `core/test/data/panoramas/small_hangar_01_1k.jpg`, CC0, copied byte for
  byte from `google/model-viewer`. A record beside it names the work, author, licence, source and
  digest.
- It is never re-encoded, because a digest is only checkable while the bytes are the publisher's.
- Pillow reads it, in the `datasets` group (ADR 0050).
- The checkerboard stays for the test of a weakly backed answer (ADR 0056). In the photograph, over
  165 combinations of pair, detector and prior error, the lowest share of agreeing matches is 0.652.

## Consequences

- All three detectors register all eleven pairs, with medians of 0.024 degrees (SIFT), 0.061 (AKAZE)
  and 0.101 (ORB). The checkerboard's figures, true of that world and replaced by these, were:

  | detector | pairs | median | mean | max |
  | -------- | ----- | ------ | ---- | --- |
  | AKAZE | 11 of 11 | 0.063° | 0.085° | 0.204° |
  | SIFT | 11 of 11 | 0.097° | 0.092° | 0.147° |
  | ORB | 8 of 11 | 0.068° | 0.095° | 0.219° |

- The frames are soft: 2.84 pixels a degree in the panorama, stretched about 3.4 times.
- A dataset's bytes now depend on a JPEG decoder. `synthetic-ring-4` comes from the checkerboard and
  does not.

## Rejected alternative

**Convert it to P6 and add no dependency.** The record would vouch for our conversion, not for the
published work, and the file would be 1.5 MB. **A larger or richer panorama.** Of four repositories,
every candidate whose licence was stated beside the file was this size. **Shoot our own.** The better
answer, and still open.
