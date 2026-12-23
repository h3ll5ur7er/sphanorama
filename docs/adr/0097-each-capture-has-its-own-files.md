# 0097 — Each capture has its own files

**Status:** accepted; supersedes [0034](0034-a-new-capture-empties-the-tier-a-resumed-one-does-not.md),
[0035](0035-the-tier-says-which-capture-it-is-holding.md) and
[0063](0063-a-reload-waits-for-the-resident-spill-pair.md), and amends
[0014](0014-synchronous-ports-over-a-resident-host.md),
[0030](0030-the-spill-tier-is-resident-and-carries-its-own-index.md),
[0070](0070-a-build-reads-the-capture-and-is-paced-by-poll.md) and
[0083](0083-the-offer-is-the-newest-capture-this-tier-holds.md)

## Context

One pair of files held the photos of one capture. A new capture erased the last one, and what a second tab
captured could not be continued. A lock and a token said whose photos the pair held. Every page counted its
frames from 1, so a mix-up showed another capture's photo. Deleting a project left its photos behind.

## Decision

**The photos of a project are in files named after it.** `Begin` replaces those of its own project,
`Resume` opens them, `Delete` removes them.

**The worker opens the files before it hands the core the call,** since the core cannot wait. It waits three
seconds for a worker that a reload replaces, and then answers `Busy`: the capture is open in another tab.

**The lock on the files stands for the project's documents too.** A page has a copy of those from its start,
and would write it over what another tab has captured since. So it reads them again once the files are its
own, and lets the files go once its own writes are in the database.

**No frame identity is issued twice.** A page starts counting at the clock's seconds above twenty random bits,
as project ids do (ADR 0081). A document or a build that outlives a photo then finds nothing.

**A tab killed at any moment keeps what it had.** The index is in two copies, written in turn,
each with a counter and a checksum. A photo is on the disk before an index names it, and its slot is not
reused before an index has let it go. Both copies take their room with the first photo, so that a full disk
can be emptied.

**Files that do not answer are not files that are gone.** Their capture is listed as if its photos were
there, says why not when it is opened, and is not deleted: the photos would stay, and nothing would name them.

**A photo whose bytes do not match their hash is lost.** Only reading it finds that out: `Resume` would have to
read the whole capture.

**The pair an earlier version left becomes its capture's own files** when that capture is opened. One whose
index cannot be read is deleted.

## Consequences

- Photos stay until somebody deletes the project. What is left of one without a title, which nothing lists,
  goes at the next start of the app, unless a tab has its files open.
- Two tabs can capture at once. They meet only on one capture.
- Storing a 1280 × 960 photo takes a tick about 9 ms instead of 5, in Chromium on a desktop.
- A browser that gives the page no files can build what it has just captured, and loses it when the tab
  closes. The page says so first.
- An earlier version does not offer these captures, and leaves their files alone.

## Rejected alternative

**Keeping the token.** It would only tell apart a capture begun twice on one project, in a tab killed before its
first document. An identity that is never issued twice does that too.
