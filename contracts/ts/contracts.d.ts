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
  /** What a platform that fuses its sensors itself reports, which is what a browser does. */
  hasOrientation: boolean;
  orientation: Quat;
  /**
   * Whether its heading is a compass's. Steel bends one by tens of degrees indoors, for seconds on end, so
   * it is gone after slowly. A heading that the platform made from its gyroscope is better than what the
   * core makes from the few rates it is handed, and is followed like the tilt (ADR 0109).
   */
  headingFromCompass: boolean;
  /**
   * Whether `angularVelocity` is a measurement. Zero is a real rate, so an empty field cannot say
   * whether the device is still or nobody looked (ADR 0025).
   */
  hasAngularVelocity: boolean;
  /**
   * How far the page is turned under the device, in degrees, which the attitude and the rate are
   * already converted by (ADR 0017, ADR 0025). Only its change is used: a page turn steps the frame
   * both are in, and what is carried between samples is carried into the new one (ADR 0074). Zero
   * for a port with no screen.
   */
  screenAngleDeg: number;
}

export interface PoseSample {
  timestampNs: number;
  orientation: Quat;
  angularVelocity: Vec3;
  /**
   * How much the orientation above is worth: 1.0 for an absolute reading, 0.5 for dead reckoning
   * from one, and zero while no reading has ever anchored it. Rates alone turn it away from a start
   * nobody chose, and leave it at zero however far they go, which keeps a burst from being armed on
   * it (ADR 0041, ADR 0044).
   */
  confidence: number;
}

export type MotionCapability = 'None' | 'OrientationOnly' | 'GyroAccel' | 'GyroAccelMag';

export type PixelFormat = 'Unknown' | 'RGBA8' | 'BGRA8' | 'NV12' | 'I420' | 'Gray8' | 'EncodedJpeg';

export type Residency = 'HeapPinned' | 'HeapUnpinned' | 'GpuTexture' | 'Spilled';

/**
 * A handle, not a buffer. Where the bytes are is asked of `IFrameStoreAccess::ResidencyOf`: a copy
 * of a handle taken before a spill would go on saying that they are in memory.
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
 * A frame reduced to what a screen can take, and the one place where a contract carries pixels and
 * not a handle, because a page has no store to look a handle up in (ADR 0038). A cell's eight
 * frames would be 39 MB whole; at a long edge of 128 they are under 400 KB.
 * Always `RGBA8` with packed rows, as `ImageData` wants them.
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
 * Part of the sphere that no placed frame covers with about 2.5 degrees to spare, and where to aim
 * to fill it. A gap wider than one frame is answered as several: a frame aimed anywhere in the
 * plan's cone around `target` covers its own (ADR 0084).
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
 * taken steps the counter, so two equal ones have taken none since, and a build's gaps can be
 * filled only until then (ADR 0086). The project is here because sessions are counted per core, and
 * another tab's can share a number.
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
   * How long the camera is given to settle after the locks go on, before the first frame is taken.
   * A guess from one phone in one scene: a Pixel's first frame, 16 ms after arming, was a hundred
   * times less sharp than the others, and the second, at 96 ms, was not (ADR 0032).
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
 * `Saving` lasts for a few ticks after a cell, so a client goes on ticking until it is over, also
 * when it has stopped capturing. `NotSaving` is a refusal, by a full disk for one, that later ticks
 * try to undo. `Saved` is also read where only the page knows better: where there is no spill tier
 * at all, and where the disk refused the session document (`IProjectStoreAccess::WriteDocument`).
 */
export type SaveState = 'Saved' | 'Saving' | 'NotSaving';

export interface CaptureGuidance {
  targetNode: NodeId;
  angularErrorDeg: number;
  /**
   * How far the phone is rolled from level about its own view, in degrees in (-180, 180]: positive
   * is clockwise as the user looking along the view sees it, whichever cell is the target. It fades
   * within 15 degrees of straight up or down and is zero within 5, so a cell at a pole asks for no
   * roll (ADR 0072).
   */
  rollErrorDeg: number;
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
  holes: NodeId[];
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

export type BuildStage = 'Queued' | 'Features' | 'PairwiseMatching' | 'GlobalSolve' | 'CoverageCheck' | 'Projecting' | 'Complete' | 'Failed';

export interface BuildProgress {
  id: BuildId;
  stage: BuildStage;
  fraction: number;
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
  preview: FrameRef;
}

/**
 * Everything a pose estimate carries from one batch of samples to the next, so that IPoseEngine can
 * be a pure function of it, and an estimate can be built by hand and replayed against a recorded
 * log (ADR 0016). CaptureSessionManager owns one a session.
 */
export interface PoseState {
  pose: PoseSample;
  /**
   * Whether a sample that measured anything, an attitude or a rate, has arrived. The time between
   * samples is counted from there. It does not say that the orientation is measured: `anchored`
   * does.
   */
  observed: boolean;
  /**
   * Whether the orientation descends from an attitude somebody measured. Set by the first and never
   * cleared, since dead reckoning from one is still an estimate of a measured direction.
   * Rates alone never set it: they say how fast the phone turns and nothing of where it started.
   * Taken for an aim, such a pose would arm bursts on cells nobody pointed at (ADR 0041). Read it
   * as `PoseSample::confidence`.
   */
  anchored: boolean;
  /**
   * Whether the pose descends from an attitude with nothing unmeasured since, so that a prediction
   * from it is worth fusing a reading with. Dead reckoning clears it, and so does a gap, even where
   * a still rate moved nothing (ADR 0074). Confidence is 1.0 with it, and 0.5 for an anchored pose
   * without it.
   */
  absolute: boolean;
  /**
   * The gyroscope's zero offset in rad/s, as far as it has been learned: at rest a gyroscope does
   * not read zero, and dead reckoning integrates the difference. In the frame the rates are
   * reported in, which turns with the page.
   */
  gyroBias: Vec3;
  /**
   * The `ImuSample::screenAngleDeg` that the orientation and the offset above are expressed with. A
   * sample with another finite angle carries both into its frame before it is used (ADR 0074).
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
 * Features extracted from one frame. The bytes are two new frames in the store, which **the caller
 * must `Forget`** (ADR 0051): `Gray8`, a row a feature, packed. A `count` of zero has none.
 */
export interface FeatureSet {
  frame: FrameId;
  /**
   * The shape of that frame, which the keypoints are pixels of. It says how the phone was held, and
   * so which way round the lens reads them (`LensForFrame`, ADR 0082).
   */
  width: number;
  /**
   * The shape of that frame, which the keypoints are pixels of. It says how the phone was held, and
   * so which way round the lens reads them (`LensForFrame`, ADR 0082).
   */
  height: number;
  /**
   * Rows are best first, by the detector's own response, and ties in the order it found them. They
   * are the strongest of those kept, which can be chosen by where they lie too: ORB's are spread
   * over the frame (ADR 0095).
   */
  count: number;
  /** count rows, each as wide as the detector's descriptor */
  descriptors: FrameRef;
  /** Eight bytes a row: x then y as little-endian `float32`, in pixels of the frame named above. */
  keypoints: FrameRef;
  /**
   * Which extractor produced these, opaque to everyone but the engine that stamped it. The bytes do
   * not say how they are to be compared, so an engine refuses a set whose stamp is not its own
   * (ADR 0058). Zero means nobody stamped it, and is refused too.
   */
  extractor: number;
}

/**
 * One match a pairwise rotation agrees with: where it sits in frame `a` and in frame `b`, in
 * pixels. Not in directions, which are pixels already taken through a lens, and the lens is fitted
 * from these (ADR 0066). It starts as NaN, which `Refine` refuses: zero would be the image's corner
 * matched to itself.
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
   * Not a rotation until something writes one. `Quat`'s own default would claim that the two frames
   * face the same way.
   */
  relativeRotation: Quat;
  inliers: number;
  /**
   * How many matches the inliers are counted out of, which is what `accepted` is decided by: eleven
   * agreeing of forty say more than eleven of a hundred. Zero only on a result no engine filled in.
   */
  correspondences: number;
  /**
   * Over the inliers, so it says how tightly the rotation fits what backs it, and nothing of how
   * much that is.
   */
  medianResidualPx: number;
  /**
   * **Whether a global solve should use this pair**, which is not whether there is an answer
   * (ADR 0056). False means that only a minority of the matches back it: the best the pixels
   * offered, and not to be built on. `Refine` leaves it out.
   */
  accepted: boolean;
  /**
   * The matches the rotation agrees with, as many as `inliers`. A focal length cannot be seen in
   * one pair and can in a loop of them, so `Refine` fits the pairs again from these under each one
   * it tries (ADR 0066), and weighs a pair by how far they spread (ADR 0095). Empty on a pair built
   * without them, and then no focal length is fitted.
   */
  inlierMatches: PixelMatch[];
}

/**
 * One frame's sensor prior, with the frame it belongs to. A `PoseSample` names no frame, since the
 * sensor makes them long before there is one, so whoever holds both pairs them here (ADR 0065).
 * **`confidence` zero is how to say that there is no prior**, and the only way. It is what a
 * default `PoseSample` holds, so a pose left unset does not claim that the phone was level.
 */
export interface FramePrior {
  frame: FrameId;
  pose: PoseSample;
  /**
   * The frame's shape, which says how the phone was held, and so which way round the lens reads the
   * pixels of a pair's `inlierMatches` (`LensForFrame`, ADR 0082).
   */
  width: number;
  /**
   * The frame's shape, which says how the phone was held, and so which way round the lens reads the
   * pixels of a pair's `inlierMatches` (`LensForFrame`, ADR 0082).
   */
  height: number;
}

/** What two frames both show, in pixels of each. */
export interface MatchedFrames {
  a: FrameId;
  b: FrameId;
  matches: PixelMatch[];
}

/**
 * One consistent set of absolute rotations for a capture's frames, and how far to trust it. Every
 * error is in degrees.
 */
export interface GlobalSolution {
  /**
   * The frames the solve placed, in the order their priors were given. One it could not place is in
   * `droppedFrames` and in neither of these.
   */
  frames: FrameId[];
  /** parallel to frames */
  rotations: Quat[];
  /**
   * The lens the rotations are expressed under: the one handed in, with its focal lengths times
   * `focalScale`.
   */
  intrinsics: Intrinsics;
  /**
   * How much longer the focal length is that the pairs and the sensor close best under, or one where
   * they do not say to within 3% (ADR 0066, ADR 0110).
   * Not a measure of the camera, nor a lens to start the next capture from (ADR 0095). It also
   * takes up the length of the arm: a phone held out turns about the person, which moves near
   * things as a longer lens would, and 20 cm in a furnished room reads as 1.12.
   */
  focalScale: number;
  /**
   * What the placed frames show of each other. A phone in a hand moves as it turns, so of a room no
   * rotations bring all of it together, and what is left between two frames is for whoever paints them
   * to even out (ADR 0113). Empty where the pairs came without their matches.
   */
  matched: MatchedFrames[];
  /**
   * How far the answer leaves the pairs it used, and over how many. Read them together: no
   * disagreement over eleven pairs and none over zero are the same two figures. Under a fitted
   * `focalScale` a pair is compared as its matches read under it, and not by its own
   * `relativeRotation`.
   */
  medianEdgeErrorDeg: number;
  maxEdgeErrorDeg: number;
  edgesUsed: number;
  /**
   * How many accepted pairs were left out because the others agree with each other and not with
   * them, and the sensor does not take their side (ADR 0095). Never one that is all that joins two pieces, since nothing contradicts it.
   */
  pairsLeftOut: number;
  /**
   * How many priors were anchored rotations, and so had a say in which way the answer faces. The
   * error figures cannot tell an answer twelve priors agreed on from one that a single prior
   * pinned.
   */
  priorsUsed: number;
  /**
   * How many pieces the accepted pairs join the placed frames into. Only the priors place one piece
   * against another, each by the turns to its neighbours, so above one the answer has seams that are
   * degrees out, and no other figure says so. A frame placed on its prior alone is a piece of one.
   */
  pieces: number;
  /** Frames with no anchored prior that no accepted pair connects to one that has it. */
  droppedFrames: FrameId[];
  /** Frames placed by their prior alone, since no accepted pair touches them. */
  priorOnlyFrames: FrameId[];
  /**
   * The frames of every piece where the solver's scan order, and not the evidence, settled some
   * place: pairs that cancel, or priors a half turn apart. The whole piece, because the rest of it
   * is averaged against what the coin decided (ADR 0073). It can be empty where a coin did decide,
   * since a tie the solve passes through leaves no trace (ADR 0080).
   */
  ambiguousFrames: FrameId[];
  /** False when the solve ran out of sweeps; the rotations are the best it reached. */
  converged: boolean;
}

/**
 * **Zero means "the platform will not say", on every measured field.** A guess is worse than
 * silence, because a caller can act on a silence and cannot see a guess: `ArmBurst` keeps the last
 * value where a new one is zero, and a guessed 30 frames a second would replace a measured 15
 * (ADR 0045).
 * Two exceptions. A `false` lock means "no" and "did not say" alike. And the angles are
 * derived from the shape of the frame: both or neither, and zero on either of them or on either
 * side says nothing of all four.
 */
export interface CameraCapabilities {
  /**
   * The mode the camera settled on, not the largest it has. The coverage plan is sized from these,
   * so they have to describe the frames that will arrive.
   */
  maxWidth: number;
  /**
   * The mode the camera settled on, not the largest it has. The coverage plan is sized from these,
   * so they have to describe the frames that will arrive.
   */
  maxHeight: number;
  /**
   * Derived where the platform reports no angles, which is every browser, so these move with the
   * two above.
   */
  horizontalFovDeg: number;
  /**
   * Derived where the platform reports no angles, which is every browser, so these move with the
   * two above.
   */
  verticalFovDeg: number;
  supportsExposureLock: boolean;
  supportsFocusLock: boolean;
  /**
   * Frames per second the camera settled on. A burst asks for them no faster, and waits at least
   * one of them before its first (ADR 0018, ADR 0032): asked for faster than the camera makes them,
   * frames are copies of one exposure.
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
   * The cells of its capture's plan, and how many of them hold a photo that is saved. A total of
   * zero is "not known", never "empty": there is no capture, this build cannot read it, or it was
   * saved before the cells were.
   */
  nodesTotal: number;
  /**
   * The cells of its capture's plan, and how many of them hold a photo that is saved. A total of
   * zero is "not known", never "empty": there is no capture, this build cannot read it, or it was
   * saved before the cells were.
   */
  nodesSatisfied: number;
  /**
   * Whether a capture is written down here. `Resume` may still refuse it. A page reads this and
   * does not try, since a resume that works opens the camera (ADR 0036).
   */
  hasSession: boolean;
  /**
   * Whether it names photos and this device has none of them, so that `Resume` would refuse it
   * (ADR 0083, ADR 0097). False where this build cannot read it, and where the device cannot say.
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
   * `encode.format`, which for JPEG is `.jpg` or `.jpeg` in either case. What else a platform
   * reserves in a name is the export port's to clean, since only it knows the platform.
   */
  filename: string;
  /** share sheet if available, otherwise download */
  share: boolean;
}

/**
 * V1 — how a capture session is sequenced. Holds the live session: its plan, each cell's candidates
 * and the current pose estimate. It decides when to ask each engine and never how: what "best"
 * means is V6's, where a reticle sits V4's, and where bytes are kept V11's.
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
   * Makes a cell a hole again, which guidance leads back to until a burst fills it, and drops a
   * burst in flight on it.
   * With `replace` its photos are deleted, which is written down first, so a store that will not
   * write it keeps them. Without, they stay until that burst, which is then kept whole: a cell
   * holds eight photos, so the worst of the old ones go, but never the picked one. `End` forgets
   * such a request.
   * A camera that would not give its locks back is reported in place of all that. Ask again.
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
   * Builds from what the project's capture last wrote down (ADR 0070), one frame a cell: the picked
   * one where the cell still holds it, and otherwise the best-ranked whose pose was measured. A
   * cell with neither is left out, and the build still completes. Each frame is read through the
   * lens the way round it was held (ADR 0082).
   * Only the checks happen here, and `Poll` does the work, so that no call holds the core's one
   * thread for a whole build. Starting gives up a finished build's panorama. If the store will not
   * let go of it, its status is the answer and the finished build stands.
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
   * Otherwise the store's own status, where it could not read a document or say where a frame is.
   */
  start(project: ProjectId, spec: BuildSpec): Promise<Result<BuildId>>;
  /**
   * Does the build's next step and says where it has got to. `fraction` counts steps: it never goes
   * back, and is one exactly when the build is complete. A build that has ended answers the same
   * however often it is asked, and `failure` says why one failed.
   * A step that fails puts back any capture frame it left out of its tier. What the store will not
   * take back yet, `Cancel` and the next `Start` try again.
   */
  poll(build: BuildId): Promise<Result<BuildProgress>>;
  /**
   * A complete build's panorama: its preview, an equirectangular `RGBA8` frame no wider than the
   * spec's `outputWidth` or 2048. **The core holds it** until the build is cancelled
   * or another is started, so a caller does not `Forget` it.
   * `FailedPrecondition` for a build that has not completed, and for a preview the store no longer
   * holds, since opening another capture lets it go.
   */
  panorama(build: BuildId): Promise<Result<PanoramaRef>>;
  /**
   * The same preview as pixels, at its full size, for a page to draw, which has no store to look a
   * handle up in (ADR 0071). Refused as `Panorama` is, and with the store's own status where it
   * would not read the preview or let go of it after.
   */
  panoramaPreview(build: BuildId): Promise<Result<FramePreview>>;
  /**
   * Where a complete build's sphere is open, and where to aim to fill it, judged by where the solve
   * placed each frame (ADR 0084, ADR 0085). With the capture it judged, which a fill is held to
   * (ADR 0086).
   * One entry is one frame to take, so a gap wider than a frame is several. None is nothing open
   * that the plan asks for: a plan of bands without caps says nothing of the poles.
   * `FailedPrecondition` for a build that has not completed, `Unsupported` for a plan that
   * `ICaptureSessionManager::Resume` would not take either, and otherwise the planner's own status.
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
   * capture that `ICaptureSessionManager::Resume` could take up, so that a page can offer it
   * without trying (ADR 0036).
   * A project store that cannot answer fails the whole listing, since a capture must not read as
   * absent (ADR 0078). Photos that cannot be looked for are listed as if they were here, and
   * `Resume` says what is wrong (ADR 0097).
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
   * The user's own choice of a cell's photo, over the ranking's, from the next build's `Start` on
   * (ADR 0070). A photo the cell no longer holds is accepted here, and gives way to the ranking
   * there.
   *   InvalidArgument     an unset cell or candidate, since zero is what `GetSelection` answers for
   *                       "nobody chose"; a candidate newer than the capture's document, since every
   *                       later identity is issued past every pick (ADR 0070)
   *   NotFound            no such project
   *   FailedPrecondition  a project that holds no capture
   *   Unsupported         a capture this build cannot read
   */
  setSelection(project: ProjectId, node: NodeId, candidate: CandidateId): Promise<Result<void>>;
  /**
   * What was chosen for a cell. **Zero means that nobody has chosen, and is a success**, since
   * every identity starts at one, and a failure would look like a store that could not be read. A
   * project that does not exist and an unset cell are failures.
   */
  getSelection(project: ProjectId, node: NodeId): Promise<Result<CandidateId>>;
  /**
   * Writes a build's preview to a file, always tagged as a photo sphere, since without the tag it
   * opens as a wide photograph (ADR 0087). It is shared where the spec asks and the device can, and
   * saved otherwise. Nothing is handed over unless the whole file is.
   * `panorama` is what `IPanoramaBuildManager::Panorama` answered. That the file is named after the
   * right one is the client's to see to: any frame the store holds is written.
   *   InvalidArgument     no preview, or a filename `ExportSpec::filename` does not allow
   *   FailedPrecondition  the store no longer holds the preview, since opening another capture lets
   *                       it go
   *   Unsupported         a projection other than equirectangular, a format the codec does not
   *                       write, or a device that can take no file
   * Otherwise the codec's own status, or the device's.
   */
  export(panorama: PanoramaRef, spec: ExportSpec): Promise<Result<void>>;
}

/**
 * V9 — where camera frames come from. It offers a lens and a latest frame, and nothing of
 * getUserMedia, so that a folder of frames can stand in for a camera in a manager's test.
 * Every call reads or writes state the device already holds, so that it can answer within the call
 * (ADR 0014). A burst takes time, so there is no verb for one: CaptureSessionManager paces it over
 * PeekPreviewFrame, a frame a tick (ADR 0018).
 */
export interface CameraAccess {
  open(spec: CameraOpenSpec): Promise<Result<CameraCapabilities>>;
  /**
   * What the camera can do now. It opens nothing and asks the user nothing.
   * Asked again wherever it is used (ADR 0045), because it moves: a camera whose exposure was just
   * locked long can drop from 30 frames a second to 15, and `maxBurstFps` is what a burst is paced
   * by (ADR 0018, ADR 0032).
   * `FailedPrecondition` before `Open`, and `CameraUnavailable` where there is no camera at all.
   */
  capabilities(): Promise<Result<CameraCapabilities>>;
  startPreview(): Promise<Result<void>>;
  stopPreview(): Promise<Result<void>>;
  /**
   * The latest frame, as a handle into the frame store. Every frame of every burst comes through
   * here.
   * **Each call allocates a frame that the caller must `Forget`.** No two answer the same handle:
   * the manager keeps these as a burst's candidates, and would score a frame whose bytes had been
   * overwritten and forget it twice. It is why a camera port may reach the frame store (ADR 0021).
   * `FailedPrecondition` before `StartPreview`, `CameraUnavailable` where the camera shows nothing
   * just now, and otherwise the store's own status.
   */
  peekPreviewFrame(): Promise<Result<FrameRef>>;
  /**
   * Takes these locks, or is `FailedPrecondition` where the camera does not hold every one of them
   * already: the page sets them first and reads them back, because a burst must not believe in an
   * exposure that is still moving (ADR 0022). With none named it gives them all back. That is asked
   * for and not waited for, so there `Ok` does not say that the camera let go.
   */
  setLocks(exposure: boolean, whiteBalance: boolean, focus: boolean): Promise<Result<void>>;
  close(): Promise<Result<void>>;
}

/**
 * V12 — where project metadata is persisted. Documents only, never pixels, so that a capture is
 * resumed by reading one and its photos only as they are needed.
 */
export interface ProjectStoreAccess {
  listProjects(): Promise<Result<ProjectId[]>>;
  /**
   * An identity for a new project, above every id this store holds or has issued since it was
   * opened. It is the store's to answer because every page shares the store, and a page's own
   * listing is as old as the page. Two pages all but certainly get different ones (ADR 0081).
   * Issuing creates nothing; the first document written does.
   * One page's ids ascend in the order it issued them, which is how a page tells the newest
   * capture. `FailedPrecondition` when no id is left that a double holds exactly, since every id
   * crosses to the page as one.
   */
  issueProjectId(): Promise<Result<ProjectId>>;
  readDocument(project: ProjectId, key: string): Promise<Result<string>>;
  /**
   * A document is UTF-8 text, and anything else is `InvalidArgument`: the browser keeps it as a
   * JavaScript string, which cannot hold other bytes (ADR 0091).
   * `Ok` says that the document was accepted, and every read here answers it from now on. It does
   * not say that it was saved: the browser saves behind the call, so a full disk, or a tab killed
   * first, loses an accepted write (ADR 0014). The page hears of it and tells the user (ADR 0079).
   * The next page may find an earlier version of any document, or none. A removal is accepted the
   * same way.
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
