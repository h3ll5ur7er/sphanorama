# 0094 — A capture is read in one place

**Status:** accepted; amends [0036](0036-a-resumable-capture-is-visible-in-the-project-listing.md),
[0070](0070-a-build-reads-the-capture-and-is-paced-by-poll.md) and
[0083](0083-the-offer-is-the-newest-capture-this-tier-holds.md)

## Context

Three managers read a saved capture, and each had its own answers. One held that a project exists when it
has a title, one when it has any document, and one did not ask. So a capture could be listed and
resumed in a project that every build, pick and export called missing. Whether the stored frames were this
capture's was written three ways, and a store's failure was sometimes reported as an absence.

The document itself had no test. Five of the numbers it kept for each photo had no reader, and a NaN in any
number of a live capture was written down and made the whole of it unreadable.

## Decision

`utilities/saved_capture` answers three questions, and the managers ask it:

- **Does this project exist?** When it has a title.
- **What does its capture hold?** The session document, or why there is none: absent, unreadable here, or a
  store that could not say.
- **Are the frames in this tier its own?** When the tier's number is the document's. A device with no tier
  holds nobody's.

A utility may not call a store, so each question is asked with what the store answered.

**The document keeps what somebody reads,** and its text is pinned by a test. The unread numbers are written as
zero in the places they had, and skipped when read. The brightness of a photo takes the place of a blur that
was never measured, so it is zero in every older document, which is what "not measured" is.

**A measurement that is not a number is not written.** It goes down as zero, and a document that holds one is
refused, because photos cannot be ranked by it (ADR 0096).

## Consequences

- A capture left under a deleted project is no longer listed. Nothing could be built from it.
- A document that names one candidate or one frame twice is refused as unreadable.
- The version stays 3. This build and the one before it read each other's captures, so a tab still on the old
  version, or a deploy taken back, loses nothing.
- `CaptureSessionManager` still has its own copy of these questions, until its next change.

## Rejected alternative

**A new version with a shorter line.** It saves some sixteen bytes a photo. It makes every capture taken after an
update unreadable to a tab that has not updated, and leaves two forms of the line to read.
