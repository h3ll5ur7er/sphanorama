# 0106 — A retake opens its cell until a burst fills it

**Status:** accepted; extends [0041](0041-aim-decides-which-cell-a-burst-belongs-to.md); amends
[0086](0086-a-fill-appends-cells-to-the-live-session.md)

## Context

The review panel lets you ask for a cell again. `RequestRetake` with `replace: false` kept the photos and
did nothing else. The cell stayed covered, so guidance led elsewhere and answered `AlreadyCaptured` in front of
it, and no burst fired. With `replace: true` the cell opens, but its photos are deleted before there are new
ones.

## Decision

**A cell asked for again counts as open until a burst fills it.** Its photos stay. Guidance, the coverage
map and the sphere's completion all read one answer, `Coverage()`, which leaves the cell's photos out. So the
arrow leads there and the hold fires as on any open cell.

**The new photos all stay.** A cell holds eight ([0037](0037-a-cell-keeps-only-what-it-can-still-rank.md)),
so beside five new ones the best three of the old remain, and always the one the user picked. The ranking measures
sharpness, exposure and stillness. It cannot see what the user did, such as somebody walking through.

**Nothing is written down about it.** The request ends with the session, and the cell is covered again.

## Consequences

- A burst that is dropped has not retaken the cell, which stays open.
- A finished sphere is unfinished again until the retake is done.
- Gaps found before the retake cannot be filled any more, because its photos are newer. Until the cell is
  captured, a press on that button says so: the cell first, then a new build.
- A build made in between uses the old photos.
- The old photo stays the chosen one where it ranks higher. The panel lets you pick the new one.

## Rejected alternative

**Ask with `replace: true`.** It needs no new state, but the photos are gone if the retake never happens, or
is worse.
