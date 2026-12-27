# 4. What runs where

Sections 4.1 to 4.7 describe the app as it is. Section 4.8 lists what the design left room for and
nobody has built. If a sentence above 4.8 is not true of the code, it is a mistake.

## 4.1 Threads

| Context | What runs in it | Why it is separate |
| --- | --- | --- |
| Page (main thread) | The screens, the camera, the motion sensor. It hands the camera's frames to the worker | Browsers give the camera and the sensors to pages only. It must never block |
| Core worker | The WebAssembly module with all managers and engines. It reads the pixels of a camera frame. Beside it the stored documents (IndexedDB) and the spill file (OPFS) | Stitching cannot stall the picture, and the kind of file handle the core needs exists only in a worker (ADR 0019) |
| Service worker | Opens the app from the phone, with a network or without. After a deploy it fetches what changed, for the next launch | The browser runs it for us |

There are no threads inside the core (ADR [0088](adr/0088-one-build-ships.md)). So nothing in the core
may take long: a build does one step per `Poll`, and a burst takes one frame per tick.

**No photo can be sent to another origin.** The page carries a policy that the browser enforces, and starts the
core's worker from a blob, so that the worker has it too. The service worker has no such policy, and never
sees a photo (ADR [0100](adr/0100-the-core-is-named-by-its-content-and-its-worker-has-the-pages-policy.md)).

**Pixels** go from the page to the worker by transfer, without a copy, and the core copies them once
into its frame store (ADR 0021). A frame is capped at 1280 pixels on its long edge. The page sends the browser's
own frame, before each tick of a burst, because the core cannot wait for one. The worker reads it if the core
takes it, which is five times a burst, and closes it after the tick. Where a browser cannot do that, the page
reads the pixels itself, from a canvas (ADR 0099).

## 4.2 Memory

Frames are most of the memory, so one component decides where their bytes are: the frame store
(`IFrameStoreAccess`). A frame is in one of three places:

| Tier | In code | What is there |
| --- | --- | --- |
| In memory, in use | `HeapPinned` | A frame that somebody is reading. It cannot move |
| In memory | `HeapUnpinned` | A frame that nobody is reading. The bytes are plain RGBA, not compressed |
| Spill file | `Spilled` | The frames of finished cells, in a file on the device, one for each project. A photo takes three eighths of its room in memory there |

- **The store has a ceiling and refuses at it.** Running out of WebAssembly memory kills the tab, so the
  store stops well before. The ceiling is a sixteenth of the device's memory, between limits that
  `bridge/heap_budget.h` explains. Safari and Firefox do not report the device's memory and get 128 MB.
- **What keeps a capture under the ceiling is the session, not the store.** `CaptureSessionManager`
  moves a cell's frames to the spill file once its burst is over, one a tick (ADR 0093), and a cell keeps at
  most eight candidates (ADR 0037). The memory a capture needs is about one burst, whatever the size of
  the sphere. Anyone who reads a frame again gets it back into memory by pinning it.
- **A photo loses some of its colour detail when it is stored, once.** It keeps the brightness of each pixel and
  one colour for every four, as a camera's video does. From then on everyone who reads it gets the same
  bytes (ADR 0103). The buffer it is packed in, 1.8 MB, is not counted by the ceiling.
- **The spill file survives a reload,** with an index beside it that says where each frame is (ADR 0030).
  Each project has its own, which stays until the project is deleted. One tab at a time has a project's file
  open, and the worker opens it before it hands the core a `Begin`, a `Resume` or a `Delete` (ADR 0097).
  When the app starts it deletes what is left of projects without a title, which nothing lists.
- **The page looks for room before a new capture.** It compares every photo of the plan, at the size the core
  says it stores one, with what the browser says is left, and asks whether to start where that is less. It
  does not refuse, because the browser's number is an estimate, and Chromium's does not go down as the app
  stores more (ADR 0104). It also asks the browser not to clear what is stored.
- **A browser without that kind of file still captures and builds,** up to what fits in memory, and loses it
  all when the tab closes or another capture takes its place. The native build is the same, with a fixed
  ceiling. A browser that has them and does not answer is told from it: what was captured before is listed
  there, and neither opened nor deleted (ADR 0097).

Where the bytes of a spilled frame go is a constructor argument of the store, `ISpillSink`, so the rules
above exist once (ADR 0020).

## 4.3 The session document

Everything that is not pixels is a small document in IndexedDB, reached through `IProjectStoreAccess`.
A project has:

- its **title**;
- its **session**: the plan, cell for cell, the field of view it was laid for, and each cell's candidates, best
  first, with pose, scores and the number of the frame. `core/src/utilities/session_document` holds the
  format. `CaptureSessionManager` writes it, and all three managers read it.
  `core/src/utilities/saved_capture` says whether a project exists and what its capture holds (ADR 0094);
- one **pick** for each cell where the user chose a photo.

The worker holds a copy of every document in memory, because the core reads and writes without waiting
(ADR 0014). It reads them again when a page gets a capture's files, and when the captures are listed, since
another tab may have written them. It keeps the files until its own writes are in the database (ADR 0097).

The session is written after every burst, once its photos are in the spill file, and not at the end,
because a tab that the browser killed never reaches the end. So continuing after a reload means reading a document and finding the frames again as
they are needed (ADR 0029). No frame gets a number that another frame has had, on this page or an earlier
one, so a document never finds somebody else's photo under a name it holds (ADR 0097).

Beside it the page keeps one note of its own, in `localStorage`: how far the compass was out in each direction
during the last capture, so that this one goes on facing as it did (ADR 0109).

## 4.4 A build

A build runs from start to end, one step per `Poll`: features for each frame, one pair of neighbours at
a time, the solve, the gaps, the preview in pieces ([03 §3.4](03-architecture.md)). Nothing is kept from
one build to the next, so a changed pick or a retake means building again.

## 4.5 Why a cell keeps several photos

So that the best can be chosen, and the user can choose another. It also leaves room to find things
that moved: photos of one cell taken moments apart disagree exactly there. That is not built (4.8).

## 4.6 The boundary and its generated code

The C++ contract headers are the only source (ADR [0009](adr/0009-the-cpp-header-is-the-idl.md)).
`tools/contract_gen.py` reads them and writes the TypeScript types, both halves of a binary encoding
(ADR [0013](adr/0013-generated-binary-codec.md)), and the calls from the page to the managers. CI writes
them again and fails if they differ. The generator accepts a small part of C++ and refuses the rest,
because one that skipped what it did not understand would let the two sides drift apart where nobody
looks. [contracts/README.md](../contracts/README.md) has the rules.

A test in each language checks the same bytes, so the two halves of one build agree. The deployed page names
its core by content, so it never gets another one's (ADR 0100). In a checkout the two can come from
different contracts. So they compare a number at boot, taken from the contracts and from the functions the
core calls in the page, and the page offers nothing if it differs
(ADR [0092](adr/0092-a-page-and-a-core-compare-their-contracts.md)). That is also why the core does not check
the range of an enum that it reads: both sides have one list, and the type check refuses any other name.

## 4.7 Errors

Every call that can fail returns `Result<T>`, with a status code from a closed list shared with
TypeScript, so the page can react to `SensorPermissionDenied` without reading text. The core is
compiled without exceptions, except the one file that calls OpenCV, which catches them itself (ADR 0052).

**A host function never throws.** The adapters in `shell/src/access/` are JavaScript that the core calls
in the middle of its own work. They answer with a refusal. Anything one of them throws, or a trap in the
core, ends the core for good: every later call is refused, and the page says that it has to be reloaded
(ADR [0091](adr/0091-a-throw-ends-the-core.md)).

## 4.8 What we left room for

None of this exists. It is here because the design was made so that it can be added without moving
anything else.

- **Rebuilding only what changed** (ADR [0004](adr/0004-build-as-incremental-graph.md)). A build is meant to
  become a graph: photo → features → pairs → solve → seams → tiles. A changed cell would redo its own
  features, its four to six pairs, the solve, and the tiles it touches. The solve is always done whole,
  since it is fast and a partial one would drift.
- **A full-size panorama, in tiles.** An 8192 × 4096 picture does not fit in memory beside the frames, so it
  has to be made and written in pieces. It also needs photos larger than 1280 pixels, and therefore
  compressed ones.
- **Moving objects.** Where the photos of one cell disagree, something moved. That can count against a
  photo when the best is chosen, tell a seam where not to run, and show the user what to retake.
- **More computing power,** threads or the GPU. Threads need headers that GitHub Pages cannot send. Either
  one comes back with its first use (ADR [0089](adr/0089-contracts-declare-only-what-is-called.md)).
