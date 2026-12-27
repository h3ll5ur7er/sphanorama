# 0109 — The gyroscope carries the heading, and the compass knows a direction again

**Status:** accepted; amends [0074](0074-heading-is-trusted-slowly-and-tilt-quickly.md)

## Context

On a Pixel, indoors, the markers drifted while the person turned round. The page read
`AbsoluteOrientationSensor`, whose heading is the compass's. Steel bends a compass by tens of degrees,
differently in each direction, and the pose engine goes after it over ten seconds (ADR 0074). In a model of that
the heading moves by up to 19 degrees along a capture.

## Decision

**The page reads `RelativeOrientationSensor`: a gyroscope and gravity, with no compass in it.** What it calls ahead
is new at every start, and one capture has many: after a call, on the next day, for one cell to be shot again.

**So the compass runs beside it and is not followed.** While the phone is held still, the page notes how far it is
out, by the direction in which the camera looks. At the next start it reads the compass for half a second and
takes off what it had noted there, so the capture faces as it did. Of a new capture nothing is known, and it faces
as the compass has it. The notes are 36 numbers a capture in the page's `localStorage`, written with every cell that
is captured and dropped with the capture.

**A sample says whether its heading is a compass's.** The pose engine trusts that slowly, as before, and any
other as quickly as the tilt.

Without a gyroscope the compass is followed as before, and without either the orientation event is.

## Consequences

- In a model of a compass bent by up to 20 degrees, going on where one stopped after half a ring faced more than 22
  degrees wrong in 40% of the cases when the compass was only asked again, past which ADR 0110 matches no photos.
  With the notes it is right, or 12 degrees out at most where the compass takes five seconds to go to a new bend.
  In a direction that was never seen the nearest one known is taken, and can be 30 degrees out.
- After a quick turn with a tick a tenth of a second late, the pose stood 2 degrees out and crept back over ten
  seconds. It is right within half a second.
- The heading drifts as a gyroscope does, over minutes. The photos of a ring close it (ADR 0110). How far, on a
  phone, is not measured, nor how a real compass bends.
- Pressing start takes half a second longer where there is a compass, and up to 2 seconds where that is slow.
- A capture that goes on in another spot faces up to a compass's error away. That was so before.

## Rejected alternatives

- **Asking the compass anew at each start.** See the first consequence.
- **Never correcting a heading.** The engine would integrate the turn from rates that a browser hands out 60 times a
  second. The platform does so from all of them.
