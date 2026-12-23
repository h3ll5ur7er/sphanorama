# 0104 — A new capture asks about room, and the list makes it

**Status:** accepted; amends [0078](0078-a-failed-read-is-not-an-absent-session.md) and
[0083](0083-the-offer-is-the-newest-capture-this-tier-holds.md)

## Context

A new capture used to erase the stored one, so the page asked before it began. Now every capture has files
of its own (ADR 0097) and stays until somebody deletes it. A whole sphere takes some 350 MB. So the
question about erasing is gone, and a full phone is what goes wrong instead: the photos stop being saved
halfway round.

## Decision

**A client of its own lists the captures, opens one and deletes one.** The Library Client calls
`ProjectManager` for the list and for `Delete`. The capture that is open is ended first, for either.
One that this version cannot read is only listed, with the reason. ADR 0083 offered it as the last capture, so
that nobody erased it unasked.

**The page compares two numbers before the first photo:** every photo of the plan, at the size
this camera gives and as the core stores it (ADR 0103), and what the browser's `estimate()` says is left. Where
there is too little, the page says how much is missing, with the list below. It asks whether to start, and
never refuses. No answer within a second counts as enough.

**The question comes after the plan.** Only the core lays a plan, and only for a session. So the page begins
one, and undoes it where it has to ask: nothing stays open or stored while the question waits.

**What the open capture would lose is asked first.** On a full disk, or in a browser that gives the page no
files, its photos are in memory only. Then that is the question, whatever there is to say about the new one.

**The page asks the browser to keep what is stored,** with `persist()`, at the first press of a visit.

## Consequences

- A new capture is one press, whatever is stored.
- Where there is little room, a start opens the camera, closes it for the question, and opens it again.
- **Chromium 159 said that 10 GB were left, before and after 200 MB were stored.** So there the question may
  never come, and a disk that fills up is said during the capture (ADR 0093).
- Smaller photos change the need by themselves, because it is worked out.

## Rejected alternative

**Refusing to start where there is too little room.** The browser's number can be far out, and a person may
want a few cells and not a sphere. Someone who is told and starts anyway loses the last photos at worst.
Someone who is refused has no app.
