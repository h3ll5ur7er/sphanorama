/**
 * GENERATED FILE — DO NOT EDIT.
 *
 * Produced from the C++ contract headers by tools/contract_gen.py, which is the mechanism that
 * keeps this mirror from drifting (ADR 0009). To change anything here, change the header and
 * regenerate:
 *
 *     uv run tools/contract_gen.py
 *
 * Only interfaces marked `// @boundary` in C++ appear here: engines and the utilities bar never
 * cross into JavaScript.
 *
 * Identifiers are branded numbers rather than bigints; they are minted by the core and stay well
 * below 2^53. A capture's counter in `CaptureRevision` is a bigint, kept exact so that comparing it
 * for equality needs no argument about its range.
 */

export type Result<T> = { ok: true; value: T } | { ok: false; status: Status };

export type SessionId = number & { readonly __brand: 'SessionId' };

export type ProjectId = number & { readonly __brand: 'ProjectId' };

export type NodeId = number & { readonly __brand: 'NodeId' };

export type FrameId = number & { readonly __brand: 'FrameId' };

export type CandidateId = number & { readonly __brand: 'CandidateId' };

export type BuildId = number & { readonly __brand: 'BuildId' };

export type BufferId = number & { readonly __brand: 'BufferId' };

/** No exceptions cross a layer boundary; every fallible call returns Result<T>. */
export type StatusCode = 'Ok' | 'InvalidArgument' | 'NotFound' | 'FailedPrecondition' | 'Cancelled' | 'Unsupported' | 'SensorPermissionDenied' | 'SensorUnavailable' | 'CameraUnavailable' | 'FrameStoreExhausted' | 'StorageQuotaExceeded' | 'Busy' | 'RegistrationFailed' | 'InsufficientCoverage' | 'CodecFailure' | 'Internal' | 'NotAimed';

export interface Status {
  code: StatusCode;
  /** which service reported it */
  component: string;
  /** human-readable, never parsed */
  detail: string;
}

export interface Vec3 {
  x: number;
  y: number;
  z: number;
}

export interface Quat {
  w: number;
  x: number;
  y: number;
  z: number;
}

/**
 * A guess from a field of view until a build scales its focal length (`GlobalSolution::focalScale`),
 * never configured by hand: phone lenses are unknown.
 */
export interface Intrinsics {
  fx: number;
  fy: number;
  cx: number;
  cy: number;
  /** Brown-Conrady */
  k1: number;
  /** Brown-Conrady */
  k2: number;
  /** Brown-Conrady */
  k3: number;
  /** Brown-Conrady */
  p1: number;
  /** Brown-Conrady */
  p2: number;
  width: number;
  height: number;
  /** 0 == global shutter / unknown */
  rollingShutterLineTimeNs: number;
}

export interface ImuSample {
  timestampNs: number;
  /** rad/s */
  angularVelocity: Vec3;
  /** m/s^2 */
  acceleration: Vec3;
  hasMagnetometer: boolean;
  magneticField: Vec3;
  /** What a platform that fuses its sensors itself reports, which is what a browser does. */
  hasOrientation: boolean;
  orientation: Quat;
  /**
   * Whether `angularVelocity` is a measurement. Zero is a real rate, so an empty field cannot say
   * whether the device is still or nobody looked (ADR 0025).
   */
  hasAngularVelocity: boolean;
  /**
   * How far the page is turned under the device, in degrees. The attitude and the rate arrive already
   * converted by it (ADR 0017, ADR 0025). What is used is its change: a page turn steps the frame both
   * are reported in, and whatever is carried from one sample to the next is carried into the new one
   * (ADR 0074). Zero for a port with no screen.
   */
  screenAngleDeg: number;
}

export interface PoseSample {
  timestampNs: number;
  orientation: Quat;
  angularVelocity: Vec3;
  /**
   * How much the orientation above is worth, in [0,1]: 1.0 for an absolute reading, 0.5 for dead
   * reckoning from one, and zero while no reading has ever anchored it.
   * Zero is not "nothing has moved it". Rates alone turn the orientation away from a start nobody
   * chose, and it stays zero however far they turn it, which is what keeps a burst from being armed on
   * it (ADR 0041, ADR 0044).
   */
  confidence: number;
  visuallyCorrected: boolean;
}

export type MotionCapability = 'None' | 'OrientationOnly' | 'GyroAccel' | 'GyroAccelMag';

export type PixelFormat = 'Unknown' | 'RGBA8' | 'BGRA8' | 'NV12' | 'I420' | 'Gray8' | 'EncodedJpeg';

export type Residency = 'HeapPinned' | 'HeapEncoded' | 'GpuTexture' | 'Spilled';

/**
 * A handle, not a buffer. Pixel bytes never cross the boundary as a value.
 * Deliberately carries no residency field: residency is store state, not frame identity. A copy
 * of this handle taken before a spill would otherwise claim the bytes are still in the heap.
 * Ask IFrameStoreAccess::ResidencyOf instead.
 */
export interface FrameRef {
  id: FrameId;
  buffer: BufferId;
  format: PixelFormat;
  width: number;
  height: number;
  stride: number;
  timestampNs: number;
}

/**
 * A frame reduced to something a screen can take — and the one place pixel bytes are a value in
 * a contract rather than a handle.
 * The rule they are an exception to is a rule about cost. A `FrameRef` exists so that a
 * 1280x960 RGBA frame — 4.9 MB, and eight of them in a cell — is never serialised by value; a
 * review strip handed the frames themselves would move 39 MB across the boundary and hold it in
 * the page, against a browser heap ceiling of 128 MB (ADR 0023). The reduction is what pays that
 * bill: at a long edge of 128 this is 48 KB, three orders of magnitude down, and the reason for
 * the handle no longer applies. What a handle *cannot* do is the thing needed here — the page has
 * no frame store to resolve one against, and `IFrameStoreAccess::Pin` reaches no further than the
 * core (ADR 0038).
 * Always `RGBA8` and tightly packed, so the stride is `width * 4` and there is nothing to decode:
 * a browser can hand these straight to `ImageData` and a canvas.
 */
export interface FramePreview {
  frame: FrameId;
  width: number;
  height: number;
  format: PixelFormat;
  pixels: Uint8Array;
}

export type TessellationStrategy = 'Rings' | 'Geodesic' | 'Adaptive';

export interface CapturePlanSpec {
  strategy: TessellationStrategy;
  /** 0 => probe the camera */
  horizontalFovDeg: number;
  verticalFovDeg: number;
  /** fraction */
  overlapTarget: number;
  acceptanceConeDeg: number;
  coverPoles: boolean;
  motion: MotionCapability;
}

export interface CoverageNode {
  id: NodeId;
  targetOrientation: Quat;
  acceptanceConeDeg: number;
  ringIndex: number;
}

export interface CapturePlan {
  nodes: CoverageNode[];
  spec: CapturePlanSpec;
}

/** A frame where a solve placed it, which is what coverage is judged from after a build (ADR 0084). */
export interface PlacedFrame {
  /** camera to world, as `GlobalSolution::rotations` */
  rotation: Quat;
  /** as the frame was held, `LensForFrame` of the solve's lens */
  lens: Intrinsics;
}

/**
 * Part of the sphere no placed frame covers with a margin of about 2.5 degrees to spare, and where to
 * aim to fill it. A gap wider than one frame is answered as several, each of which a frame aimed
 * anywhere in the plan's cone around `target` covers (ADR 0084).
 */
export interface CoverageGap {
  /** Looking at the gap, level: nothing about a gap says which way up to hold the phone. */
  target: Quat;
  /**
   * Of the whole sphere. Zero for a gap that is a line, such as the horizon of a band of one ring, so
   * the existence of a gap is not to be read from it.
   */
  solidAngleFraction: number;
}

/**
 * Which state of a capture something was judged against, as its session document said. Every frame
 * taken steps the counter, so two equal ones have taken none since. A build's gaps can be filled only
 * while the capture is still the one it read (ADR 0086). The project is here because sessions are
 * counted per core, and another tab's can share a number.
 */
export interface CaptureRevision {
  project: ProjectId;
  session: SessionId;
  nextCandidate: bigint;
}

/** What a build found open, and the capture it judged to find it. */
export interface FoundGaps {
  gaps: CoverageGap[];
  judged: CaptureRevision;
}

/**
 * What was measured of one frame. None of it is the order a burst comes out in, which only
 * `IFrameQualityEngine::Rank` knows, because it sees the whole set.
 */
export interface QualityScore {
  /** higher is better at one exposure; grows with the brightness */
  sharpness: number;
  /** mean brightness, 0 to 255. 0 is also "not measured" */
  meanLuma: number;
}

export interface Candidate {
  id: CandidateId;
  node: NodeId;
  frame: FrameRef;
  pose: PoseSample;
  quality: QualityScore;
}

export interface BurstSpec {
  frameCount: number;
  intervalMs: number;
  /**
   * How long the camera is given to converge after the locks go on, before the first frame is
   * taken. It is a different quantity from the interval — that is how far apart two frames have
   * to be, this is how long one camera takes to settle — and a caller that knows its device
   * should be able to say so.
   * The default is a guess, and it is worth saying so plainly: nobody has measured how long a
   * phone camera takes to converge after a lock. What is known is one device in one scene. A
   * Pixel that holds a focus lock scored its five-frame burst 5.9, 1145, 720, 583, 586 in capture
   * order — the first frame taken 16 ms after arming and roughly 100x less sharp than any of its
   * siblings, the second taken 96 ms after arming and normal. 150 ms is that datapoint with
   * margin. Measuring it per device class is what would replace it.
   */
  settleMs: number;
  lockExposure: boolean;
  lockWhiteBalance: boolean;
  lockFocus: boolean;
}

/**
 * What the user should do about the cell guidance is naming.
 * `CellDone`, `TooFast`, `SensorSilent` and `Fire` are edges: each is said on one tick, and a client
 * acts on it once. The rest are said for as long as they hold.
 * - `CellDone`: the burst is full and the cell is captured.
 * - `TooFast`: the burst was dropped with everything it took, because the camera left the cell
 *   (ADR 0075). The cell is still wanted.
 * - `SensorSilent`: the same, because the motion sensor stopped reporting (ADR 0093). Not `TooFast`,
 *   since a phone that lies still can do it, and holding it stiller does not help.
 * - `AlreadyCaptured`: the camera is resting on a cell that holds a capture.
 * - `Fire`: the dwell is full and the client arms a burst, as only its ticks can pace one (ADR 0043).
 *   One it could not act on is said again after another dwell.
 * Append only, since the wire carries the index.
 */
export type GuidanceAction = 'Seek' | 'HoldStill' | 'Firing' | 'CellDone' | 'SphereDone' | 'TooFast' | 'AlreadyCaptured' | 'Fire' | 'SensorSilent';

/**
 * Whether what has been captured would survive the tab (ADR 0093).
 * `Saving` lasts for a few ticks after a cell: its photos go out one a tick and the session document
 * after them, so a client goes on ticking until it is over, also when it has stopped capturing.
 * `NotSaving` is a refusal, by a full disk for one, that later ticks go on trying to undo. A device
 * with no spill tier at all reads `Saved`, since the page knows that before a capture starts. A
 * session document that the disk refuses reads `Saved` too, since only the page hears of that
 * (`IProjectStoreAccess::WriteDocument`).
 */
export type SaveState = 'Saved' | 'Saving' | 'NotSaving';

export interface CaptureGuidance {
  targetNode: NodeId;
  angularErrorDeg: number;
  /**
   * How far the phone is rolled from level about its own view, in degrees and in (-180, 180]:
   * positive is clockwise as the user looking along the view sees it. It is the same whichever cell
   * is the target. It fades within 15 degrees of straight up or down and is zero within 5, so a cell
   * at a pole asks for no roll (ADR 0072).
   */
  rollErrorDeg: number;
  /** [0,1] */
  stability: number;
  action: GuidanceAction;
  /**
   * Whether a sensor has measured the direction the rest was worked out from. Without one the errors
   * are measured from a direction nobody chose, and can read zero.
   */
  aimKnown: boolean;
  /**
   * How much of the dwell has been served on this cell, in [0,1]: one on the tick that says `Fire`,
   * and zero with nothing to hold. Drawn as it stands, the ring fills when the burst fires.
   */
  heldFraction: number;
  /**
   * Whether the camera would not let go of a finished burst's locks. The cell is captured all the
   * same, and the next ticks try again.
   */
  cameraStillLocked: boolean;
  saveState: SaveState;
}

export interface CoverageState {
  nodesTotal: number;
  nodesSatisfied: number;
  coveredSolidAngleFraction: number;
  holes: NodeId[];
  underOverlapped: NodeId[];
}

export type Projection = 'Equirectangular' | 'Cubemap';

export type QualityTier = 'Preview' | 'Standard' | 'Maximum';

/**
 * Only a preview that leaves movers alone can be built, so that is the default, and `Start` refuses
 * the rest.
 */
export interface BuildSpec {
  tier: QualityTier;
  projection: Projection;
  outputWidth: number;
  ghostAware: boolean;
}

export type BuildStage = 'Queued' | 'Features' | 'PairwiseMatching' | 'GlobalSolve' | 'CoverageCheck' | 'ExposureCompensation' | 'GhostDetection' | 'SeamFinding' | 'Blending' | 'Projecting' | 'Complete' | 'Failed';

export interface BuildProgress {
  id: BuildId;
  stage: BuildStage;
  fraction: number;
  tilesReady: number;
  tilesTotal: number;
  failure: Status;
  /**
   * Known once the solve is done, and zero until then. A frame no pair reached is placed by what
   * the sensor said, which is degrees out, and frames that do not join up are separate pieces.
   */
  framesTotal: number;
  /**
   * Known once the solve is done, and zero until then. A frame no pair reached is placed by what
   * the sensor said, which is degrees out, and frames that do not join up are separate pieces.
   */
  framesPlacedBySensor: number;
  /**
   * Known once the solve is done, and zero until then. A frame no pair reached is placed by what
   * the sensor said, which is degrees out, and frames that do not join up are separate pieces.
   */
  pieces: number;
}

export type EncodeFormat = 'Jpeg' | 'Avif' | 'Png';

export interface EncodeSpec {
  format: EncodeFormat;
  quality: number;
  attachGPanoXmp: boolean;
  /**
   * The sphere the frame is part of, for the GPano block: both zero for the frame as the whole of
   * one, otherwise one as wide as the frame, which is a band of it centred on its horizon. A frame
   * narrower than the sphere has no azimuth to be placed at, and is refused (ADR 0087).
   */
  fullPanoWidth: number;
  /**
   * The sphere the frame is part of, for the GPano block: both zero for the frame as the whole of
   * one, otherwise one as wide as the frame, which is a band of it centred on its horizon. A frame
   * narrower than the sphere has no azimuth to be placed at, and is refused (ADR 0087).
   */
  fullPanoHeight: number;
}

export interface PanoramaRef {
  build: BuildId;
  projection: Projection;
  width: number;
  height: number;
  tileSize: number;
  tiles: FrameRef[];
  preview: FrameRef;
}

export type PoseMode = 'Fused' | 'GyroOnly' | 'VisionOnly';

/**
 * Everything a pose estimate carries from one batch of samples to the next.
 * It exists so that IPoseEngine can be a pure function of it. An engine that kept this in members
 * would be a stateful engine, which rule 4 in docs/03 §3.3 forbids for a reason worth more than
 * the convenience: an estimate you cannot construct is an estimate you cannot replay against a
 * recorded log, and replay is how a fusion filter is judged (ADR 0016).
 * CaptureSessionManager owns one per session, which is where session state belongs.
 */
export interface PoseState {
  mode: PoseMode;
  capability: MotionCapability;
  pose: PoseSample;
  /**
   * Whether a sample that measured something — an attitude or a rate — has arrived. It is what the
   * elapsed time between samples is measured from, so the first such sample sets it whether or not
   * it moved anything — a rate has no orientation in it until there is an interval to integrate it
   * over. A sample that measured nothing sets neither this nor the clock (ADR 0074).
   * It is *not* the answer to "is this orientation a measurement": that is `anchored` below, and
   * `PoseSample.confidence` is what callers should read. The two were one flag, and the first
   * rate-only sample of a stream then reported an integrated pose before anything was integrated.
   */
  observed: boolean;
  /**
   * Whether this orientation descends from an absolute reading — not whether something moved it.
   * Set the first time an attitude is folded in and never cleared, so it survives the stretches
   * where `absolute` goes false: dead reckoning after a reading is still an estimate *of a
   * direction somebody measured*, which is what confidence 0.5 means.
   * The distinction is the whole of ADR 0042 and it is not the one this field was first written
   * with. It used to mean "something moved the orientation", which dead reckoning also does — so a
   * gyroscope-only stream integrating away from the identity it was born with reported confidence
   * 0.5 for a heading nobody had ever measured, and `ArmBurst` then enforced the acceptance cone
   * against it: zero of thirty-two cells armable on the shipped tessellation, which is ADR 0042's
   * own failure reached through the other door. A rate says how fast the device is turning and
   * nothing about where it started.
   * Callers act on this through `PoseSample.confidence`, which is derived from it: `Locate`
   * prefers aim only for an anchored pose (ADR 0041). What that buys is no longer a sensorless
   * capture — that is refused (ADR 0044) — but a session whose first ticks, and whose rate-only
   * streams, cannot be mistaken for an aim and fire a burst at a cell nobody pointed at.
   */
  anchored: boolean;
  /**
   * Whether the pose descends from an absolute reading with nothing unmeasured since, so that a
   * prediction from it is worth fusing a reading against. Dead reckoning clears it, and so does a
   * gap even where a still rate moved nothing (ADR 0074). Confidence is derived from this — 1.0
   * with it, 0.5 for an anchored pose without it — so it has to survive between calls.
   */
  absolute: boolean;
  /**
   * The gyroscope's zero offset, in rad/s, as far as the engine has been able to observe it. A
   * gyroscope at rest does not read zero, and integrating that offset is how dead reckoning walks
   * away from the truth during the seconds when no absolute reading is arriving to correct it.
   * It is here rather than inside the engine because it is session state, and an engine is
   * stateless per session (docs/03 §3.3 rule 4, ADR 0016). A bias kept in the engine would be
   * shared by every session in the process and would outlive the device being put down.
   * In the frame the rates are reported in, which turns with the page: see `screenAngleDeg`.
   */
  gyroBias: Vec3;
  /**
   * The `ImuSample::screenAngleDeg` the orientation and offset above are expressed with. A sample
   * reported with another finite angle carries both into its frame before it is used, unless the
   * difference is too large to turn by, when the angle is adopted and nothing turns; a non-finite
   * angle carries nothing (ADR 0074).
   */
  screenAngleDeg: number;
}

/**
 * What each reading is worth when a cell's candidates are ranked. `IFrameQualityEngine::Rank` brings
 * each to between 0 and 1 before it weighs them, so the weights compare.
 */
export interface SelectionPolicy {
  weightSharpness: number;
  /** for being as bright as the other candidates */
  weightExposure: number;
  /** for how slowly the phone was turning */
  weightStillness: number;
}

/**
 * Features extracted from one frame, with the bytes left in the frame store.
 * `descriptors` and `keypoints` are frames because that is what the store allocates (ADR 0051): `Gray8`,
 * `count` rows, packed with `stride == width`, and not a picture.
 * **Both of these frames belong to the caller, who must `Forget` each.** They are new; the frame they
 * were extracted from stays the caller's, and is left resident in the heap whatever tier it was in, so
 * a caller extracting over a sphere's worth of cold frames should expect the heap to fill, and cool them
 * again itself. A `count` of zero means no frames were allocated and there is nothing to forget.
 * Not every frame a contract hands back is the caller's to `Forget`: a panorama and a cell's
 * candidates are still held by the core.
 */
export interface FeatureSet {
  frame: FrameId;
  /**
   * The shape of that frame, which the keypoints are pixels of. It says how the phone was held: a
   * frame the other way round from the lens is read through the lens turned a quarter
   * (`LensForFrame`, ADR 0082), so `EstimatePairwise` reads each set through its own.
   */
  width: number;
  /**
   * The shape of that frame, which the keypoints are pixels of. It says how the phone was held: a
   * frame the other way round from the lens is read through the lens turned a quarter
   * (`LensForFrame`, ADR 0082), so `EstimatePairwise` reads each set through its own.
   */
  height: number;
  /**
   * Rows are best-first: descending by the detector's own response, ties in the order it found them.
   * Which rows there are can be decided by where they lie as well as by strength — ORB's are spread
   * over the frame (ADR 0095) — so the first are the strongest of those kept, not of all the frame
   * has. A response is not comparable between scales, and the first rows are nearly all at one.
   */
  count: number;
  /** count rows x the detector's descriptor width */
  descriptors: FrameRef;
  /**
   * Eight bytes a row: two little-endian `float32`s, x then y, in pixels of the frame named above. The
   * response the rows are ordered by is not carried, because its scale is the detector's own and is not
   * comparable between frames, so the order is one a caller takes on trust.
   */
  keypoints: FrameRef;
  /**
   * Which extractor produced these descriptors, opaque to everyone but the implementation that stamped
   * it. The bytes carry no record of the metric they want, so an engine refuses any set whose stamp is
   * not its own, and a caller may pair only sets that came from the same engine (ADR 0058). Zero means
   * nobody stamped it, which is also a refusal.
   */
  extractor: number;
}

/**
 * One correspondence a pairwise rotation agrees with: where it sits in frame `a` and where in
 * frame `b`, in pixels. Pixels rather than directions, because a direction is a pixel already taken
 * through a lens, and the matches exist to let a lens be fitted after the fact (ADR 0066). Floats,
 * because the detectors' keypoints are floats and the matches are what bounds a pair's memory.
 * **Not a pixel until something writes one**: zero would be the image's corner matched to itself.
 * `Refine` refuses a match that is not finite.
 */
export interface PixelMatch {
  ax: number;
  ay: number;
  bx: number;
  by: number;
}

export interface PairwiseResult {
  a: FrameId;
  b: FrameId;
  /**
   * **Not a rotation until something writes one**, unlike `Quat`'s own default, which is the identity
   * and would claim that the two frames face the same way.
   */
  relativeRotation: Quat;
  inliers: number;
  /**
   * How many correspondences the inliers are counted out of, which is what `accepted` is decided by.
   * Eleven agreeing of forty and eleven of a hundred and twenty-eight are not the same evidence. Zero
   * only on a result no engine filled in.
   */
  correspondences: number;
  /**
   * Over the inliers, so it says how tightly the rotation fits what backs it, and nothing at all of how
   * much that is.
   */
  medianResidualPx: number;
  /**
   * **Whether a global solve should use this edge, which is not the same question as whether an answer
   * exists** (ADR 0056). A refusal means no rotation gathered enough agreement to be worth returning.
   * False here means one did, and only a minority of the correspondences back it: the best the pixels
   * offered, not to be chained. `Refine` leaves it out, and a caller wanting it counted should ask for
   * another frame.
   */
  accepted: boolean;
  /**
   * The correspondences the returned rotation agrees with, as many as `inliers`. Carried because the
   * focal length is invisible to a pair and visible to a loop of them: `Refine` refits the pairs from
   * these under each focal length it tries (ADR 0066), and weighs a pair by how far they spread over the
   * frame (ADR 0095). At most one a feature of frame `a`. Empty on a pair built without them, whose
   * rotation cannot be refitted, and then `Refine` passes the lens through.
   */
  inlierMatches: PixelMatch[];
}

/**
 * One frame's sensor prior, with the frame it belongs to. A `PoseSample` has no frame of its own:
 * the motion port produces them long before any frame exists and almost none ever belong to one, so
 * the pairing is made here, by whoever holds both — the capture records each candidate's pose beside
 * its pixels (ADR 0065).
 * **No prior is spelled with `confidence` zero**, which is what a default `PoseSample` holds, so a
 * pose left unset is no prior rather than a claim that the phone was held level. It is the only
 * spelling: `Refine` refuses a confidence outside [0, 1], and an orientation that is not a rotation
 * where the confidence claims one, rather than reading either as absent.
 */
export interface FramePrior {
  frame: FrameId;
  pose: PoseSample;
  /**
   * The frame's shape, which says how the phone was held, and so which way round the lens reads
   * the pixels a pair's `inlierMatches` give for it (`LensForFrame`, ADR 0082). Here because the
   * priors are the frame set: one per frame, where a pair's would be two copies to disagree.
   */
  width: number;
  /**
   * The frame's shape, which says how the phone was held, and so which way round the lens reads
   * the pixels a pair's `inlierMatches` give for it (`LensForFrame`, ADR 0082). Here because the
   * priors are the frame set: one per frame, where a pair's would be two copies to disagree.
   */
  height: number;
}

/**
 * One consistent set of absolute rotations for the frames of a capture, and how far to trust it.
 * Every figure is in degrees, because the solve is over rotations.
 */
export interface GlobalSolution {
  /**
   * The frames the solve placed, in the order their priors were given. A frame it could not place is
   * left out of both of these and named in `droppedFrames`, so neither ever holds a value that was
   * not solved for.
   */
  frames: FrameId[];
  /** parallel to frames */
  rotations: Quat[];
  /**
   * The lens the rotations are expressed under, which a compositor needs beside them: the one handed
   * in, with its focal lengths times `focalScale`.
   */
  intrinsics: Intrinsics;
  /**
   * How much longer the focal length is that the pairs close best under, or one where they do not say
   * precisely enough (ADR 0066).
   * Not a measure of the camera. It puts right a lens guessed wrong, and it also takes up the arm's
   * length: a phone held out turns about the person, which moves near things as a longer lens would,
   * and 20 cm in a furnished room reads as 1.12. So it belongs to this capture's rotations, and is not
   * the lens to start the next capture from (ADR 0095).
   */
  focalScale: number;
  /**
   * How far the answer leaves the pairs it used, and over how many. Read them together: no
   * disagreement over eleven pairs and none over zero are the same two figures and not the same fact.
   * Under a `focalScale` that was fitted, each pair is read again from its matches, and its own
   * `relativeRotation` is not what it is compared with.
   */
  medianEdgeErrorDeg: number;
  maxEdgeErrorDeg: number;
  edgesUsed: number;
  /**
   * How many accepted pairs were left out because the others agree with each other and not with them,
   * under the focal length this answer has (ADR 0095). Never one that is all that joins two pieces:
   * nothing contradicts it, and without it the sphere would have a seam more.
   */
  pairsLeftOut: number;
  /**
   * How many priors were anchored rotations, and so had a say in which way the answer faces. The
   * edge figures cannot tell a reconstruction twelve priors agreed on from one a single surviving
   * prior pinned; the second reads better on every other field.
   */
  priorsUsed: number;
  /**
   * How many pieces the accepted pairs join the placed frames into. The pairs place frames within a
   * piece, the priors pulling on them far more weakly than the pairs hold them; only the priors place
   * one piece against another, so above one the answer has seams that rest on the priors' degrees
   * rather than the pixels' hundredths — and nothing else here says so.
   * A frame placed on its prior alone is a piece of one.
   */
  pieces: number;
  /**
   * Frames whose prior did not count — not an anchored rotation — and that no accepted pair connects
   * to one that did.
   */
  droppedFrames: FrameId[];
  /** Frames placed by their prior alone, because no accepted pair touches them: they rest on no pixel. */
  priorOnlyFrames: FrameId[];
  /**
   * The frames of every piece where some place was settled by the solver's scan order rather than
   * the evidence — pairs that cancel, or priors a half turn apart. The whole piece, because the
   * rest of it is averaged against what the coin decided (ADR 0073). A tie is judged with a margin,
   * so one the solver's own arithmetic splits slightly is still seen (ADR 0080); but one the solve
   * passes through and then settles away from leaves no trace, so this can be empty over a
   * placement a coin decided, whatever the edge errors read.
   */
  ambiguousFrames: FrameId[];
  /** False when the solve ran out of sweeps; the rotations are the best it reached. */
  converged: boolean;
}

/**
 * **Zero means "the platform will not say", on every measured field below.** Not "zero" and not a
 * default to improve on: an implementation that cannot answer must answer 0, and one that guesses
 * a plausible number is worse than one that says nothing, because a caller can act on a silence
 * and cannot detect a guess.
 * Written here because six places in this repository cite "the contract's word for 'the platform
 * will not say'" and, until a reviewer went looking, this file said it on one field pair — the one
 * nothing tests. `CaptureSessionManager::ArmBurst` keeps what it had when a refreshed struct
 * answers 0 (ADR 0045), and 0 is the *only* silence that keep can recognise: a guessed 30 fps is
 * indistinguishable from a measurement, so it overwrites the real 15 the session was holding and
 * the burst then asks for frames twice as fast as the camera makes them. That is the cost a second
 * implementation reading only this header would not have seen.
 * Above the struct rather than inside it, which is not a formatting choice: `contract_gen.py`
 * attaches a doc to the declaration the comment *precedes*, so a paragraph written inside the
 * braces reaches every C++ reader and no TypeScript one — and this one was, leaving the mirror
 * with a field marked "exempt from the zero rule above" and no rule above it.
 * Two exemptions, both gaps rather than decisions. The booleans: `false` here means "no" and "did
 * not say" alike, and there is nowhere to record the difference. And the field-of-view pair, which
 * is derived rather than measured — no browser reports angles, so the host computes them from the
 * frame's shape and its fallback is a 4:3 landscape lens, never 0. A producer that cannot derive
 * the pair answers 0 for *both* angles; a consumer reads 0 on either angle, or on either geometry
 * field, as a silence about all four and keeps the four it had (ADR 0045). Stated as the rule both
 * sides keep, because an earlier wording — "a silence about the frame is a silence about its
 * angles" — was true in one direction only, and the port that zeroes the pair while reporting a
 * real resolution walked straight past a keep that only asked about the geometry. See the
 * white-balance and field-of-view entries in `docs/06-roadmap.md`; both want the same change.
 */
export interface CameraCapabilities {
  /**
   * The mode the camera actually settled on, not the largest it could reach. The coverage plan is
   * sized from these, so they have to describe the frames that will arrive: a sensor maximum the
   * preview never runs at would derive an aspect ratio, and so a ring count, for a frame nobody
   * captures. What the caller asks for is CameraOpenSpec's business; this is the answer.
   * 0 when the platform will not say
   */
  maxWidth: number;
  /**
   * The mode the camera actually settled on, not the largest it could reach. The coverage plan is
   * sized from these, so they have to describe the frames that will arrive: a sensor maximum the
   * preview never runs at would derive an aspect ratio, and so a ring count, for a frame nobody
   * captures. What the caller asks for is CameraOpenSpec's business; this is the answer.
   * 0 when the platform will not say
   */
  maxHeight: number;
  /**
   * Derived from the frame's own shape where a platform reports no angles — which is every
   * browser — so these move with `maxWidth`/`maxHeight` rather than independently of them, and a
   * caller that keeps one across a silent refresh keeps all four (ADR 0045). Zero here means "not
   * derived" rather than "not measured", and travels as a pair: both angles or neither.
   * 0 only where nothing has been derived yet
   */
  horizontalFovDeg: number;
  /**
   * Derived from the frame's own shape where a platform reports no angles — which is every
   * browser — so these move with `maxWidth`/`maxHeight` rather than independently of them, and a
   * caller that keeps one across a silent refresh keeps all four (ADR 0045). Zero here means "not
   * derived" rather than "not measured", and travels as a pair: both angles or neither.
   * 0 only where nothing has been derived yet
   */
  verticalFovDeg: number;
  supportsExposureLock: boolean;
  supportsFocusLock: boolean;
  supportsTorch: boolean;
  /**
   * Frames per second the device settled on. `CaptureSessionManager` floors a burst's interval and
   * its settle with this (ADR 0018, ADR 0032): `PeekPreviewFrame` borrows the *latest* preview
   * frame, so a burst asking for frames faster than the camera makes them fills with duplicates of
   * one exposure, and selection then ranks a frame against copies of itself. 0 turns the floor
   * off, which is the right answer for a platform that will not say and the wrong one for a guess.
   * 0 when the platform will not say
   */
  maxBurstFps: number;
}

export interface CameraOpenSpec {
  preferredWidth: number;
  preferredHeight: number;
  preferRearCamera: boolean;
}

export interface ProjectSummary {
  id: ProjectId;
  title: string;
  /**
   * The cells of its capture's plan, and how many of them hold a photo. One that the device had no room
   * for is not counted, since it goes with the tab that has it in memory. A total of zero is "not
   * known", never "empty": there is no capture, this build cannot read it, or it was saved before
   * the cells were.
   */
  nodesTotal: number;
  /**
   * The cells of its capture's plan, and how many of them hold a photo. One that the device had no room
   * for is not counted, since it goes with the tab that has it in memory. A total of zero is "not
   * known", never "empty": there is no capture, this build cannot read it, or it was saved before
   * the cells were.
   */
  nodesSatisfied: number;
  /**
   * Whether a capture is written down here to come back to. The fact, not a promise: `Resume` may
   * still refuse it. A page reads this and does not try, since a resume that works opens the camera
   * (ADR 0036).
   */
  hasSession: boolean;
  /**
   * Whether it names photos and this device has none of them, so that `Resume` would refuse it: they
   * were deleted, or taken where the browser stores no files (ADR 0083, ADR 0097). False where there is
   * no session, where this build cannot read it, and where the device cannot say.
   */
  photosMissing: boolean;
  /**
   * Whether this build cannot read it. The page offers one only where there is no other, to say
   * that it is kept for a version that can (ADR 0039).
   */
  sessionUnreadable: boolean;
}

export interface ExportSpec {
  encode: EncodeSpec;
  /**
   * No `/` or `\`, no ASCII control character or DEL, and a stem before the extension of
   * `encode.format`, which for JPEG is `.jpg` or `.jpeg` in either case. What else one platform
   * reserves in a name — `:`, `*`, a C1 control, a device name — is the export port's to clean,
   * since only it knows the platform it saves on.
   */
  filename: string;
  /** share sheet if available, otherwise download */
  share: boolean;
}

/**
 * V1 — how a capture session is sequenced. Holds the live session: the plan, the per-cell
 * candidate sets, the current pose estimate.
 * It decides *when* to ask each engine, never *how*: it does not decide what "best" means (V6),
 * where a reticle sits (V4), or how bytes are stored (V11).
 * What each code means here. A refusal by a port or a store keeps its own code.
 *   FailedPrecondition   no session is open; for `Begin` and `Resume`, one is
 *                        `Resume`: none of the capture's photos are on this device
 *                        `FillGaps`: a cell is still to shoot, or the capture has changed since the
 *                        build that found the gaps
 *   NotFound             no such project, no capture to resume, no such cell, no such candidate
 *   SensorUnavailable    `Begin`, `Resume`: nothing here says which way the phone points (ADR 0044)
 *   NotAimed             `ArmBurst`: the camera is off the cell, or no recent reading says where it is
 *   Busy                 `ArmBurst`, `FillGaps`: a burst is under way
 *                        `Begin`, `Resume`: another tab has this capture open
 *   InvalidArgument      a plan spec, burst spec or gap that means nothing
 *   Unsupported          `Resume`: a document no capture could have written, which is kept
 *   Internal             an engine answered a plan or a pose that nothing could use
 */
export interface CaptureSessionManager {
  /**
   * Opens a session on a project that already exists, and turns on the camera and the sensor. Success
   * replaces the capture the project held, and no other project's (ADR 0097). A refusal turns them off
   * again and leaves the project as it was, but for one: where the old photos were deleted and the phone
   * then gave no files for new ones, the capture is gone.
   * It never issues a candidate identity that a recorded pick of this plan names (ADR 0070).
   */
  begin(project: ProjectId, spec: CapturePlanSpec): Promise<Result<SessionId>>;
  /**
   * Picks a session back up from its document, on the cells it was captured against.
   * A cell whose photos are gone is a hole again, and a photo whose stored pose is unusable comes
   * back without an aim (ADR 0065). A store that cannot say whether it has a photo reopens nothing.
   */
  resume(project: ProjectId): Promise<Result<SessionId>>;
  getPlan(): Promise<Result<CapturePlan>>;
  /**
   * The session's tick, called from the capture loop whether or not the sensor has anything new:
   * it takes what `IMotionSensorAccess` holds, folds it into the pose and answers where to go.
   * It also takes at most one frame of an armed burst (ADR 0018) and writes at most one photo of an
   * earlier one to disk (ADR 0093). A failing tick drops the burst and releases its locks. Ticks may
   * stop for as long as the page likes: a burst does not outlive that, and the session does.
   */
  onMotion(): Promise<Result<CaptureGuidance>>;
  /**
   * Locks the camera and arms a burst at a cell, which the camera has to be on: a burst files
   * whatever it sees under that cell (ADR 0041).
   * The ticks that follow take its frames, the first no sooner than `burst.settleMs`, the rest no
   * closer than `burst.intervalMs` or the camera's own frame period.
   */
  armBurst(node: NodeId, burst: BurstSpec): Promise<Result<void>>;
  /**
   * What the camera can do, as this session last read it: at `Begin`, `Resume` and every
   * `ArmBurst`. A metric the platform would not say keeps its last known value, and zero means it
   * never said (ADR 0045).
   */
  cameraInUse(): Promise<Result<CameraCapabilities>>;
  coverage(): Promise<Result<CoverageState>>;
  /**
   * A cell's candidates, best first by `IFrameQualityEngine::Rank`. A build takes the first whose
   * pose was measured, or the first where none was (ADR 0070).
   */
  candidates(node: NodeId): Promise<Result<Candidate[]>>;
  /**
   * One candidate's pixels, reduced to a long edge of `maxEdge`, which is at most
   * `kFramePreviewMaxEdge` (ADR 0038). The frame is put back in the tier it was found in, so
   * browsing does not fill the heap.
   */
  candidatePreview(node: NodeId, candidate: CandidateId, maxEdge: number): Promise<Result<FramePreview>>;
  /**
   * Makes a cell ready to be shot again, dropping a burst in flight on it.
   * The cell is a hole that guidance leads back to, until a burst fills it. With `replace` its photos
   * are deleted, which is written down first, so a store that will not write it keeps them. Without
   * `replace` they stay until that burst, which is then kept whole: a cell holds eight photos, so the
   * worst of the old ones go, but never the one that was picked. The session forgets such a request when
   * it ends.
   * A camera that would not give its locks back is reported in place of all that. The burst is gone, and
   * asking again does the rest.
   */
  requestRetake(node: NodeId, replace: boolean): Promise<Result<void>>;
  /**
   * Appends a cell at each gap's target, so guidance leads there, writes the plan down and answers
   * it (ADR 0086). No existing cell is moved or renumbered, and a refusal leaves the plan as it was.
   * A plan holds at most 2000 cells.
   */
  fillGaps(found: FoundGaps): Promise<Result<CapturePlan>>;
  /**
   * Drops a burst in flight, turns off the camera and the sensor, and writes the session down for a
   * resume. The session is over whatever it answers. A refusal says that something will not come
   * back: a photo that found no room, whose cell a resume opens again, or what the last document
   * missed.
   */
  end(): Promise<Result<void>>;
}

/** V2 — how a panorama is built, including incremental rebuild. */
export interface PanoramaBuildManager {
  /**
   * Builds from what the project's capture last managed to write down (ADR 0070): one frame a cell,
   * the one picked for it where the cell still holds that, and otherwise the best-ranked whose pose
   * was measured. A cell with no such frame is left out of the panorama, and the build still
   * completes. Each frame is read through the capture's field of view, the way round it was held
   * (ADR 0082).
   * Only the checks happen here. `Poll` does the work a step a call, so that no call holds the
   * core's one thread for a whole build. Starting releases the panorama of a build that has
   * finished; if the store will not, this refuses with the store's status and the finished build
   * stands.
   *   NotFound            no such project, or it holds no capture
   *   Busy                another build is running
   *   Unsupported         a document this build cannot read; a cubemap, a tier above `Preview` or a
   *                       `ghostAware` build, which are not built yet
   *   InvalidArgument     an output narrower than two pixels
   *   InsufficientCoverage  a capture with nothing in it
   *   FailedPrecondition  a capture none of whose poses was measured, whose photos this page does not
   *                       hold, or whose frames are not one size either way round; a field of view that
   *                       is not a lens; a pick newer than the document
   *   Internal            a recorded pick that is not a candidate at all
   * Otherwise the store's own status, whole, where it could not read a document or say where a frame
   * is: neither says that the thing is absent.
   */
  start(project: ProjectId, spec: BuildSpec): Promise<Result<BuildId>>;
  /**
   * Does the build's next step and says where it has got to. `fraction` counts steps: it never goes
   * back, and is one exactly when the build is complete. A build that has ended, `Complete` or
   * `Failed`, answers the same however often it is asked, and `failure` says why one failed.
   * A step that fails puts back any capture frame it left out of its tier. What the store will not
   * take back yet is retried by `Cancel` and by the next `Start`. That only ever cools a frame, and
   * releases only the pin an engine left, so a frame that something else has moved or pinned since
   * is left alone.
   */
  poll(build: BuildId): Promise<Result<BuildProgress>>;
  /**
   * A complete build's panorama: today only its preview, an equirectangular `RGBA8` frame no wider
   * than the spec's `outputWidth` or 2048, and no tiles. **The core holds it** until the build is
   * cancelled or another is started, so a caller does not `Forget` it. `FailedPrecondition` for a
   * build that has not completed, and for a preview the store no longer holds, since opening
   * another capture lets it go.
   */
  panorama(build: BuildId): Promise<Result<PanoramaRef>>;
  /**
   * The same preview as pixels, for the page to draw, which has no store to look a handle up in. At
   * its full size, since the caller chose that in the spec (ADR 0071). Refused as `Panorama`
   * refuses, and with the store's own status where it would not read the preview or let go of it
   * after.
   */
  panoramaPreview(build: BuildId): Promise<Result<FramePreview>>;
  /**
   * Where a complete build's sphere is open, and where to aim to fill it: the capture's plan judged
   * against each frame where the solve placed it, through the lens the solve settled on (ADR 0084,
   * ADR 0085). With the capture it judged, which a fill is held to (ADR 0086).
   * One entry is one frame to take, so a gap wider than a frame is several. None is nothing open
   * that the plan asks for: a plan of bands without caps says nothing of the poles.
   * `FailedPrecondition` for a build that has not completed. `Unsupported` for a plan
   * `ICaptureSessionManager::Resume` would not take either, by the same rules, and the planner's
   * own status where it could not judge. The build completes regardless: its panorama does not need
   * this.
   */
  gaps(build: BuildId): Promise<Result<FoundGaps>>;
  /**
   * Ends a build, running or finished, and gives back everything it holds. After it the build is
   * `NotFound`. Where the store will not let go of a frame, its status is answered and cancelling
   * again retries it.
   */
  cancel(build: BuildId): Promise<Result<void>>;
}

/** V3 — project lifecycle and export. The only manager that touches IExportAccess. */
export interface ProjectManager {
  /**
   * Every project that has a title, which is what makes it one (ADR 0094), and whether it holds a
   * capture to come back to. Coming back is `ICaptureSessionManager::Resume`, since only that
   * manager can hand out a live session (ADR 0029); this lets a page offer it without trying it
   * (ADR 0036).
   * It reads each capture's whole document, to say whether this build can read it and whether its
   * photos are here. Where the project store cannot say, the listing fails with its status, rather than
   * showing a capture as absent (ADR 0078). Where it is only the photos of one that cannot be looked for,
   * that one is listed as if they were here, and `Resume` answers what is wrong (ADR 0097).
   */
  list(): Promise<Result<ProjectSummary[]>>;
  /** `InvalidArgument` for a title that is empty, is not UTF-8, or holds an ASCII control character. */
  create(title: string): Promise<Result<ProjectId>>;
  /**
   * Deletes the project for good: its photos, then its documents. A refusal leaves something to delete
   * again, and `Busy` means that the capture is open in another tab.
   * End a live capture of it first. One that is not ended loses its photos at once, and every save it
   * tries from then on is refused, so nothing of the project comes back.
   */
  delete(project: ProjectId): Promise<Result<void>>;
  /**
   * The user's own choice of a cell's photo, over the ranking's. It takes effect at the next
   * build's `Start` (ADR 0070). Rebuilding only what it changes (ADR 0004) is not built yet. A
   * photo the cell no longer holds is accepted here, and gives way to the ranking there.
   *   InvalidArgument     an unset cell or candidate, since zero is what `GetSelection` answers for
   *                       "nobody chose"; a candidate newer than the capture's document, since every
   *                       later identity is issued past every pick (ADR 0070)
   *   NotFound            no such project
   *   FailedPrecondition  a project that holds no capture
   *   Unsupported         a capture this build cannot read
   */
  setSelection(project: ProjectId, node: NodeId, candidate: CandidateId): Promise<Result<void>>;
  /**
   * What was chosen for a cell. **A zero candidate means nobody has chosen, and it is a success.**
   * Every identity starts at 1, so no choice can be zero, and as a failure it would look like a
   * store that could not be read. A project that does not exist and an unset cell are failures.
   */
  getSelection(project: ProjectId, node: NodeId): Promise<Result<CandidateId>>;
  /**
   * Writes a build's panorama to a file and hands it to the device (ADR 0087): its preview, since a
   * build has nothing else yet, encoded and always tagged as a photo sphere, whatever
   * `attachGPanoXmp` says, since without the tag the file opens as a wide photograph; then shared
   * where the spec asks and the device can, and saved otherwise. The client hands across what
   * `IPanoramaBuildManager::Panorama` answered: the managers never call each other.
   * It names no project because it can vouch for none. A `PanoramaRef` is the client's word for
   * what it holds, and any frame the store has is written under it, so that this is the panorama
   * the file is named after is the client's to get right.
   * `InvalidArgument` for a panorama with no preview and for a filename `ExportSpec::filename` does
   * not allow, since once saved a file's name is all that says what it holds; `FailedPrecondition`
   * for a preview the store no longer holds, since opening another capture lets it go; `Unsupported` for a
   * projection other than equirectangular, a format the codec does not write, and a device with no
   * way to take a file. Otherwise the codec's own status, or the device's. Nothing is handed over
   * unless the whole file is.
   * The manager's own refusals come before the store is asked, and the store before the codec, so a
   * panorama that is gone is said to be before it is encoded.
   */
  export(panorama: PanoramaRef, spec: ExportSpec): Promise<Result<void>>;
}

/**
 * V9 — where camera frames come from. Exposes a lens and a latest frame, not getUserMedia, so
 * that a folder of frames can stand in for a phone camera in manager tests.
 * Every call here is a read or a write of state the device already holds, which is what lets the
 * port stay synchronous over a resident host (ADR 0014). There is deliberately no burst verb: a
 * burst takes time, and the one call that took time is the one that could not be implemented.
 * CaptureSessionManager paces a burst over PeekPreviewFrame instead, one frame per tick of the
 * loop the client is already running (ADR 0018).
 */
export interface CameraAccess {
  open(spec: CameraOpenSpec): Promise<Result<CameraCapabilities>>;
  /**
   * What the device is doing *now*, which is not what it was doing when it was opened.
   * A read rather than a second `Open`: no acquisition, no permission prompt, no change to what
   * the preview delivers.
   * Two refusals, and they are different facts rather than two spellings of one. A port that has a
   * camera but has not opened it answers `FailedPrecondition` — a call out of order, fixable by
   * opening. A port with no camera at all answers `CameraUnavailable`, which is not a sequencing
   * complaint. `NullCameraAccess` gives the second to every call that needs a camera — `Open`,
   * `Capabilities`, `StartPreview`, `PeekPreviewFrame`, `SetLocks`. `StopPreview` and `Close`
   * return `Ok`, because stopping something that is not running and closing something that is not
   * open are requests it has already satisfied. ("Says to everything" is what this said, and then
   * "every call that could report a camera", which is not the line either — `StartPreview` and
   * `SetLocks` report no camera and still refuse. Two reviewers, two readings of the file.) The
   * contract suite holds the first refusal; the null port's own test holds the second.
   * It exists because a capability moves. `SetLocks` pins the exposure (ADR 0022), and a camera
   * whose exposure has just been pinned long is exactly the one that drops from 30 fps to 15 — so
   * `maxBurstFps`, which floors a burst's interval and settle (ADR 0018, ADR 0032), goes stale in
   * the direction that reintroduces the defect it exists to prevent, during the only call that
   * matters. `ICaptureSessionManager::ArmBurst` re-asks here rather than trusting what `Open`
   * said, on the rule that a capability is re-asked where it is consumed (ADR 0045).
   */
  capabilities(): Promise<Result<CameraCapabilities>>;
  startPreview(): Promise<Result<void>>;
  stopPreview(): Promise<Result<void>>;
  /**
   * The latest frame, in the frame store; only a handle comes back. This is the whole pixel path:
   * pose correction, guidance and every frame of every burst arrive through here.
   * **Each call allocates a frame and hands it over.** Not a borrow: the caller owns what comes
   * back and is the one that must Forget it. CaptureSessionManager keeps peeked frames as a
   * burst's candidates and forgets them when the burst rolls back, so a port that returned the
   * same handle twice — or one it later reclaimed — would have the manager scoring a frame whose
   * bytes had been overwritten, then forgetting a frame twice. Repeated peeks therefore return
   * distinct frames, which the contract suite asserts of every implementation.
   * It follows that an implementation reaches IFrameStoreAccess, since a FrameRef is a handle
   * into it and there is nowhere else for one to come from. That is a port depending on a port,
   * which the layer rules otherwise forbid; ADR 0021 records why the frame store is the
   * exception rather than each camera being one.
   */
  peekPreviewFrame(): Promise<Result<FrameRef>>;
  /**
   * Takes these locks, or is `FailedPrecondition` where the camera does not hold every one of them
   * already: the page sets them first and reads them back, because a burst must not believe in an
   * exposure that is still moving. With none named it gives them all back, which is asked for and
   * not waited for, so there `Ok` does not say that the camera let go (ADR 0022).
   */
  setLocks(exposure: boolean, whiteBalance: boolean, focus: boolean): Promise<Result<void>>;
  close(): Promise<Result<void>>;
}

/**
 * V12 — where project metadata is persisted. Documents only, never pixels: the split is what
 * makes "resume after the browser killed the tab" a metadata read plus lazy pixel faulting.
 */
export interface ProjectStoreAccess {
  listProjects(): Promise<Result<ProjectId[]>>;
  /**
   * An identity for a new project, above every id this store holds and every one it has issued
   * since it was opened, removed or not. Issuing creates nothing; the first document written does.
   * One page's ids ascend in the order it issued them, which is how a page tells the newest
   * capture; across pages, only as nearly as ADR 0081 says.
   * `FailedPrecondition` when no id is left that a double holds exactly, since every id crosses to
   * the page as one.
   * The store's to answer rather than the manager's, because the store is the only thing every
   * page shares. A page's listing is a copy taken when it loaded, so one past the highest id in it
   * may be an id another tab has written since, and a write creates on demand. Where another page
   * writes the same storage, an id is one that page all but certainly does not issue too; ADR 0081
   * says how near to certain.
   */
  issueProjectId(): Promise<Result<ProjectId>>;
  readDocument(project: ProjectId, key: string): Promise<Result<string>>;
  /**
   * A document is UTF-8 text, and anything else is `InvalidArgument`: the browser keeps it as a
   * JavaScript string, which cannot hold other bytes (ADR 0091).
   * `Ok` says that the document was accepted, and every read here answers it from now on. It does
   * not say that it was saved: the browser saves behind the call, so a full disk, or a tab killed
   * first, loses an accepted write and nothing here ever answers for it (ADR 0014). The page hears
   * of it and tells the user (ADR 0079). So a manager may rely on what this page reads back, and
   * has to make do with an earlier version of any document, or none, on the next. A removal is
   * accepted the same way.
   */
  writeDocument(project: ProjectId, key: string, value: string): Promise<Result<void>>;
  deleteProject(project: ProjectId): Promise<Result<void>>;
}

/**
 * V15 — how a result leaves the device.
 * `Ok` from `Save` or `Share` means that the platform has a copy of the whole file and hands it on; for a
 * browser that is the page. It does not mean that somebody took it: a share sheet answers when a person has
 * touched it, and no call here can wait for that (ADR 0018). `InvalidArgument` for a file with no
 * name, and `Unsupported` where nothing can take a file, and for a share where `CanShare` says no.
 */
export interface ExportAccess {
  save(filename: string, mimeType: string, bytes: Uint8Array): Promise<Result<void>>;
  canShare(): Promise<Result<boolean>>;
  share(filename: string, mimeType: string, bytes: Uint8Array): Promise<Result<void>>;
}
