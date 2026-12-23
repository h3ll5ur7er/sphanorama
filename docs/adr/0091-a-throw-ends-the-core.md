# 0091 — A throw ends the core, and only text crosses as text

**Status:** accepted

## Context

The core calls JavaScript in the middle of its own work: the camera, the sensors, the spill file and the
documents are functions the page installs. The core's C++ does not unwind. When one of those functions
throws, or the core traps, the C++ frames it passed through never finish, so a stack stays used and
whatever they were changing stays half changed. The page used to report the one call as failed and go on
calling.

Documents and titles cross the same way. A JavaScript string holds characters, not bytes. Bytes that are
not UTF-8 came back changed, and a session saved with them could not be read again. Native stores kept
them, so no test noticed.

## Decision

**Anything thrown through the core ends it.** Every later call is refused with the same error, the page
stops the worker, and says that it has to be reloaded. What was already saved is kept. So a host function
answers with a refusal and never throws, and the core asks whether an optional one exists before it calls it.

**A document is UTF-8 text.** Every implementation of `IProjectStoreAccess` refuses anything else with
`InvalidArgument`, and the shared suite checks it. `IProjectManager::Create` refuses a title that is not
UTF-8 or has control characters in it.

## Consequences

- A mistake in one adapter costs the session, where it used to cost one call. The photos taken so far are
  on disk and can be resumed.
- A title that was damaged before this stays damaged. Nothing can tell what it was.
- Binary data needs a port of its own, as the frames have.

## Rejected alternative

**Catch in every host function and carry on.** It protects against the throws somebody thought of. A trap
inside the core cannot be caught this way, and going on after one is what wrote bad data.
