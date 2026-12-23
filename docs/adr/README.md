# Architecture decision records

An ADR records one decision that is expensive to reverse: what we knew, what we chose, what it costs,
and what we turned down and why. A new component, a changed contract or a new dependency needs one;
[docs/00](../00-principles.md) has the full list, under "When an ADR is required". It is four short
sections in under 400 words. [0003](0003-candidate-sets-not-frames.md) is the model.

**An ADR is not edited to agree with the present.** When a later one changes it, its Status line gains
a pointer and the text stays. A sentence that was wrong when it was written gets a dated correction
below it. Nine records about the accuracy harness (0049, 0050, 0053, 0055 to 0057 and 0059 to 0061)
were shortened in December 2026; git has the long versions.

The Status column says what became of a record after it was written.

| ADR | Title | Status | In short |
| --- | ----- | ------ | -------- |
| [0001](0001-decompose-by-volatility.md) | Decompose by volatility, not by function | accepted | Each kind of change has one owner, in layers with enforced call rules. |
| [0002](0002-cpp-wasm-core-ts-shell.md) | C++/WASM core, TypeScript resource-access adapters | accepted; amended by 0087 and 0089 | One C++ core, compiled to WebAssembly; TypeScript adapts what only the browser has. |
| [0003](0003-candidate-sets-not-frames.md) | A capture cell owns a set of candidates, not a frame | accepted | Every burst frame is kept with its pose and score, and selection is separate. |
| [0004](0004-build-as-incremental-graph.md) | A build is a fingerprinted DAG, not a pipeline run | accepted | Each step is keyed by its inputs, so a retake rebuilds only what follows it. |
| [0005](0005-opencv-piecemeal-not-stitching-module.md) | Use OpenCV algorithms piecemeal; do not use its `stitching` module | accepted | Six OpenCV modules. The stitcher cannot rebuild in part, use sensor priors or avoid movers. |
| [0006](0006-no-exceptions-result-type.md) | `Result<T>` everywhere; no exceptions across layers or the WASM boundary | accepted; narrowed by 0052 | A failure is a status from a closed list, which a caller can branch on. |
| [0007](0007-tests-and-docs-are-gated.md) | Tests and documentation are gated, not left to discipline | accepted | CI fails on a broken layer rule, contract drift or an oversized module. |
| [0008](0008-contracts-are-the-include-path.md) | One interface per header, and contracts are the include path | accepted | `contracts/cpp` is on the include path, and nothing is copied into `core/`. |
| [0009](0009-the-cpp-header-is-the-idl.md) | The C++ header is the IDL | accepted | A strict parser reads the headers and generates the TypeScript side. |
| [0010](0010-resource-access-contract-suites.md) | Resource access is verified by a shared contract suite | accepted | Every implementation of a port, fakes included, passes the same tests. |
| [0011](0011-single-threaded-build-for-github-pages.md) | Two WASM builds; GitHub Pages gets the single-threaded one | superseded by 0088 | Pages cannot send the headers threads need, and a threaded build hangs without them. |
| [0012](0012-c-abi-boundary-not-embind.md) | The WASM boundary is a C ABI over the shared heap, not Embind | accepted | Plain `extern "C"` functions over scalars and heap offsets. |
| [0013](0013-generated-binary-codec.md) | The boundary marshals a generated binary codec, not JSON or FlatBuffers | accepted; amended by 0086 | C++ and TypeScript codecs come from one parse, so they cannot disagree. |
| [0014](0014-synchronous-ports-over-a-resident-host.md) | Resource-access ports are synchronous over a resident host | accepted; amended by 0019 and 0079 | Data sits in memory beside the core, and is saved after the call returns. |
| [0015](0015-absolute-orientation-in-the-imu-sample.md) | The IMU sample carries an absolute orientation, and the browser fills it | accepted | The browser gives an attitude rather than rates, so the sample carries one. |
| [0016](0016-pose-state-is-a-value-the-manager-owns.md) | Pose state is a value the manager owns, not a member of the engine | accepted | The manager hands the engine its state and keeps what comes back. |
| [0017](0017-the-motion-port-reports-the-viewfinders-attitude.md) | The motion port reports the viewfinder's attitude, as a quaternion | accepted; amended by 0074 | Screen rotation is applied before the core sees the attitude. |
| [0018](0018-the-burst-is-paced-by-the-manager-over-a-resident-frame.md) | A burst is paced by the manager over a resident preview frame | accepted; amended by 0032 and 0089 | One frame a tick, taken from the preview, so nothing waits inside the core. |
| [0019](0019-the-core-runs-in-a-worker.md) | The core moves to the worker it was always specified to run in | accepted | The page stays responsive, and the worker can use the browser's synchronous files. |
| [0020](0020-the-spill-destination-is-a-seam-inside-the-frame-store.md) | Where a spilled frame goes is a seam inside the frame store, not a port beside it | accepted; narrowed by 0030 | The store owns spilling, and a small sink says where the bytes go. |
| [0021](0021-the-pixel-path-crosses-by-transfer-and-lands-in-the-frame-store.md) | Pixels cross by transfer, and the camera port is what puts them in the store | accepted; amended by 0089 | The page transfers a buffer to the worker, which copies it into the store. |
| [0022](0022-a-lock-is-confirmed-before-a-burst-and-released-after-it.md) | A camera lock is confirmed before a burst and merely posted after it | accepted | The page reads the camera back to see that a lock took, then arms. |
| [0023](0023-a-committed-cell-is-cooled-by-the-session.md) | A committed cell is cooled by the session, not evicted by the store | accepted; amended by 0089, 0093 and 0096 | Once a cell is ranked, its frames move out of the heap. |
| [0024](0024-orientation-and-rates-are-fused-and-the-bias-is-state.md) | The pose engine fuses attitude with rates, and the gyroscope's offset is session state | accepted; amended by 0074 | The gyroscope smooths the attitude, and the attitude teaches the gyroscope's offset. |
| [0025](0025-a-sample-says-whether-its-rate-was-measured.md) | A sample says whether its rate was measured, and the capability stops deciding | accepted; extended by 0074 | A missing rate and a rate of zero are different things. |
| [0026](0026-candidates-come-back-ranked.md) | A cell's candidates come back ranked, and the review client reads that order | accepted; amended by 0070 and 0089 | The first candidate is the automatic pick, so the page decides nothing. |
| [0027](0027-guidance-aims-at-what-is-missing.md) | Guidance aims at what is missing | accepted; partly superseded by 0041 | Guidance knows what is captured, and says when the sphere is done. |
| [0028](0028-markers-are-drawn-in-the-box-the-video-is-painted-in.md) | Markers are drawn in the box the video is painted in | accepted | The overlay follows the crop that fills the screen with the video. |
| [0029](0029-a-session-is-resumed-by-the-manager-that-owns-one.md) | A session is resumed by the manager that owns one, and its frames are adopted back | accepted; amended by 0077 and 0093 | The capture is written down at every cell, and a reload can continue it. |
| [0030](0030-the-spill-tier-is-resident-and-carries-its-own-index.md) | The spill tier has a resident name and carries its own index | accepted; narrowed by 0063 | A reload finds the frames under a fixed file name and an index beside it. |
| [0031](0031-a-lock-is-asked-for-one-at-a-time.md) | A lock is asked for one at a time, with a fallback, and a refusal is remembered | accepted; amended by 0096 | A mode the camera refuses no longer takes the others down with it. |
| [0032](0032-a-burst-waits-for-the-camera-before-its-first-frame.md) | A burst waits for the camera before its first frame | accepted | The camera refocuses when locked, so the first frame waits for it to settle. |
| [0033](0033-what-the-camera-offers-is-reported-not-consulted.md) | What the camera offers is reported, and never used to decide what to ask for | accepted | Shown beside a refusal, so a report from a phone explains itself. |
| [0034](0034-a-new-capture-empties-the-tier-a-resumed-one-does-not.md) | A new capture empties the spill tier; a resumed one does not | accepted | Otherwise the new capture's frames would overwrite the old one's under the same names. |
| [0035](0035-the-tier-says-which-capture-it-is-holding.md) | The spill tier says which capture it is holding, and a resume checks | accepted | A token in the tier and in the session document; a resume refuses a mismatch. |
| [0036](0036-a-resumable-capture-is-visible-in-the-project-listing.md) | A resumable capture is visible in the project listing | accepted; amended by 0078, 0081, 0083 and 0094 | The page can offer to continue a capture without trying to first. |
| [0037](0037-a-cell-keeps-only-what-it-can-still-rank.md) | A cell keeps only as many candidates as it can still rank | accepted; amended by 0089 and 0096 | The best eight, so that retakes do not grow a cell without end. |
| [0038](0038-a-frame-leaves-the-core-reduced-and-a-new-engine-reduces-it.md) | A frame leaves the core reduced, and a new engine is what reduces it | accepted; amended by 0089 | The page gets small previews to show, never a full frame. |
| [0039](0039-a-refused-resume-keeps-its-offer-unless-only-a-build-could-change-it.md) | A refused resume keeps its offer unless only a new build could change it | accepted; narrowed by 0044 | The offer goes only where pressing it again could not help. |
| [0040](0040-a-selection-is-read-back-from-the-core.md) | A selection is read back from the core, not remembered by the client | accepted | The review strip shows the pick that was stored, not the one it asked for. |
| [0041](0041-aim-decides-which-cell-a-burst-belongs-to.md) | Aim decides which cell a burst belongs to | accepted; narrowed by 0044, extended by 0075 | A burst fills the cell the camera is inside, or is refused. |
| [0042](0042-with-no-aim-coverage-decides-alone.md) | With no aim, coverage decides alone | superseded by 0044 | What guidance did on a phone with no motion sensor. |
| [0043](0043-the-dwell-that-fires-a-burst-is-the-cores.md) | The dwell that fires a burst is the core's, and the page only obeys it | accepted; amended by 0044 | Two seconds held on a cell fires the burst, and nobody presses anything. |
| [0044](0044-a-capture-needs-a-motion-sensor.md) | A capture needs a motion sensor, and says so when there is none | accepted | A sphere labelled with directions nobody measured is worse than a message. |
| [0045](0045-a-capability-that-changes-is-re-asked.md) | A capability that changes is re-asked, not remembered | accepted | Locking the exposure can halve the frame rate, so the burst asks again after it. |
| [0046](0046-the-lens-is-a-utility-and-an-uninvertible-pixel-is-refused.md) | The lens is a utility, and a pixel it cannot invert is refused | accepted | `camera_model` maps directions to pixels and back, and never guesses. |
| [0047](0047-opencv-is-fetched-pinned-and-trimmed-and-earns-its-place-on-a-cross-check.md) | OpenCV is fetched, pinned and trimmed, and earns its place on a cross-check | accepted; partly superseded by 0052 and 0069 | Built from source at one commit; first used to check our lens model. |
| [0048](0048-the-python-tooling-runs-through-uv.md) | The Python tooling runs through uv | accepted | One committed lock file fixes the interpreter and every package. |
| [0049](0049-accuracy-is-measured-with-the-gauge-removed.md) | Accuracy is measured with the gauge removed, and the median is the number | accepted; eigensolver moved by 0062 | A panorama has no north, so the common rotation comes off before scoring. |
| [0050](0050-the-dataset-renderer-re-implements-the-lens-on-purpose.md) | The dataset renderer re-implements the lens on purpose, and numpy arrives in a group | accepted; panorama replaced by 0059 | A dataset rendered through the code under test would hide a shared error. |
| [0051](0051-a-feature-set-points-at-frames-not-at-buffers.md) | A feature set points at frames, not at buffers | accepted; extended by 0058 | Descriptors live in the frame store, and the caller gives them back. |
| [0052](0052-opencv-enters-the-core-behind-a-build-flag.md) | OpenCV enters the core behind a build flag, and the browser gets a null registration | accepted; partly superseded by 0069, 0071 and 0088 | One file calls OpenCV with exceptions on and turns them into results. |
| [0053](0053-the-harness-reads-its-own-datasets.md) | The harness reads its own datasets, against a fixture its own writer produced | accepted | A small committed dataset checks the C++ reader against the Python writer. |
| [0054](0054-pairwise-estimation-takes-the-lens.md) | `EstimatePairwise` takes the lens, because a rotation cannot be recovered without one | accepted | Matched pixels fix a rotation only together with the lens. |
| [0055](0055-the-accuracy-test-renders-its-own-dataset.md) | The accuracy test renders its own dataset and skips without the generator | accepted | A measurement dataset is never committed. CI fails if the measurement did not run. |
| [0056](0056-accepted-is-a-weak-edge-not-a-refusal.md) | `accepted` says a minority backs the answer, and a refusal says there is no answer | accepted; narrowed by 0065, amended by 0095 | Weak answers come back marked, with the share of matches behind them. |
| [0057](0057-the-retracted-figures-are-recorded-here-not-in-the-roadmap.md) | The first accuracy figures measured the prior, and the retraction lives here | accepted | The rule for withdrawing any published figure, and the first one withdrawn. |
| [0058](0058-a-feature-set-names-its-extractor.md) | A feature set names its extractor, opaquely | accepted | Features from two different detectors are refused, not matched. |
| [0059](0059-the-measurement-is-made-in-a-photograph.md) | The measurement is made in a photograph, and the photograph says where it came from | accepted; checker retired by 0090 | A checkerboard repeats, so matches in it mislead. The photograph is CC0. |
| [0060](0060-a-reachability-claim-in-prose-is-retracted-and-pinned.md) | The refused-row reachability figure was wrong, and is pinned by a test now | accepted; one figure retracted by 0061 | A published figure is asserted by a test, not left as prose. |
| [0061](0061-the-half-pixel-convention-gap-is-measured-and-kept.md) | The half-pixel convention gap is measured, and kept until its cost can be paid | accepted | Correcting the offset makes the accuracy table worse, because two errors cancel in it. |
| [0062](0062-the-rotation-solver-is-a-utility-and-the-eigensolver-moves-into-the-core.md) | The rotation solver is a utility, and the eigensolver moves into the core | accepted; figures withdrawn by 0064, extended by 0065, amended by 0102 | Averaging rotations needs no OpenCV, so it is not in the engine. |
| [0063](0063-a-reload-waits-for-the-resident-spill-pair.md) | The resident spill pair is handed to the page that replaces its holder | accepted | A Web Lock decides which page may open the spilled frames. |
| [0064](0064-the-solver-chooses-each-pieces-gauge-every-sweep.md) | The rotation solver chooses each piece's gauge from its anchors every sweep | accepted; amended by 0095 | Light priors still decide which way the reconstruction faces. |
| [0065](0065-refine-solves-rotations-and-passes-the-lens-through.md) | `Refine` solves rotations, ties each prior to its frame, and passes the lens through | accepted; partly superseded by 0066; amended by 0089 and 0095 | Accepted pairs give the shape, and the priors decide which way it faces. |
| [0066](0066-refine-fits-the-focal-length-from-the-ring.md) | `Refine` fits the focal length, from the inlier matches each pair now carries | accepted; amended by 0095 | One pair cannot see a wrong focal length. A closed loop can. |
| [0067](0067-a-device-keeps-its-lens-and-a-fit-must-beat-it.md) | A device keeps its lens, and a fit is taken only where it is surer than the lens it replaces | superseded by 0095 | A lens carries its uncertainty, and good fits improve the one kept. |
| [0068](0068-a-preview-is-composed-from-the-frames-it-is-handed.md) | A preview is composed from the frames it is handed, each direction from the frame looking at it most squarely | accepted; amended by 0089 and 0101 | No blending, so a wrong rotation shows as a step. |
| [0069](0069-opencv-is-cross-compiled-for-the-browser.md) | OpenCV is cross-compiled for the browser, and the registration table is measured there | accepted; partly superseded by 0088 | Registration adds about 556 KB, and scores the same in WebAssembly. |
| [0070](0070-a-build-reads-the-capture-and-is-paced-by-poll.md) | A build reads the capture's document, and is paced one step per `Poll` | accepted; amended by 0071, 0082, 0085, 0089 and 0094 | One frame a cell and one step a call, so no build blocks the core. |
| [0071](0071-the-browser-builds-a-preview-and-shows-it.md) | The browser builds a preview, with ORB, and the page is handed its pixels | accepted; partly superseded by 0088 | ORB, because a preview cannot show what the slower detectors gain. |
| [0072](0072-the-guidance-roll-is-measured-from-level.md) | The guidance roll is measured from level, faded out near the poles | accepted | Level reads the same whichever cell is the target. |
| [0073](0073-a-tie-names-its-whole-piece.md) | A tie names its whole piece | accepted; amended by 0080 | If one frame was placed by chance, so was everything joined to it. |
| [0074](0074-heading-is-trusted-slowly-and-tilt-quickly.md) | The compass's heading is trusted slowly and gravity's tilt quickly | accepted; extended by 0092 | An indoor compass creeps and gravity does not. |
| [0075](0075-a-burst-frame-is-taken-only-on-its-cell.md) | A burst's frames are taken only on its cell, and a ring closes where it is widest | accepted; amended by 0076 and 0093 | A frame that falls due while aimed elsewhere drops the burst. |
| [0076](0076-the-planner-checks-its-own-plan.md) | The planner checks its own plan | accepted; amended by 0077 | If any direction is left uncovered, the rings are laid closer and checked again. |
| [0077](0077-a-capture-keeps-the-plan-it-was-begun-with.md) | A capture keeps the plan it was begun with | accepted; extended by 0086 | The plan's cells are saved, because a newer planner would lay others. |
| [0078](0078-a-failed-read-is-not-an-absent-session.md) | A failed read is not an absent session | accepted; amended by 0079, extended by 0081 | A new capture could erase one the store merely failed to read. |
| [0079](0079-the-page-says-whether-it-is-saving-now.md) | The page says whether it is saving now | accepted | A store that stops saving during a capture is reported at once. |
| [0080](0080-a-tie-is-judged-with-a-measured-margin.md) | A tie is judged with a measured margin, and an echo is not evidence | accepted | Rounding tilts an exact tie, so near ties count as ties. |
| [0081](0081-the-store-issues-project-ids.md) | The store issues project ids, from the clock | accepted; extended by 0083 | Two open tabs no longer give two captures the same number. |
| [0082](0082-a-lens-is-read-as-each-frame-was-held.md) | A lens is read as each frame was held | accepted | A capture still builds if the phone was turned partway through. |
| [0083](0083-the-offer-is-the-newest-capture-this-tier-holds.md) | The capture offered back is the newest one this page's tier holds | accepted; amended by 0094 | A capture whose frames are elsewhere is not offered. |
| [0084](0084-gaps-are-found-after-a-build-and-filled-by-new-cells.md) | Gaps are found after a build, and filled by new cells | accepted; amended by 0085, 0086 and 0089 | Only the solved rotations show where the sphere is open. |
| [0085](0085-a-build-judges-its-gaps-in-a-step-of-its-own.md) | A build judges its gaps in a step of its own | accepted; amended by 0086 | The page says how much is open and how many frames would close it. |
| [0086](0086-a-fill-appends-cells-to-the-live-session.md) | A fill appends cells to the live session's plan | accepted; amended by 0089 | Each gap becomes a cell to shoot, and no existing cell moves. |
| [0087](0087-an-export-is-a-jpeg-the-core-writes-and-tags-as-a-sphere.md) | An export is a JPEG the core writes and tags as a sphere | accepted; amended by 0089 and 0094 | The browser's own encoders answer too late for a synchronous call. |
| [0088](0088-one-build-ships.md) | One build ships, and it deploys when CI is green | accepted | The single-threaded module is the only one, and CI deploys what it tested. |
| [0089](0089-contracts-declare-only-what-is-called.md) | Contracts declare only what is called | accepted; amended by 0094 | A method nothing calls is deleted, and returns with its first caller. |
| [0090](0090-six-checkers-are-retired.md) | Six checkers are retired | accepted | What they guarded was smaller than they were. |
| [0091](0091-a-throw-ends-the-core.md) | A throw ends the core, and only text crosses as text | accepted | After one, the core is half changed. Bytes that are not UTF-8 come back from the browser changed. |
| [0092](0092-a-page-and-a-core-compare-their-contracts.md) | A page and a core compare their contracts before either calls the other | accepted | They are cached separately, and each reads the other's bytes by position. |
| [0093](0093-a-burst-needs-a-live-sensor-and-a-refused-spill-is-said.md) | A burst needs a live sensor, and a refused spill is said | accepted | A silent sensor drops a burst, and guidance says when photos are not reaching the disk. |
| [0094](0094-a-capture-is-read-in-one-place.md) | A capture is read in one place | accepted | One answer to whether a project exists and whose photos are stored. |
| [0095](0095-spread-features-a-tight-prior-and-a-solver-that-drops-a-wrong-pair.md) | Spread features, a tight prior, and a solver that drops a wrong pair | accepted; amends 0056 and 0064 to 0066, supersedes 0067 | A room with little texture is placed, and one wrong pair no longer bends the sphere. |
| [0096](0096-a-burst-is-ranked-as-a-whole.md) | A burst is ranked as a whole | accepted | Sharpness and exposure mean something only beside the other frames. |
| [0101](0101-a-preview-pixel-is-the-mean-of-what-it-covers.md) | A preview pixel is the mean of what it covers | accepted; amends 0068 | One point of a finer frame keeps its noise and draws stripes that are not there. |
| [0102](0102-the-norm-is-one-compiled-function.md) | The norm of a quaternion is one compiled function | accepted; amends 0062 | Every caller gets one rounding, without a slow routine in WebAssembly. |
