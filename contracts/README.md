# Contracts

The interfaces *are* the architecture. They are written before implementations and reviewed as
prose; a change here is an architectural change, not a refactor.

`contracts/cpp` is the **include root** — the build puts it on the include path and the core
consumes these headers directly. They are never copied into `core/include`, because two copies of
an interface is exactly the drift problem the contract check exists to prevent (ADR 0008).

## Layout

One interface per header. That is not tidiness: the layer check works at header granularity, and
under an aggregate `managers.h` a manager *calling* another manager is indistinguishable from a
manager *implementing* its own interface.

```
cpp/sphanorama/
  types.h                    every value type in one include
  types/                     the value types by topic: status (with Result<T> and SPH_TRY) · ids ·
                             geometry · motion · frames · plan · candidates · guidance · …
  wire.h · codec.h           the binary wire format and its generated codec (ADR 0013)
  utilities/                 clock
  engines/                   coverage_planner · pose · frame_preview · frame_quality ·
                             registration · composition
  managers/                  capture_session · panorama_build · project
  resource_access/           camera · motion_sensor · frame_store · project_store ·
                             image_codec · export
ts/contracts.d.ts            the subset that crosses the WASM boundary
```

`types/` holds **only** data and the interface headers hold **only** interfaces. Data has no
layer — `GlobalSolution` is produced by the registration engine and consumed by the composition
engine — so putting shared value types anywhere else would force an engine-to-engine dependency
that the layer rules forbid, for no reason other than where a struct was written down.

## Markers

The boundary has two directions, so an interface carries up to two markers:

- `// @boundary` — mirror this interface into TypeScript.
- `// @facade` — *also* generate dispatch for it, because the client calls into it.

Only managers carry `@facade`. The camera, the project store and the export are mirrored because the
browser implements them, and dispatching one would generate a call into a runtime that has no such
thing. The other resource accesses are not mirrored: the motion sensor's samples cross as flat
numbers, and the frame store and the codec exist only inside the core.

## Rules

1. **C++ is the source of truth.** `ts/contracts.d.ts` is **generated** by
   `tools/contract_gen.py`, along with both halves of the wire codec and the facade dispatch —
   never edit it. Change the C++ header, run the generator, and commit the output with it;
   `contract_gen.py --check` fails CI on drift.
2. **No frames in a contract.** Frames cross as `FrameRef` handles. `IFrameStoreAccess::Pin` is
   the only way to reach a frame's bytes, and only inside the core. Two images leave, each as a
   `FramePreview`, because a page has no frame store to resolve a handle against:
   `CandidatePreview`'s, at most `kFramePreviewMaxEdge` (256) pixels on its long edge (ADR 0038), and
   `PanoramaPreview`'s, at most 2048 pixels wide (ADR 0071). The rule is about cost, and the
   reduction is what pays it.
3. **No exceptions.** Everything fallible returns `Result<T>`; a bare `return status;` propagates
   a failure out of any `Result<U>`-returning function, and `SPH_TRY` unwraps or propagates. The
   core is compiled `-fno-exceptions` with one translation unit excepted by name — the OpenCV-backed
   registration engine, which catches `cv::Exception` at its own edge so that nothing above it ever
   sees one (ADR 0052). No contract changes shape because of it.
4. **Managers are the client's only surface.** If a client needs an engine, either the client is
   doing business logic, or a manager method is missing.
5. **A resource access can be implemented natively.** Anything that cannot be is not a resource access;
   it is a browser detail that leaked. Which ones have an implementation of their own for the browser is
   in [03 §3.5](../docs/03-architecture.md).
6. **Declare only what somebody calls.** A method comes in with its first caller, so that its shape is
   decided by a use (ADR [0089](../docs/adr/0089-contracts-declare-only-what-is-called.md)).

Read [`../docs/03-architecture.md`](../docs/03-architecture.md) before changing anything here.
