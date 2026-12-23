# 0089 — Contracts declare only what is called

**Status:** accepted; amended by [0094](0094-a-capture-is-read-in-one-place.md), which removed the methods
left to go next; extended to fields by [0108](0108-a-contract-field-has-a-reader.md)

## Context

The contracts were drawn before anything stood behind them, so that the shape would be right. About a
third of their methods never got a caller outside the tests.

That is not free. Each one needs an implementation or a stub, a test, a line in every fake, and a
place in what a reader has to learn. Some misled: `IEventBus` was described as the way managers talk
to each other, and nobody published on it. And the shape was not right. ADR 0051, ADR 0054 and
ADR 0068 each changed a signature when somebody first tried to implement it.

## Decision

**A contract declares a method when something that ships calls it: a manager, an engine, the bridge
or the page.** A test is not a caller. A method arrives in the commit that first calls it, with the
signature that caller needs, and goes when its last caller does.

The same holds behind the contracts. An implementation that only tests use lives in `core/test`, and
a parameter that every caller fills with nothing is not a parameter.

The rule already cost these their place:

- the arena, configuration, diagnostics, event bus and logger utilities;
- `IComputeDeviceAccess`;
- exposure compensation, ghost detection, seams and tile blending on `ICompositionEngine`;
- `IPoseEngine::Correct`, `ICoveragePlannerEngine::SuggestRetakes`, `IImageCodecAccess::Decode` and
  `IClock::WallMs`;
- `ICaptureSessionManager::OfferFrame`, and the samples `OnMotion` took;
- the null composition, planner, pose and quality engines.

A manager's method the page will call soon may stay: retakes, export and deleting a project have
their work planned.

## Consequences

- A cell holds only frames the session captured, so nothing asks who owns one. Importing a photo,
  when it is built, copies it into the store first.
- The capture tests feed the motion port, which is the path a phone takes.
- Blending, a logger or a decoder starts with a contract change, made by somebody who knows what the
  call needs.
- Some of what only tests call is still declared. On the frame store, `Budget` and `ContentHash`; on
  `RenderPreview`, the gains; on the build manager, `Ghosts` and `Invalidate`: these go next.
  `ICaptureSessionManager::End` and `IPanoramaBuildManager::Cancel` stay, because a page that cannot
  end a session or stop a build is what is wrong. `CameraInUse` stays, since only through it can a
  browser test see what the core made of a real camera (ADR 0045).

## Rejected alternative

**Keep them as a map of where the product is going.** The roadmap is that map. A contract is read as
a statement of what the code does, and nothing fails when such a statement is wrong.
