# 0109 — The compass is asked once, and the gyroscope carries the heading

**Status:** accepted; amends [0074](0074-heading-is-trusted-slowly-and-tilt-quickly.md)

## Context

On a Pixel, indoors, the markers drifted while the person turned round. The page read
`AbsoluteOrientationSensor`, whose heading is the compass's. Steel bends a compass by tens of degrees,
differently in each direction, and the pose engine goes after it over ten seconds (ADR 0074), so at every
direction the markers moved to where the compass had them there. A model of that with the engine's own settings
moves the heading by up to 19 degrees along a capture, and puts neighbouring photos up to 12 degrees wrong
against each other. It also teaches the gyroscope an offset of up to 0.2 degrees a second that it does not have.

## Decision

**The page reads `RelativeOrientationSensor`: a gyroscope and gravity, with no compass in it.**

**The compass says once which way north is.** It runs for the first half second of a session, in which its
heading settles, and is then switched off. The gyroscope's readings are turned by what it said. So a capture that
is picked up later goes on in the same directions, as far as the compass can be trusted there.

Nothing is handed to the core before that, since a step in the heading would move every marker. A phone without a
compass, or a page that may not use it, starts at once. Without a gyroscope the compass is followed as before,
and without either the orientation event is, which has no compass in it on Chrome for Android.

The page does this and not the pose engine, because it is about which of the platform's sensors is read. The
engine still trusts a heading slowly, for the phones that have only the compass.

## Consequences

- The heading drifts as a gyroscope does, over minutes and not with the direction. The solve takes that up:
  the photos of a ring close it (ADR 0110). How far it drifts on a phone is not measured.
- Pressing start takes half a second longer where there is a compass.
- A capture picked up in another spot can face up to a compass's error away from where it was begun. That was so
  before.

## Rejected alternative

**Tell the engine never to correct a heading.** It would then integrate the turn itself, from rates that a
browser hands out 60 times a second. The platform does so from all of them, and corrects the gyroscope's
offset while the phone lies still.
