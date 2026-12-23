# 2. Volatility analysis

iDesign decomposes by **what is likely to change**, not by what the system does. Functional
decomposition ("CaptureService, StitchService, ExportService") would spread every future change
across every component. Below is the axis list that produced the service map in
[03-architecture.md](03-architecture.md).

Each axis names: what varies, over what dimension it varies, and which single component is meant
to absorb that variation. If a change requires touching two components, one of them is in the
wrong place.

## 2.1 Axes of volatility

| # | Volatility | Varies over | Encapsulated by |
| - | ---------- | ----------- | --------------- |
| V1 | **How a capture session is sequenced** — reticle order, when a cell is accepted, what the guidance says, retake flow, auto vs manual shutter, **and which devices a capture is served on at all** | Product iteration, UX research, accessibility modes, what the pipeline below can honestly do with a frame | `CaptureSessionManager` |
| V2 | **How a panorama is built** — the order of the steps, which ones run, quality against speed, redoing one cell or the whole sphere | Device class, user's "fast preview vs final render" choice | `PanoramaBuildManager` |
| V3 | **What a saved project is and how its lifecycle runs** — listing, deleting, versioning, export targets | Product features, platform sharing APIs | `ProjectManager` |
| V4 | **How the sphere is tessellated and coverage is judged** — ring/FoV layout vs geodesic, overlap targets, hole detection, which cell needs a retake | Lens FoV, capture strategy research, quality bar | `CoveragePlannerEngine` |
| V5 | **How orientation is estimated** — complementary vs Madgwick vs EKF fusion, gyro-only, vision-only | Device sensor quality, browser API availability | `PoseEngine` |
| V6 | **What makes a frame "the best of the burst"** — sharpness metric, motion-blur estimate, exposure agreement, mover-content penalty, user override | Algorithm research; this is the feature most likely to be tuned | `FrameQualityEngine` |
| V7 | **How frames are aligned** — ORB/AKAZE/SIFT, matcher, RANSAC model (homography vs pure rotation), sensor-prior weighting, global refinement | Algorithm research, speed/quality tiers | `RegistrationEngine` |
| V8 | **How pixels become one image** — exposure compensation, seam finding, ghost masking, blend (feather/multiband), projection (equirect/cubemap), resampling | Algorithm research and output format | `CompositionEngine` |
| V9 | **Where camera frames come from** — a canvas over `getUserMedia` today; `ImageCapture`, WebCodecs `VideoFrame` or files instead | Browser API churn, headless testing | `ICameraAccess` |
| V10 | **Where motion data comes from** — `DeviceOrientation`, `DeviceMotion`, Generic Sensor API, replayed log, none | Browser/OS, permissions | `IMotionSensorAccess` |
| V11 | **Where pixel bytes live** — the WebAssembly heap or a file on the device (OPFS) today; compressed, or on the GPU | Memory pressure, device class | `IFrameStoreAccess` |
| V12 | **Where project metadata is persisted** — IndexedDB, OPFS, in-memory (tests) | Platform quota behaviour | `IProjectStoreAccess` |
| V13 | **How images are encoded and metadata written** — which codec, JPEG or another format, XMP GPano | Format support, output requirements | `IImageCodecAccess` |
| V15 | **How a result leaves the device** — download, Web Share, File System Access, clipboard | Platform APIs | `IExportAccess` |
| V16 | **How a stored frame is made small enough to look at** — the reduction factor, the filter, the pixel format it lands in | The surface doing the reviewing, and what a crossing costs | `FramePreviewEngine` |
| V17 | **What this device's camera is known to be** — the lens kept between captures and how one more capture amends it | Device, the browser's camera identity, how estimates are combined | `utilities/kept_lens` (ADR 0067). Nothing calls it yet, so no lens is kept |

The code cites these numbers, so a number is never reused. V14 was where heavy work executes. It has
one answer today, the CPU of the core's worker, and gets a component when there is a second one.

Three notes on where the borders are:

- **A device without a motion sensor** is V1's business, not V5's. It is a decision about whether to
  open a session at all (ADR 0044), not a way of estimating orientation.
- **Part of V7 lives in `core/src/utilities/`:** `rotation_averaging`, `quaternion_average` and
  `camera_model`. They are arithmetic that `RegistrationEngine` calls. The engine still decides whether
  and how frames are aligned.
- **How accuracy is measured, and how test datasets are made,** change too, and have no row. They are
  about how we test, and nothing in `core/src` reads them ([05 §5.5](05-toolchain-and-testing.md)).

## 2.2 Axes deliberately *not* given their own component

| Candidate | Why not |
| --------- | ------- |
| "HDR / bracketing" | It is a variation of V6 (what a burst contains and how candidates combine), plus V8 (how they merge). It gets a strategy inside those, not a service |
| "Stitching quality preset" | A *parameter* of V2, expressed in `BuildSpec` — not a new component |
| "Portrait vs landscape sphere" | A parameter of V4 |
| "Different UI skin / desktop layout" | Client-layer variation. Clients are cheap and expected to multiply |
| "A thumbnail is just a small composition" | It was the closest existing owner and it is not one. V8 is *many frames becoming one image* and every method of `ICompositionEngine` takes a `GlobalSolution`; a per-frame reduction for a screen shares the word "resampling" and nothing else, and putting it there would have a capture session calling the composition engine (ADR 0038) |

## 2.3 The trap this avoids

The obvious functional split is `Capture → Stitch → Export`. Under it, the three headline
features of this product land badly:

- *Burst per reticle* changes Capture **and** Stitch (which frame is "the" frame).
- *Retake a region* changes Capture **and** Stitch (partial invalidation) **and** Export.
- *Ghost removal* changes Stitch **and** requires Capture to have kept more than one frame.

Under the volatility decomposition, each lands in one place: `FrameQualityEngine` (V6),
`PanoramaBuildManager` (V2) and `CompositionEngine` (V8), with `CaptureSessionManager` merely
sequencing. That separation is the entire point of the exercise. The first is built; the other two
are not yet ([06](06-roadmap.md)).
