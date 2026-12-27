# 3. Architecture

## 3.1 Service map

```mermaid
flowchart TB
  subgraph CL["Clients — what/why the user is doing it"]
    C1["Capture Client<br/><i>PWA, TypeScript</i>"]
    C2["Review Client<br/><i>PWA, TypeScript</i>"]
    C3["Panorama Client<br/><i>PWA, TypeScript</i>"]
    C4["Library Client<br/><i>PWA, TypeScript</i>"]
  end

  subgraph MG["Managers — use case sequence"]
    M1["CaptureSessionManager"]
    M2["PanoramaBuildManager"]
    M3["ProjectManager"]
  end

  subgraph EN["Engines — business activity"]
    E1["CoveragePlannerEngine"]
    E2["PoseEngine"]
    E3["FrameQualityEngine"]
    E4["RegistrationEngine"]
    E5["CompositionEngine"]
    E6["FramePreviewEngine"]
  end

  subgraph RA["ResourceAccess — atomic verbs over resources"]
    R1["ICameraAccess"]
    R2["IMotionSensorAccess"]
    R3["IFrameStoreAccess"]
    R4["IProjectStoreAccess"]
    R5["IImageCodecAccess"]
    R6["IExportAccess"]
  end

  subgraph RS["Resources"]
    S1[("Camera / MediaDevices")]
    S2[("IMU / DeviceOrientation")]
    S3[("OPFS + IndexedDB")]
    S4[("Share sheet / file system")]
  end

  C1 --> M1
  C1 --> M3
  C2 --> M1
  C2 --> M3
  C3 --> M1
  C3 --> M2
  C4 --> M3

  M1 --> E1
  M1 --> E2
  M1 --> E3
  M1 --> E6
  M1 --> R1
  M1 --> R2
  M1 --> R3
  M1 --> R4

  M2 --> E1
  M2 --> E4
  M2 --> E5
  M2 --> R3
  M2 --> R4

  M3 --> R4
  M3 --> R3
  M3 --> R5
  M3 --> R6

  E3 -.-> R3
  E4 -.-> R3
  E5 -.-> R3
  E6 -.-> R3

  R1 --> S1
  R2 --> S2
  R3 --> S3
  R4 --> S3
  R1 -.-> R3
  R5 -.-> R3
  R6 --> S4
```

A **utilities bar** is available to every layer and is left out of the diagram: `Result<T>`, `IClock`,
and the plain functions in `core/src/utilities/`, such as the lens, rotations and the session
document's format.

Dotted edges reach the frame store, the one resource access that engines and other ports may use. See
the call rules.

## 3.2 Layer responsibilities

**Clients** own *what the user is trying to do and how it is presented*. The Capture Client shows the
viewfinder, the reticle and the guidance. The Review Client shows the map of cells and each cell's
photos. The Panorama Client starts a build, follows it, draws its preview and offers to fill gaps.
The Library Client lists the captures on the phone, and opens and deletes them.
Clients hold **no** stitching or capture logic: they turn gestures into manager calls, and the answers
into pixels on screen.

**Managers** own *sequence*. They are the only stateful business components. There are three, one
per use-case family, and they do not call each other synchronously (§3.3).

**Engines** own *activity*. They are stateless with respect to a session — every call takes its
inputs explicitly and returns a value. This is what makes them testable with plain inputs.

Where an engine accumulates over time, the accumulated state is a **named contract value the
manager owns** and passes back in: `IPoseEngine.Integrate(const PoseState& prior, samples)` returns
the next `PoseState`, and `CaptureSessionManager` holds it. A contract shaped so that the state has
nowhere to live but engine members is a contract defect, not an exception to this rule — see
ADR [0016](adr/0016-pose-state-is-a-value-the-manager-owns.md), which is the fix for one.

**ResourceAccess** turns a resource's raw API into atomic business verbs. `ICameraAccess` exposes
`PeekPreviewFrame()` and a lens, not `getUserMedia`. *Atomic* is the operative word: a verb such as
"take a burst" takes time, and a synchronous port has none to give. Sequencing several atomic calls into
something that takes time is a manager's job — see ADR
[0018](adr/0018-the-burst-is-paced-by-the-manager-over-a-resident-frame.md). This layer is where
every browser API and every platform quirk lives.

**Resources** are the actual devices and stores.

## 3.3 Call rules (enforced, not aspirational)

1. Clients call **Managers only**. Never engines, never resource access.
2. Managers call Engines, ResourceAccess, and utilities. A manager may skip the engine layer to
   reach ResourceAccess directly.
3. Managers **do not call other managers**. Where a use case spans two (e.g. "finish capture, then
   build"), the client sequences it.
4. Engines **never** call managers, never call each other, and never hold session state.
5. Engines may call exactly one resource access, `IFrameStoreAccess`, because where a frame's bytes
   live is a property of the platform, not of the algorithm, and threading it through every signature
   would invert the dependency for no gain. All other resources reach an engine as function arguments.
   Whoever reads a frame, an engine or not, opens it as a `PinnedFrame`, which stands beside the store:
   it holds the shape in the handle to the bytes the store has, and unpins on every way out.
6. ResourceAccess calls resources only. No business rules, no policy, no cross-resource
   orchestration — with the same exception as rule 5, and for the same reason: a port may call
   `IFrameStoreAccess`. `ICameraAccess::PeekPreviewFrame` returns a `FrameRef`, so a port that
   produces pixels has to put them somewhere, and where bytes live is V11's business universally
   rather than each port's (ADR 0021). No other port-to-port edge is legal.
7. Nothing calls upward. Results flow back as return values. A client that wants progress asks for it,
   as `Poll` does for a build.

These rules are checked mechanically: `tools/layer_check.py` reads the C++ includes and the
TypeScript imports and fails the build on a violating edge (see [05 §5.3](05-toolchain-and-testing.md)).
In `shell/src`, `clients/` is the client layer and may not import from `access/`; `main.ts` wires the two
together. This is why contracts are
one interface per header — under an aggregate header, a manager *calling* another manager is
indistinguishable from a manager *implementing* its own interface, and rule 3 would be
unenforceable (ADR [0008](adr/0008-contracts-are-the-include-path.md)).

## 3.4 The three managers

### CaptureSessionManager (V1)
Owns a live session. Holds the coverage plan, the per-cell candidate sets, and the current pose
estimate. Its loop is:

- `OnMotion()` → the tick the client makes for every frame it draws. It drains the motion sensor, asks
  `PoseEngine` for an orientation, asks `CoveragePlannerEngine` which cell that orientation targets
  and how far off it is, takes the next frame of a burst when one is due, and returns
  `CaptureGuidance` (which reticle, angular error, "hold still", "fire").
- `ArmBurst(node, burst)` → locks the camera and starts a burst on the cell the camera is aimed at. The
  frames arrive over the ticks that follow, and `FrameQualityEngine` scores each on the tick that takes
  it. When the last one is in, the manager has them ranked and keeps the best. The ticks after that write one
  photo each to the disk, and the session document after the last (ADR 0093).
- `FillGaps(found)` → appends a cell at each gap a build found to the plan, moving none, and
  writes the plan down; the client hands `PanoramaBuildManager::Gaps`' answer across whole, with
  the capture it judged, and gaps of a capture that has taken a frame since are refused (ADR 0086).
- `RequestRetake(nodeId, replace)` → opens a cell until a burst fills it, so that guidance leads back to it and the
  dwell can fire on it; with `replace`, deletes its photos first. See UC-2.
- `CandidatePreview(node, candidate, maxEdge)` → asks `FramePreviewEngine` for a reduced copy of
  one candidate's frame, and puts the frame back in the tier it found it in. A review client needs to
  *see* the frames, and a cell's full frames are 39 MB against a 128 MB budget (ADR 0038).

It never stitches and never blends.

### PanoramaBuildManager (V2)
Owns a build. It takes a project's capture — the session document and each cell's pick — and today it
builds a **preview** (ADR 0070).

`Start` reads the document through `utilities/saved_capture`, one frame per cell, and refuses what
it can before a pixel is read. Each `Poll` then does one step, so the core's one thread is never held
for a whole build: the features of one frame, one pair of neighbouring frames, the solve for all
rotations and the focal length (`RegistrationEngine`), the gaps (`CoveragePlannerEngine`, asked where
the solve placed the frames), and a piece of the preview (`CompositionEngine`): how the frames are evened
out and where one fades into the next, and then one frame at a time (ADR 0098). For the evening out the engine
glances at each frame while it is in memory for its features (ADR 0111). Where the matches that the solve hands
on say that two frames show a thing apart, both are shifted to between the two (ADR 0113). `PanoramaPreview`
hands the picture to the page, and `Gaps` says what is still open and which capture it was judged on (ADR 0085,
ADR 0086).

The full-size render, seams led round what moved, and rebuilding only what a retake changed are not
built. [04 §4.8](04-runtime-topology.md) says what was left room for.

### ProjectManager (V3)
Owns projects across sessions: list, create, delete, and export. Not resume — picking a capture back
up means holding a live session, and that is `CaptureSessionManager`'s (ADR 0029). A project is one
that has a title (ADR 0094), and `nodesSatisfied` of `nodesTotal` says how many of its capture's cells
hold a photo, not counting one that the disk did not take (ADR 0097). It does report
*that* there is one: `ProjectSummary.hasSession` says a session document exists, which is metadata
about a project rather than a session anybody can be handed, and it is what lets a client offer a
resume instead of discovering one by attempting it (ADR 0036). `photosMissing` says that
the document names photos and this device has none of them, which it asks `IFrameStoreAccess`, and
`sessionUnreadable` that this build cannot read the document (ADR 0083). Deleting a project deletes its
photos too (ADR 0097). Export takes the panorama `PanoramaBuildManager::Panorama`
answers, which the client hands across, asks `IImageCodecAccess` to encode it, always with XMP
`GPano` metadata, then hands the bytes to `IExportAccess` to share or save. The codec is inside the
core, over stb's JPEG writer, because the browser's encoders answer asynchronously (ADR 0087). It is
the only manager that touches `IExportAccess`. In the browser that port sends the file to the page, which
shares or downloads it: only a page may, and a share only while a press is recent. So `Export` has answered
before anybody took the file, and what became of it is the page's to say.

## 3.5 The boundary that makes this work

The core is C++/WebAssembly; the browser APIs are JavaScript. The resource-access **contracts** are C++
interfaces inside the core. A port to the browser is a C++ class in `bridge/resource_access/` that
reads and writes state the JavaScript side keeps ready for it.

```mermaid
flowchart LR
  subgraph JS["Page, main thread — TypeScript"]
    UI["Clients"]
    AD["access/<br/>camera · motion"]
  end
  subgraph W["Core worker"]
    HO["access/ hosts — TypeScript<br/>latest frame and samples · documents · spill file · exports"]
    FA["Generated manager facade"]
    CORE["Managers · Engines — WebAssembly"]
    PORT["Ports in bridge/<br/><i>C++, backed by the hosts</i>"]
  end
  UI -- "typed calls (postMessage)" --> FA
  FA --> CORE
  CORE --> PORT
  PORT -- "synchronous reads and writes" --> HO
  AD -- "samples, camera state, frames by transfer" --> HO
```

Ports are synchronous, because an engine asks for bytes and reads them, and there is nothing to wait
with (ADR [0012](adr/0012-c-abi-boundary-not-embind.md),
ADR [0014](adr/0014-synchronous-ports-over-a-resident-host.md)). Pixels reach the worker by
**transfer**, which copies nothing and needs no shared memory (ADR
[0021](adr/0021-the-pixel-path-crosses-by-transfer-and-lands-in-the-frame-store.md)).

Two rules keep this from becoming a performance disaster:

- **Control crosses the boundary; frames do not.** Frame bytes are written once into the WASM heap
  and thereafter referred to by handle. No *frame* is ever serialised by value.

  Two images cross outward, and each exception is measured rather than granted.
  `CandidatePreview` answers with a `FramePreview`, a copy reduced to a long edge the caller names
  and the contract bounds. The rule is a rule about cost — a cell's frames are 39 MB, its previews
  are 384 KB — and reducing is what pays it (ADR 0038). `PanoramaPreview` answers a finished
  build's preview the same way, unreduced, because the build already drew it at the width the
  page asked for, at most 2048 (ADR 0071). A handle cannot do either job in this direction at all,
  because there is no frame store on the page to resolve one against.
- **The boundary is generated, not hand-written.** One IDL produces the C++ facade, the TS client
  proxy, and the shared value types (§4.6), so a contract change is a compile error on both sides
  rather than a runtime surprise.

Which resource accesses have two implementations says where each resource lives:

| Contract | In the browser | Natively |
| --- | --- | --- |
| `ICameraAccess`, `IMotionSensorAccess` | A port over state the page established | A null one; tests use a fake |
| `IProjectStoreAccess` | A port over the page's document store (IndexedDB) | In memory |
| `IFrameStoreAccess` | One implementation in both, inside the core. Only its size limit differs, and whether there is a spill file under it | |
| `IImageCodecAccess` | One implementation in both, inside the core (ADR 0087) | |
| `IExportAccess` | A port that sends the file to the page | A null one |

Only the ones the browser implements are mirrored into TypeScript, apart from the motion sensor, whose
samples cross as flat numbers. The frame store and the codec are not mirrored: nothing in the browser
may implement them.

### One coordinate frame, converted at the edge

Every `Quat` that crosses a contract — a plan's target orientation, an `ImuSample`'s attitude, a
`PoseSample` — is in **one frame: +Y up, −Z forward, +X right**. `FromAzimuthElevation` and
`Direction` in the utilities bar are the definition; azimuth turns about +Y and elevation lifts
toward it.

Platforms do not agree with that and are not asked to. `DeviceOrientationEvent` reports intrinsic
Z-X'-Y'' Tait-Bryan angles against an east-north-up earth frame; the orientation sensors
report the same rotation as a quaternion, and an Android rotation vector differs again.
**Converting is the adapter's job** (V10), done once in `shell/src/access/orientation.ts` — see
ADR 0015. Nothing above resource access ever sees a second convention, which is what lets
`CoveragePlannerEngine` compare a sensor reading to a plan cell with a single `AngleBetween`.

That frame is about *directions*. A **pixel** needs a second convention, and the two disagree about
one axis: image space is the ordinary raster one, **+x right and +y down**, with the origin at the
image's top-left corner, so a pixel's centre sits at a half-integer. `utilities/camera_model` is
where the two meet and where the Y flip between them happens, once (ADR 0046). Note the half pixel
against OpenCV, which puts a pixel centre at an integer: distortion coefficients transfer unchanged
because they live in normalised coordinates, and `cx`/`cy` from such a calibration do not.

The frame is the **viewfinder's**, not the chassis'. Every platform reading describes the case the
user is holding, and the browser re-orients the page inside it; the adapter folds
`screen.orientation.angle` in so that +X means "the right edge of the picture" (ADR 0017). Roll is
measured from that axis, so getting it wrong shows only in landscape, as a level horizon drawn on
end. The conversion stays the adapter's, but the
viewfinder's frame turns when the page does, so each sample also says which angle it was
converted with (`ImuSample::screenAngleDeg`): the pose engine carries what it has learned from
sample to sample, and has to carry it into the new frame (ADR 0074).

## 3.6 Use-case walkthroughs

### UC-1 · Guided burst capture of one cell

```mermaid
sequenceDiagram
  autonumber
  participant U as Capture Client
  participant M as CaptureSessionManager
  participant P as PoseEngine
  participant V as CoveragePlannerEngine
  participant Q as FrameQualityEngine
  participant S as IMotionSensorAccess
  participant C as ICameraAccess
  participant F as IFrameStoreAccess

  U->>M: OnMotion()
  M->>S: Drain()
  S-->>M: the samples since the last tick
  M->>P: Integrate
  P-->>M: pose
  M->>V: Locate(pose, plan)
  V-->>M: nodeId, angular error
  M-->>U: Guidance{node, error, "hold still", heldFraction}
  Note over M: the dwell runs while the cell is held, about two seconds of ticks with samples
  M-->>U: Guidance{node, "fire"}
  Note over U: nobody presses anything (ADR 0043). The client applies and confirms the locks first (ADR 0022)
  U->>M: ArmBurst(node, burst)
  M->>C: SetLocks(exposure, white balance, focus)
  C-->>M: Ok, or FailedPrecondition naming the locks not held
  M->>C: Capabilities()
  C-->>M: what the camera is doing now — a pinned exposure is what drops it to 15 fps (ADR 0045)
  Note over M,C: ticks pass and no frame is taken for burst.settleMs, while the camera converges
  loop one frame per tick, no faster than burst.intervalMs
    U->>M: OnMotion()
    break the camera has left the cell's cone (ADR 0075)
      M->>C: SetLocks(released)
      M-->>U: Guidance{node, "too fast"}, nothing kept, and the dwell runs again
    end
    M->>C: PeekPreviewFrame()
    C-->>M: FrameRef
    M->>Q: Score(frame)
    Q-->>M: QualityScore
    M-->>U: Guidance{node, "firing"}
  end
  M->>Q: Rank(candidates, policy)
  Q-->>M: ranking
  M->>C: SetLocks(released)
  M->>V: Evaluate(plan, candidates)
  V-->>M: CoverageState{satisfied, holes}
  M-->>U: Guidance{node, "cell done"} + updated coverage
  loop one tick for each photo
    M->>F: Demote(frame, spilled)
    M-->>U: Guidance{saving}
  end
  M->>M: write the session document
```

The burst rides on the tick the client was already making, because that is the only call made
often enough to pace one and a synchronous port cannot wait (ADR 0018). Arming is not firing: the
frames arrive over the ticks that follow, and the exposure lock is held across all of them —
including the first `settleMs` of them, during which no frame is taken at all. Applying a focus
lock makes a camera re-converge, and `PeekPreviewFrame` borrows the latest preview frame, so a
frame taken immediately is one from mid-refocus (ADR 0032).

Each frame is taken on the condition the burst was armed on, the camera inside the cell's cone,
because a burst files whatever the camera sees under the cell it was armed at. A frame that falls
due with the camera outside it drops the burst instead (ADR 0075), and so does a sensor that has gone
silent, since nothing then says where the camera points (ADR 0093).

During a phone call the browser can leave the camera open and send no pictures, and the viewfinder keeps
its last one. The page arms no burst then and says why. If it happens in the middle of a burst, the page
hands the core an empty frame, and the core drops the burst.

The page draws a ring on each cell in the picture, and an arrow at the edge of the screen towards the
cell to go to when its ring cannot be seen, with the angle to turn. That is the cell guidance names. The
camera is still in the cell it has just finished, and guidance names that one, so from there the arrow
points at the nearest cell that has no photos, or at one that was asked for again (ADR 0105, ADR 0106).

Note what the manager does *not* do: it does not decide what "best" means (V6), nor where a
reticle sits (V4), nor how bytes are stored (V11). It decides *when* to ask each of them — and the
demotion above is that rule rather than an exception to it. A ranked cell is finished, which is a
fact about the session's sequence and knowable nowhere else; what "cheaper" costs, whether there
is anywhere cheaper at all, and what happens when the frame is asked for again all stay inside
`IFrameStoreAccess` (ADR 0023). A retake whose document cannot be written is refused and keeps its photos.

### UC-2 · Retake a cell

"Retake this cell" in the review panel calls `RequestRetake(node, replace: false)`, folds the panel, and
starts the camera and the sensor again where the capture had stopped. The cell counts as open until a burst
fills it. Guidance leads back to it before any other open cell, and UC-1 runs for it. The new photos join the
old ones and are ranked with them. A cell keeps eight: the new ones, the one the user picked, and the best of
the rest. Nothing is written down about a retake that nobody made, so the cell is covered again in the next
session (ADR 0106). A retake is never a shutter that fires where the phone happens to point: `ArmBurst`
refuses while the camera is aimed elsewhere (ADR 0041).

With `replace: true`, which no screen asks for, the old photos are deleted first.

The panorama is then built again from the start. Showing the user *which* cells to retake, because
something moved through them, and rebuilding only what changed, are not built
([04 §4.8](04-runtime-topology.md)).

### UC-3 · Pick a different frame from the burst by hand

The Review Client shows a cell's candidates ranked best-first, each as a picture, with the ranking's
own pick called "best". `CaptureSessionManager.CandidatePreview` reduces a frame to something a canvas
can take, because no score says whether the thing the user wanted is even in the picture (ADR 0038). Choosing one is `ProjectManager.SetSelection(project, node, candidate)`, and the next
build uses it.

### UC-4 · No motion sensors (a laptop, or permission denied)

`IMotionSensorAccess.Capabilities()` reports `none`, or fails to answer. The page reports `none` when no
reading comes within two seconds, because a laptop has the same sensor constructors as a phone. It offers another
try, because a phone's sensor can be slower than that. `CaptureSessionManager`
refuses: `Begin` and `Resume` return `SensorUnavailable`, before either opens a camera, and the
page turns that into a sentence saying what is required and what is missing (ADR 0044).

Such a device could still take pictures, with the user aiming by eye. Nothing would check that a
cell's photos came from that cell's direction, and the mistake would only show in the stitched
result. A message is better than that. What would change it is an engine that tracks the camera from
frame to frame, and there is none. `CapturePlanSpec` still has a `motion` field for such a device, and no
planner reads it.

A session's first ticks arrive before its first reading, and then `PoseSample.confidence` is zero.
That means "no aim yet": guidance seeks, no cell is held, and nothing can be armed.
`CaptureGuidance.aimKnown` tells the page, which parks its reticle meanwhile. A pose the build could
not use counts as no aim too (ADR 0065).

### UC-5 · Coming back to a capture a phone call interrupted

At load the Capture Client calls `ProjectManager.List()` and looks for the newest project that has a
session whose photos are on this device (`photosMissing` is not set, ADR 0083).
One that this build cannot read (`sessionUnreadable`) is not offered either: UC-6 says why beside it. If
there is one, "Resume last capture" is the button that stands out. "Start a new capture" is beside it, and
leaves the stored ones alone.
It asks first only where the new capture could not be kept: nothing is being saved, there is no place for
photos, or too little room (ADR 0104). If the listing failed, the page says that it could not tell
(ADR 0078).

Resuming needs the same press as starting, because the browser asks for the camera and the sensor on
a press. The page then asks for the sensor, waits for its first reading, opens the camera, tells the
core what it got, and calls `CaptureSessionManager.Resume(project)`. The manager reads the document it
wrote, takes the plan from it cell for cell (ADR 0077), and hands the frames it names back to the store,
so the cells already captured keep counting (ADR 0029).

The two calls answer different questions: the first whether to offer, the second is the only one
that hands back a session. When `Resume` refuses, the page says why. Most reasons can change by the
next press, such as another tab holding the camera or the photos. Three cannot change while the page is
open: a document from a newer version of the app, a capture or its photos that were deleted, and a missing
sensor (ADR 0039). No refusal touches
the stored capture.

A session outlives its camera. When the camera is taken away, the page goes out of sight or the sphere
is complete, the page stops the loop, the sensor and the camera. "Go on", coming back, or a fill that
adds cells starts them again on the same session, without a call to `Resume`. While the loop runs the page
asks the browser to keep the screen on, since nobody touches a phone that is held still, and one that locks
itself hides the page. A browser that refuses is left to it.

### UC-6 · The captures on the phone

The Library Client draws what `ProjectManager.List()` answers: each capture's title, which is when it was
made, how many of its cells are done, and why it cannot be opened where it cannot. The page reads the list
again when a session begins, stops or ends, and when the panel is opened. Without a capture there is no
list, and the first start has one button.

Opening a capture ends the one that is open. The page lets the core write the last photos, cancels a build,
calls `CaptureSessionManager.End`, and then resumes the other as UC-5 does. It asks first where the disk has
refused some of the photos or the browser keeps none, because those are lost with the session. A new capture
in place of the open one asks the same, before anything about the new one.

Deleting a capture asks first. An open one is ended before `ProjectManager.Delete`, because a session without
its photos has nothing left to do.
