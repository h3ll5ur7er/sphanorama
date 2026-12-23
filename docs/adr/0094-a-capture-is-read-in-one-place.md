# 0094 — A capture is read in one place

**Status:** accepted; amends [0036](0036-a-resumable-capture-is-visible-in-the-project-listing.md),
[0070](0070-a-build-reads-the-capture-and-is-paced-by-poll.md),
[0087](0087-an-export-is-a-jpeg-the-core-writes-and-tags-as-a-sphere.md) and
[0089](0089-contracts-declare-only-what-is-called.md); amended by
[0097](0097-each-capture-has-its-own-files.md), which marks a photo that the disk did not take

## Context

Three managers read a saved capture, and each had its own answers. One held that a project exists when it
has a title, one when it has any document, and one did not ask. So a capture was offered back in a project
that every build and pick called missing. A store's failure was sometimes reported as an absence.

The document itself had no test. Five of the numbers it kept for each photo had no reader, and one NaN made a
whole capture unreadable.

## Decision

`utilities/saved_capture` answers two questions, and the managers ask it:

- **Does this project exist?** When it has a title.
- **What does its capture hold?** The session document, or why there is none: absent, unreadable here, or a
  store that could not say.

A utility may not call a store, so it is handed what the store answered.

**The document keeps what somebody reads,** and its text is pinned by a test. The unread numbers are written as
zero in the places they had, and skipped when read. The brightness of a photo takes the place of a blur that
was never measured, so an older document reads as zero: "not measured".

**A measurement that is not a number goes down as zero,** and a document that holds one is refused, because
photos cannot be ranked by it (ADR 0096).

**The contracts of the build and the project follow.**

- What ADR 0089 left for later is gone: `Ghosts`, `Invalidate`, the gains of `RenderPreview`, and the frame
  store's `Budget` and `ContentHash`.
- `Export` names no project. It could not tell whether the panorama it was handed came from that project.
- A second `Start` answers `Busy`, and one that asks for what is not built answers `Unsupported`.
- `BuildProgress` counts the frames that only the sensor placed, and the pieces that did not join up, so that
  the page can say why a panorama looks wrong.

## Consequences

- A capture left under a deleted project is no longer listed. Nothing could be built from it.
- A document that names one candidate or one frame twice is refused as unreadable.
- The version stays 3. This build and the one before it read each other's captures, so a tab still on the old
  version, or a deploy taken back, loses nothing.

## Rejected alternative

**A new version with a shorter line.** It saves ten bytes a photo. It makes every new capture unreadable to a
tab that has not updated, and leaves two forms of the line to read.
