# 1. Scope

What we set out to build. [The roadmap](06-roadmap.md) says how much of it works.

## 1.1 Product goals

| # | Goal | Why it shapes the architecture |
| - | ---- | ------------------------------ |
| G1 | Guided sphere capture in a mobile browser, no install | Client layer is a PWA; no native SDK dependency may leak into business logic |
| G2 | **Burst per reticle**, best frame chosen automatically, overridable by the user | A capture cell owns a *set* of candidates, not a frame. Selection is a distinct, swappable algorithm |
| G3 | **Retake any region** without re-shooting the sphere | The build must be able to redo one cell, not only the whole sphere |
| G4 | Parallax / moving-object ghosts are detectable and fixable | Multiple candidates per cell are a *signal*, not just a quality pool: disagreement between them localises movers |
| G5 | Everything on-device | No network service in the service map. Storage, compute and export are all local resources |
| G6 | Fast enough to feel like a camera | Heavy work is C++ compiled to WebAssembly with SIMD, in a worker. The page's own thread only passes data along |
| G7 | Standard output | Equirectangular JPEG with XMP `GPano` metadata, so Google Photos, Facebook and VR viewers read it directly |

## 1.2 Explicit non-goals (v1)

- No server, no account, no cloud stitch fallback.
- No video / 360 video.
- No multi-camera or external camera rigs.
- No HDR bracketing per cell. The burst is same-exposure. [02 §2.2](02-volatility-map.md) says where
  bracketing would go.
- No editing suite (crop, tone curves). Export is the boundary.

## 1.3 Target devices and the constraints they impose

| Constraint | Consequence |
| ---------- | ----------- |
| iOS Safari and current Chrome require a user gesture for `DeviceOrientationEvent.requestPermission()` | Sensor access is a permission-gated ResourceAccess with an explicit "unavailable" mode, asked for before the camera and during the gesture. A capture *requires* one: without it the session is refused and the page says what is missing, because a sphere whose cells are labelled with directions nobody measured is worse than a message (ADR [0044](adr/0044-a-capture-needs-a-motion-sensor.md)) |
| WebAssembly threads need `SharedArrayBuffer`, which needs response headers (COOP/COEP) that GitHub Pages cannot send | **There are no threads.** One single-threaded build ships (ADR [0088](adr/0088-one-build-ships.md)) |
| Mobile WebAssembly heaps are bounded (often well under 1 GB), and running out kills the tab | Frames are never all in memory. A finished cell's frames go to a file on the device (OPFS), and the frame store that does this is a component of its own, not an optimisation |
| A sphere of 38 cells, five frames each, is about 9 GB uncompressed at 12 megapixels | Frames are capped at 1280 pixels on the long edge. That makes it about 0.9 GB, and it is on disk |
| Phones drift: gyro bias, rolling shutter, unknown lens intrinsics | The focal length is *fitted* for each capture, not configured (ADR 0095). Sensor pose is a prior, never ground truth |

## 1.4 Glossary

One meaning each, in the code and in these documents.

| Word | Means | Not to be confused with |
| --- | --- | --- |
| **Cell** | One direction on the sphere that the user is guided to, and everything captured there. The unit of capture and of a retake. **In code it is a `CoverageNode`, and its number is a `NodeId`** | |
| **Node** | The code's name for a cell. Prose says "cell" | A node of the build graph, which is not built |
| **Plan** | The list of cells for one capture, laid out for one lens | |
| **Cone** | How close to a cell's direction the phone must point before a photo counts as that cell's. A few degrees | What the photo shows, which is about 66° wide |
| **Burst** | The five photos taken at a cell in about half a second | |
| **Candidate** | One photo of a cell, with where the phone pointed and its quality scores. A cell keeps at most eight | |
| **Pick** (`Selection`) | The candidate the user chose for a cell. Where there is none, a build takes the best-ranked one | |
| **Build** | Turning a capture into a panorama. It runs in steps and first draws a preview | A CMake or npm build |
| **Gap** | A part of the sphere that no photo covers, found by a build once it knows where the photos really pointed. The user can fill it with an extra cell | An open cell, which was planned and is not captured yet |
| **Frame** | The pixels of one photo, held by the frame store. Contracts pass a `FrameRef`, a handle to it | |
| **Tier** | Where a frame's bytes are: in memory, or spilled to the file on the device. In the code that decides which tab owns that file, "the tier" is the file itself | `QualityTier`, which is how good a build should be |
| **Cooling** | Moving a finished cell's frames out of memory into that file | |
| **Prior** | The sensor's guess of where a photo pointed. It starts and limits the search for the true answer and is never taken as the answer | |
