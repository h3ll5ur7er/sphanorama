/**
 * The resident half of the camera and motion ports, in the worker the core runs in.
 *
 * The core reads these synchronously, so everything here is state the page established earlier
 * (ADR 0014) and pushed across (ADR 0019). A `MediaStream` cannot come across, so stopping one is a
 * callback, and samples arrive as flat doubles because those transfer without a copy.
 */

import type { LockState } from './camera';
import type { GrabbedFrame } from './preview-frame';
import type {
  CameraCapabilities as CoreCameraCapabilities,
  ImuSample,
} from '../../../contracts/ts/contracts';

/**
 * What this host answers `host_camera_metric` with. It extends the generated mirror of the core's
 * struct, so a field added in C++ and missing here fails to compile rather than reading as zero.
 *
 * `supportsWhiteBalanceLock` is the page's alone: `SetLocks` takes the flag, and the core's struct has
 * no field for it.
 */
export interface CameraCapabilities extends CoreCameraCapabilities {
  supportsWhiteBalanceLock: boolean;
}

/** Nothing locked — what a host with no camera reports, and what closing one goes back to. */
const NO_LOCKS: LockState = { exposure: false, whiteBalance: false, focus: false };

/**
 * How many doubles one ImuSample occupies on the way to the core. Not the generated codec, which is the
 * facade's. Each side names its layout to the other and refuses a mismatch, because in a checkout the page
 * and the core can come from different builds.
 */
export const MOTION_SAMPLE_DOUBLES = 18;

/**
 * Which layout that is. Bump it on any change to the order, units or sense of a field as well as the
 * length: a reordering of eighteen doubles decodes just as quietly wrong.
 */
export const MOTION_SAMPLE_LAYOUT = 2;

/**
 * Whether the core this page booted reads the motion this page writes. Asked before the camera
 * is: the core's own refusal comes at `Begin`, by which time the page has opened one (ADR 0074).
 */
export function coreReadsThisPagesMotion(coreLayout: number | null): boolean {
  return coreLayout === MOTION_SAMPLE_LAYOUT;
}

/**
 * The most samples kept while the core is not draining. A capture loop that stalls must not be able to
 * kill the tab, so the oldest go first.
 */
export const MOTION_BUFFER_LIMIT = 512;

export interface CaptureHost {
  cameraOpen(): boolean;
  cameraCapabilities(): CameraCapabilities;
  setCamera(camera: Omit<CameraCapabilities, 'horizontalFovDeg' | 'verticalFovDeg'>): void;
  /**
   * Updates the camera this host is holding, and does nothing when it holds none (ADR 0045).
   *
   * Not `setCamera`, because a pushed fact can arrive late: the core closes the camera from inside this
   * worker, and what the page read just before would then hand it back a camera that is gone.
   */
  refreshCamera(camera: Omit<CameraCapabilities, 'horizontalFovDeg' | 'verticalFovDeg'>): void;
  clearCamera(): void;

  /**
   * Which locks the page confirmed are held (ADR 0022). State and not a call, because applying a lock is
   * asynchronous and `ICameraAccess::SetLocks` cannot wait: the page applies them before a burst is armed.
   */
  cameraLocks(): LockState;
  setCameraLocks(locks: LockState): void;
  /**
   * Called from `ICameraAccess::SetLocks` when the core wants the locks back. The track is on the page,
   * so it can only ask. The state here goes at once, or the next burst could arm on it.
   */
  releaseCameraLocks(): void;

  /**
   * What the camera shows, or null without a picture: `ICameraAccess::PeekPreviewFrame` is synchronous
   * and has nothing to wait with (ADR 0021). A frame of the browser's own is read here, when the core
   * asks, because that is most of what a picture costs and the core takes few of them (ADR 0099).
   */
  previewFrame(): GrabbedFrame | null;
  /** Each replaces the last one. A queue would hand a burst frames from before the phone was aimed. */
  setPreviewFrame(frame: GrabbedFrame): void;
  setVideoFrame(frame: VideoFrame): void;
  /**
   * The tick that the picture was for is over. One that was kept would pass for a new one later, and
   * holds a buffer that the camera wants back.
   */
  dropPreviewFrame(): void;

  /**
   * "None" to a core that reads another layout, or names none. It then refuses `Begin` as it does without
   * a sensor (ADR 0044), rather than start a capture whose motion never arrives. A backstop: the page has
   * refused before that, from the layout the core named at boot (ADR 0074).
   */
  motionCapability(layout?: number): string;
  setMotion(capability: string): void;

  /** Flat doubles, as `flattenImuSamples` produces them. Nothing here awaits anything. */
  pushMotion(doubles: ArrayLike<number>): void;
  /**
   * Called from `IMotionSensorAccess::Drain`, with the layout it reads. Empty for any other, and the
   * samples stay: read in another layout a sample decodes into plausible values rather than failing.
   */
  motionDrain(maxSamples: number, layout?: number): number[];
  /** The layout this page writes, which a core checks before it reads anything. */
  readonly motionSampleLayout: number;
  /** Called from C++ on Stop: samples from a finished session must not seed the next one. */
  resetMotion(): void;

  /**
   * Called from `ICameraAccess::Close`. It forgets the camera and asks the page, which holds the stream,
   * to stop it (ADR 0019).
   */
  closeCamera(): void;
}

/**
 * A rear phone camera, roughly: the browser does not report field of view, and the plan needs one. A
 * wrong guess shows as cells that overlap more or less than intended. A build corrects it for its own
 * capture only: what it fits takes up the arm's length too, so it is not this camera's (ADR 0095).
 */
const ASSUMED_LONG_EDGE_FOV_DEG = 66;
const FALLBACK_ASPECT = 4 / 3;

export function deriveFieldOfView(width: number, height: number, longEdgeFovDeg: number) {
  // The assumption is about a lens, which does not change when the phone is turned, and the browser
  // reports the track as the phone is held. So the wide angle goes to the long edge, not to `width`:
  // read onto the short one, a Pixel 9 Pro XL came out 81.8 degrees tall and its plan had gaps.
  const known = width > 0 && height > 0;
  const long = known ? Math.max(width, height) : 1;
  const short = known ? Math.min(width, height) : 1 / FALLBACK_ASPECT;
  const toRad = Math.PI / 180;
  // By the tangent. Scaling the angle itself would overstate the narrow one and leave gaps.
  const shortEdgeFovDeg = (2 * Math.atan(Math.tan((longEdgeFovDeg * toRad) / 2) * (short / long))) / toRad;
  // Named back onto the frame's own axes at the end, because that is what the planner reasons in.
  const portrait = known && height > width;
  return {
    horizontalFovDeg: portrait ? shortEdgeFovDeg : longEdgeFovDeg,
    verticalFovDeg: portrait ? longEdgeFovDeg : shortEdgeFovDeg,
  };
}

/** Samples as the flat doubles the core reads, in one buffer that transfers without a copy. */
export function flattenImuSamples(samples: ImuSample[]): Float64Array {
  const flat = new Float64Array(samples.length * MOTION_SAMPLE_DOUBLES);
  samples.forEach((sample, index) => {
    // Each optional group is preceded by the flag that says whether it was measured, so a reader
    // cannot take a zero for a reading. The order is the wire format: it is spelled out again in
    // motion_sample_layout.cpp, and any change to it bumps MOTION_SAMPLE_LAYOUT on both sides.
    flat.set(
      [
        sample.timestampNs,
        sample.hasAngularVelocity ? 1 : 0,
        sample.angularVelocity.x,
        sample.angularVelocity.y,
        sample.angularVelocity.z,
        sample.acceleration.x,
        sample.acceleration.y,
        sample.acceleration.z,
        sample.hasMagnetometer ? 1 : 0,
        sample.magneticField.x,
        sample.magneticField.y,
        sample.magneticField.z,
        sample.hasOrientation ? 1 : 0,
        sample.orientation.w,
        sample.orientation.x,
        sample.orientation.y,
        sample.orientation.z,
        sample.screenAngleDeg,
      ],
      index * MOTION_SAMPLE_DOUBLES,
    );
  });
  return flat;
}

/** Stops a camera stream, every track of it: any one left live keeps the camera light on. */
export function stopCameraStream(stream: MediaStream | null): void {
  stream?.getTracks().forEach((track) => track.stop());
}

export interface CaptureHostOptions {
  /** Stops the camera the page opened. Absent where nobody holds a stream. */
  onCloseCamera?: () => void;
  /** Puts the camera's locks back. Absent where nobody holds a track. */
  onReleaseCameraLocks?: () => void;
  /** Reads a frame of the browser's own. Absent where none is sent. */
  readVideoFrame?: ((frame: VideoFrame) => GrabbedFrame) | null;
  /** That one could not be read. The page has another way to send a picture. */
  onUnreadableFrame?: () => void;
}

export function createCaptureHost(options: CaptureHostOptions = {}): CaptureHost {
  let camera: CameraCapabilities | null = null;
  let preview: GrabbedFrame | null = null;
  /** One that nobody has read yet. Whoever empties this closes it. */
  let unread: VideoFrame | null = null;
  let locks: LockState = NO_LOCKS;
  let motion = 'None';
  // Doubles, which is what both the page's push and the core's drain are.
  let buffered: number[] = [];

  /**
   * The camera, and what was true only of it. A lock or a frame that outlived it would have the next
   * burst believe an exposure is fixed, or keep a picture of where the phone used to point.
   */
  function forgetCamera() {
    camera = null;
    dropPreviewFrame();
    locks = NO_LOCKS;
  }

  function dropPreviewFrame() {
    preview = null;
    unread?.close();
    unread = null;
  }

  function setPreviewFrame(frame: GrabbedFrame) {
    dropPreviewFrame();
    // The core sizes its copy from width and height, so a shorter buffer would have it read past the end.
    if (frame.bytes.length === frame.width * frame.height * 4) preview = frame;
  }

  return {
    cameraOpen: () => camera !== null,

    cameraCapabilities(): CameraCapabilities {
      return (
        camera ?? {
          maxWidth: 0,
          maxHeight: 0,
          horizontalFovDeg: 0,
          verticalFovDeg: 0,
          maxBurstFps: 0,
          supportsTorch: false,
          supportsExposureLock: false,
          supportsWhiteBalanceLock: false,
          supportsFocusLock: false,
        }
      );
    },

    cameraLocks: () => locks,
    setCameraLocks(next: LockState) {
      // As in `refreshCamera`: the page pushes both together, so both can lose the race with a close.
      if (camera === null) return;
      locks = next;
    },

    releaseCameraLocks() {
      locks = NO_LOCKS;
      options.onReleaseCameraLocks?.();
    },

    setCamera(opened) {
      forgetCamera();
      camera = {
        ...opened,
        ...deriveFieldOfView(opened.maxWidth, opened.maxHeight, ASSUMED_LONG_EDGE_FOV_DEG),
      };
    },

    refreshCamera(opened) {
      if (camera === null) return;
      camera = {
        ...opened,
        ...deriveFieldOfView(opened.maxWidth, opened.maxHeight, ASSUMED_LONG_EDGE_FOV_DEG),
      };
    },

    clearCamera: forgetCamera,

    closeCamera() {
      forgetCamera();
      options.onCloseCamera?.();
    },

    previewFrame() {
      if (unread !== null) {
        try {
          // Closes it too, and only after the pixels are out of it.
          setPreviewFrame(options.readVideoFrame!(unread));
        } catch (cause) {
          // Thrown on, it would end the core (ADR 0091). Without a picture the core drops the burst.
          console.error('sphanorama worker: a camera frame could not be read', cause);
          dropPreviewFrame();
          options.onUnreadableFrame?.();
        }
      }
      return preview;
    },

    setPreviewFrame,
    setVideoFrame(frame: VideoFrame) {
      dropPreviewFrame();
      unread = frame;
    },
    dropPreviewFrame,

    motionCapability: (layout?: number) => (layout === MOTION_SAMPLE_LAYOUT ? motion : 'None'),
    setMotion(capability: string) {
      motion = capability;
    },

    pushMotion(doubles: ArrayLike<number>) {
      for (let i = 0; i < doubles.length; i++) buffered.push(doubles[i]);
      const ceiling = MOTION_BUFFER_LIMIT * MOTION_SAMPLE_DOUBLES;
      if (buffered.length > ceiling) buffered = buffered.slice(buffered.length - ceiling);
    },

    motionDrain(maxSamples: number, layout?: number): number[] {
      if (layout !== MOTION_SAMPLE_LAYOUT) return [];
      return buffered.splice(0, Math.max(0, maxSamples) * MOTION_SAMPLE_DOUBLES);
    },

    motionSampleLayout: MOTION_SAMPLE_LAYOUT,

    resetMotion() {
      buffered = [];
    },
  };
}
