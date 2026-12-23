// The resident half of the camera and motion ports, in the context the core runs in.
//
// The core reads these synchronously, so everything here is state the page has already
// established (ADR 0014) and pushed across (ADR 0019). The one piece of real arithmetic is the
// field of view, which the browser does not report and the coverage plan cannot be built without.
import { describe, expect, it } from 'vitest';

import {
  MOTION_BUFFER_LIMIT, MOTION_SAMPLE_DOUBLES, MOTION_SAMPLE_LAYOUT, coreReadsThisPagesMotion,
  createCaptureHost, deriveFieldOfView, flattenImuSamples, stopCameraStream,
} from './capture-host';

describe('deriveFieldOfView', () => {
  it('puts the assumed angle on the frame\'s long edge, whichever edge that is', () => {
    // The 66 degrees is a guess about a *lens*, and a lens does not change when the phone is
    // turned. The browser reports the track in the device's current orientation, so a phone held
    // upright answers 960x1280 — and reading the assumption onto `width` there applies it to the
    // sensor's short side and derives a taller angle than the camera has. Measured on a Pixel 9
    // Pro XL: 960x1280 derived 81.8 degrees vertical, planned 22 cells for a sphere that needs
    // more, and would have left gaps between them.
    const landscape = deriveFieldOfView(1280, 960, 66);
    expect(landscape.horizontalFovDeg).toBeCloseTo(66, 6);
    expect(landscape.verticalFovDeg).toBeCloseTo(51.9, 1);

    const portrait = deriveFieldOfView(960, 1280, 66);
    expect(portrait.verticalFovDeg).toBeCloseTo(66, 6);
    // The half that matters: asserting only the 66 would pass even when the assumption was read
    // onto the short edge, because naming the angles back onto the frame's axes happens after the
    // derivation and would still put the wide one on the long side.
    expect(portrait.horizontalFovDeg).toBeCloseTo(51.9, 1);
  });

  it('answers the same lens turned on its side, not a different one', () => {
    const landscape = deriveFieldOfView(1280, 960, 66);
    const portrait = deriveFieldOfView(960, 1280, 66);
    expect(portrait.horizontalFovDeg).toBeCloseTo(landscape.verticalFovDeg, 6);
    expect(portrait.verticalFovDeg).toBeCloseTo(landscape.horizontalFovDeg, 6);
  });

  it('never derives an angle wider than the one it assumed', () => {
    // The assumption is the widest thing the lens sees. Anything derived from it is across a
    // shorter edge, so an answer above it means the assumption landed on the wrong axis.
    for (const [width, height] of [[1280, 960], [960, 1280], [1920, 1080], [1080, 1920], [640, 640]]) {
      const fov = deriveFieldOfView(width, height, 66);
      expect(Math.max(fov.horizontalFovDeg, fov.verticalFovDeg)).toBeLessThanOrEqual(66 + 1e-9);
    }
  });

  it('derives the vertical angle from the real aspect ratio', () => {
    // The browser reports the resolution it settled on, so the aspect is genuine even though the
    // horizontal angle is an assumption. Scaling one by the other beats assuming both.
    const wide = deriveFieldOfView(1920, 1080, 66);
    const tall = deriveFieldOfView(1080, 1920, 66);
    expect(wide.verticalFovDeg).toBeLessThan(wide.horizontalFovDeg);
    expect(tall.verticalFovDeg).toBeGreaterThan(wide.verticalFovDeg);
  });

  it('is consistent with the tangent relationship rather than a linear scale', () => {
    // Angles do not scale linearly with sensor dimensions; treating them as if they did would
    // overstate the vertical angle and leave gaps between rings.
    const { horizontalFovDeg, verticalFovDeg } = deriveFieldOfView(1920, 1080, 66);
    const toRad = Math.PI / 180;
    const expected = 2 * Math.atan(Math.tan((horizontalFovDeg * toRad) / 2) * (1080 / 1920));
    expect(verticalFovDeg).toBeCloseTo(expected / toRad, 6);
  });

  it('falls back to a plausible lens when the browser reports no resolution', () => {
    // Some devices report zeroes until the first frame arrives; a zero field of view would make
    // the planner refuse to plan at all.
    const fov = deriveFieldOfView(0, 0, 66);
    expect(fov.horizontalFovDeg).toBeGreaterThan(0);
    expect(fov.verticalFovDeg).toBeGreaterThan(0);
  });

  it('never reports an angle at or past a half turn', () => {
    for (const [w, h] of [[1, 10000], [10000, 1], [640, 480]]) {
      const fov = deriveFieldOfView(w, h, 66);
      expect(fov.verticalFovDeg).toBeGreaterThan(0);
      expect(fov.verticalFovDeg).toBeLessThan(180);
    }
  });
});

describe('capture host', () => {
  it('reports no camera until the page opens one', () => {
    const host = createCaptureHost();
    expect(host.cameraOpen()).toBe(false);
    expect(host.cameraCapabilities().maxWidth).toBe(0);
  });

  it('reports what the page opened', () => {
    const host = createCaptureHost();
    host.setCamera({
      maxWidth: 1920, maxHeight: 1080, maxBurstFps: 30, supportsTorch: true,
      supportsExposureLock: false, supportsWhiteBalanceLock: false,
      supportsFocusLock: false,
    });
    expect(host.cameraOpen()).toBe(true);
    const caps = host.cameraCapabilities();
    expect(caps.maxWidth).toBe(1920);
    expect(caps.horizontalFovDeg).toBeGreaterThan(0);
    expect(caps.verticalFovDeg).toBeGreaterThan(0);
  });

  it('a refresh updates a camera it has and cannot conjure one it has not', () => {
    // ADR 0045's push, and the reason it is a different verb from `setCamera`. A pushed fact can
    // arrive late: the core closes the camera from inside this worker and the page learns by a
    // message, so an arm parked on `applyConstraints` can resume in the gap and push what it read
    // beforehand. Through `setCamera` that hands the core a camera back — `cameraOpen()` true
    // again on a struct read off a dead track, and the next `Begin` plans a whole tessellation
    // from it, measured at 32 cells.
    //
    // The page guards it too, and cannot close it: a page guard can only refuse on a close it has
    // already been *told* about. Here the question does not arise.
    const opened = {
      maxWidth: 1920, maxHeight: 1080, maxBurstFps: 30, supportsTorch: false,
      supportsExposureLock: true, supportsWhiteBalanceLock: true, supportsFocusLock: true,
    };
    const host = createCaptureHost();

    host.refreshCamera(opened);
    expect(host.cameraOpen(), 'a refresh opened a camera nobody had opened').toBe(false);

    host.setCamera(opened);
    // What a pinned exposure does to a real camera, which is the whole reason the push exists.
    host.refreshCamera({ ...opened, maxBurstFps: 15 });
    expect(host.cameraCapabilities().maxBurstFps, 'the refresh did not reach the core').toBe(15);

    host.closeCamera();
    host.refreshCamera(opened);
    expect(host.cameraOpen(), 'a late refresh handed back a camera the core had closed').toBe(false);
  });

  it('carries the camera rate through to what the core reads', () => {
    // `maxBurstFps` is what `CaptureSessionManager` floors a burst's interval and settle with
    // (ADR 0018, ADR 0032). It crosses four hand-written mirrors of one C++ struct to get here —
    // the adapter's `CameraCapabilities`, the worker protocol's `CameraOpening`, this host's, and
    // the EM_JS metric switch — and it was missing from every one of them, so the field the core
    // read was the C++ default. Zero, which the core is right to treat as "the platform will not
    // say"; a floor that is off is indistinguishable from a browser that declined to answer,
    // which is why nothing noticed for the life of the field.
    const host = createCaptureHost();
    host.setCamera({
      maxWidth: 1920, maxHeight: 1080, maxBurstFps: 30, supportsTorch: false,
      supportsExposureLock: false, supportsWhiteBalanceLock: false,
      supportsFocusLock: false,
    });
    expect(host.cameraCapabilities().maxBurstFps).toBe(30);
  });

  it('reports no rate rather than a guess when there is no camera', () => {
    const host = createCaptureHost();
    expect(host.cameraCapabilities().maxBurstFps).toBe(0);
  });

  it('forgets the camera when the page closes it', () => {
    // A stale capability set would let the core plan a capture against a camera that is gone.
    const host = createCaptureHost();
    host.setCamera({
      maxWidth: 1920, maxHeight: 1080, maxBurstFps: 30, supportsTorch: false,
      supportsExposureLock: false, supportsWhiteBalanceLock: false,
      supportsFocusLock: false,
    });
    host.clearCamera();
    expect(host.cameraOpen()).toBe(false);
  });

  it('reports motion as absent until the page starts it', () => {
    const host = createCaptureHost();
    expect(host.motionCapability(MOTION_SAMPLE_LAYOUT)).toBe('None');
  });

  it('reports no motion to a core that reads another layout, so it refuses to begin', () => {
    // A core that cannot read this page's samples would otherwise start a capture whose motion
    // never arrives: the reticle parked, and nothing saying why. Refused at `Begin`, "no motion" is
    // the refusal a capture already has words for (ADR 0044).
    const host = createCaptureHost();
    host.setMotion('OrientationOnly');
    expect(host.motionCapability()).toBe('None');
    expect(host.motionCapability(MOTION_SAMPLE_LAYOUT - 1)).toBe('None');
    expect(host.motionCapability(MOTION_SAMPLE_LAYOUT + 1)).toBe('None');
    expect(host.motionCapability(MOTION_SAMPLE_LAYOUT)).toBe('OrientationOnly');
  });

  it('reports the motion capability the page negotiated', () => {
    // Absence is a supported configuration, so this has to distinguish "not started" from
    // "started and there is nothing there".
    const host = createCaptureHost();
    host.setMotion('OrientationOnly');
    expect(host.motionCapability(MOTION_SAMPLE_LAYOUT)).toBe('OrientationOnly');
    host.setMotion('None');
    expect(host.motionCapability(MOTION_SAMPLE_LAYOUT)).toBe('None');
  });
});

describe('the motion buffer the core drains', () => {
  const sample = (timestampNs: number) => ({
    timestampNs,
    hasAngularVelocity: true,
    angularVelocity: { x: 1, y: 2, z: 3 },
    acceleration: { x: 4, y: 5, z: 6 },
    hasMagnetometer: false,
    magneticField: { x: 0, y: 0, z: 0 },
    hasOrientation: true,
    orientation: { w: 1, x: 0, y: 0, z: 0 },
    screenAngleDeg: 270,
  });

  it('hands back every field in the order the core reads them', () => {
    // The order is the wire format for this port. It is flat doubles rather than the generated
    // codec because the codec exists for the facade, and a second marshalling path inside a
    // resource access is exactly what the port pattern is meant to avoid.
    const host = createCaptureHost();
    host.pushMotion(flattenImuSamples([sample(7)]));
    expect(host.motionDrain(4, MOTION_SAMPLE_LAYOUT)).toEqual([
      7, 1, 1, 2, 3, 4, 5, 6, 0, 0, 0, 0, 1, 1, 0, 0, 0, 270,
    ]);
  });

  it('hands nothing to a core that reads another layout, and keeps the samples', () => {
    // The page and the core are fetched separately and cached separately, so the first launch
    // after a deploy can pair a new page with the core before it. Read in another layout, samples
    // decode into plausible values rather than failing, wrong attitudes among them. A core that
    // names no layout is one from before the layout said which it was.
    const host = createCaptureHost();
    host.pushMotion(flattenImuSamples([sample(1), sample(2)]));
    expect(host.motionDrain(8)).toEqual([]);
    expect(host.motionDrain(8, MOTION_SAMPLE_LAYOUT - 1)).toEqual([]);
    expect(host.motionDrain(8, MOTION_SAMPLE_LAYOUT + 1)).toEqual([]);
    expect(host.motionDrain(8, MOTION_SAMPLE_LAYOUT)).toHaveLength(2 * MOTION_SAMPLE_DOUBLES);
  });

  it('tells the page before it asks for a camera whether the core can read its motion', () => {
    // The core's own refusal comes at `Begin`, and the page opens the camera before that.
    expect(coreReadsThisPagesMotion(MOTION_SAMPLE_LAYOUT)).toBe(true);
    expect(coreReadsThisPagesMotion(MOTION_SAMPLE_LAYOUT - 1)).toBe(false);
    expect(coreReadsThisPagesMotion(MOTION_SAMPLE_LAYOUT + 1)).toBe(false);
    expect(coreReadsThisPagesMotion(null)).toBe(false);
  });

  it('says which layout it writes, so a core can refuse a page that writes another', () => {
    expect(createCaptureHost().motionSampleLayout).toBe(MOTION_SAMPLE_LAYOUT);
  });

  it('drains what it hands over, so the core never integrates a sample twice', () => {
    const host = createCaptureHost();
    host.pushMotion(flattenImuSamples([sample(1), sample(2)]));
    expect(host.motionDrain(8, MOTION_SAMPLE_LAYOUT)).toHaveLength(2 * MOTION_SAMPLE_DOUBLES);
    expect(host.motionDrain(8, MOTION_SAMPLE_LAYOUT)).toEqual([]);
  });

  it('respects the batch the core asked for and keeps the rest', () => {
    const host = createCaptureHost();
    host.pushMotion(flattenImuSamples([sample(1), sample(2), sample(3)]));
    expect(host.motionDrain(2, MOTION_SAMPLE_LAYOUT)).toHaveLength(2 * MOTION_SAMPLE_DOUBLES);
    expect(host.motionDrain(8, MOTION_SAMPLE_LAYOUT)).toHaveLength(1 * MOTION_SAMPLE_DOUBLES);
  });

  it('drops the oldest rather than growing without bound', () => {
    // A capture loop that stalls must not be able to kill the tab, and a stale orientation is
    // worthless anyway — the newest samples are the ones worth keeping.
    const host = createCaptureHost();
    host.pushMotion(flattenImuSamples(
      Array.from({ length: MOTION_BUFFER_LIMIT + 10 }, (_u, i) => sample(i))));
    const drained = host.motionDrain(MOTION_BUFFER_LIMIT + 10, MOTION_SAMPLE_LAYOUT);
    expect(drained).toHaveLength(MOTION_BUFFER_LIMIT * MOTION_SAMPLE_DOUBLES);
    expect(drained[0]).toBe(10);   // the first ten were dropped, not the last ten
  });
});

describe('closing and resetting', () => {
  it('stops every track when the core closes the camera', () => {
    // Video alone is not enough: any live track keeps the indicator lit, and a user who ended a
    // capture reasonably reads that as the app still watching them.
    const stopped: string[] = [];
    const track = (kind: string) => ({ kind, stop: () => stopped.push(kind) });
    const stream = { getTracks: () => [track('video'), track('audio')] } as unknown as MediaStream;

    stopCameraStream(stream);
    expect(stopped).toEqual(['video', 'audio']);
  });

  it('asks whoever holds the stream to stop it, and forgets the camera either way', () => {
    // The host cannot stop a MediaStream from the worker it runs in, so Close is a request. The
    // capabilities go regardless, or the core could plan a capture against a camera that is gone.
    let asked = 0;
    const host = createCaptureHost({ onCloseCamera: () => { asked += 1; } });
    host.setCamera({
      maxWidth: 640, maxHeight: 480, maxBurstFps: 0, supportsTorch: false,
      supportsExposureLock: false, supportsWhiteBalanceLock: false,
      supportsFocusLock: false,
    });
    expect(host.cameraOpen()).toBe(true);

    host.closeCamera();
    expect(asked).toBe(1);
    expect(host.cameraOpen()).toBe(false);
  });

  it('survives a close with nobody holding a stream', () => {
    const host = createCaptureHost();
    expect(() => host.closeCamera()).not.toThrow();
  });

  it('drops buffered samples when the sensor stops', () => {
    // Samples from a finished session describe a pose nobody asked for; handing them to the next
    // one would start it looking the wrong way.
    const host = createCaptureHost();
    host.pushMotion(flattenImuSamples([{
      timestampNs: 1, hasAngularVelocity: false,
      angularVelocity: { x: 0, y: 0, z: 0 }, acceleration: { x: 0, y: 0, z: 0 },
      hasMagnetometer: false, magneticField: { x: 0, y: 0, z: 0 },
      hasOrientation: true, orientation: { w: 1, x: 0, y: 0, z: 0 }, screenAngleDeg: 0,
    }]));
    host.resetMotion();
    expect(host.motionDrain(8, MOTION_SAMPLE_LAYOUT)).toEqual([]);
  });
});

describe('the resident preview frame', () => {
  const frame = (width: number, height: number, fill = 1) => ({
    width, height, bytes: new Uint8Array(width * height * 4).fill(fill),
  });

  it('reports no frame until one has been pushed', () => {
    // The core asks through a synchronous port, so "not yet" has to be an answer rather than a
    // wait. A burst that peeks before the first frame arrives is told, and abandons.
    const host = createCaptureHost();
    expect(host.previewFrame()).toBeNull();
  });

  it('holds the latest frame for the core to read', () => {
    const host = createCaptureHost();
    host.setPreviewFrame(frame(4, 3, 0xAB));

    const held = host.previewFrame();
    expect(held).not.toBeNull();
    expect(held!.width).toBe(4);
    expect(held!.height).toBe(3);
    expect(held!.bytes[0]).toBe(0xAB);
  });

  it('replaces the previous frame rather than queueing', () => {
    // Latest, not next: a queue would hand a burst frames from before the phone was aimed, and
    // the manager paces itself on the clock rather than on how many arrived.
    const host = createCaptureHost();
    host.setPreviewFrame(frame(4, 3, 1));
    host.setPreviewFrame(frame(8, 6, 2));

    expect(host.previewFrame()!.width).toBe(8);
    expect(host.previewFrame()!.bytes[0]).toBe(2);
  });

  it('forgets the frame when the camera closes', () => {
    // A frame from a camera that is gone would let a burst armed afterwards capture the last
    // thing the old stream saw, which is a picture of somewhere the phone no longer points.
    const host = createCaptureHost();
    host.setPreviewFrame(frame(4, 3));
    host.closeCamera();

    expect(host.previewFrame()).toBeNull();
  });

  it('forgets the frame when the camera is cleared', () => {
    const host = createCaptureHost();
    host.setPreviewFrame(frame(4, 3));
    host.clearCamera();

    expect(host.previewFrame()).toBeNull();
  });

  it('forgets the frame when another camera takes over without a close between', () => {
    // A burst can be armed before the new camera's first frame, and would file the old one's.
    const opened = {
      maxWidth: 1280, maxHeight: 960, maxBurstFps: 30, supportsTorch: false,
      supportsExposureLock: false, supportsWhiteBalanceLock: false, supportsFocusLock: false,
    };
    const host = createCaptureHost();
    host.setCamera(opened);
    host.setPreviewFrame(frame(4, 3));
    host.setCamera(opened);

    expect(host.previewFrame()).toBeNull();
  });

  it('refuses a frame whose bytes do not match its dimensions', () => {
    // The length is what the core sizes its copy from. A short buffer would have it read past
    // the end of the transferred memory, which is the one failure here that is not a bad picture.
    const host = createCaptureHost();
    host.setPreviewFrame({ width: 4, height: 3, bytes: new Uint8Array(4 * 3 * 4 - 1) });

    expect(host.previewFrame()).toBeNull();
  });
});

describe('which locks the camera is holding', () => {
  it('reports nothing locked before anything has been applied', () => {
    const host = createCaptureHost();
    expect(host.cameraLocks()).toEqual({ exposure: false, whiteBalance: false, focus: false });
  });

  const aCamera = {
    maxWidth: 1920, maxHeight: 1080, maxBurstFps: 30, supportsTorch: false,
    supportsExposureLock: true, supportsWhiteBalanceLock: true, supportsFocusLock: true,
  };

  it('reports what the page confirmed, not what it asked for', () => {
    // The distinction this whole path exists for: applyConstraints resolving is not the mode
    // changing, so what crosses is the state read back off the track (ADR 0022).
    const host = createCaptureHost();
    host.setCamera(aCamera);
    host.setCameraLocks({ exposure: true, whiteBalance: false, focus: true });

    expect(host.cameraLocks()).toEqual({ exposure: true, whiteBalance: false, focus: true });
  });

  it('forgets the locks when the camera closes', () => {
    // A lock belongs to a track. Reporting one held after the stream is gone would let the next
    // session arm a burst believing an exposure was fixed by a camera that no longer exists.
    //
    // With a camera opened first, so the zeros afterwards are evidence rather than a default —
    // both this and the test above set locks on a host holding no camera, which since those
    // reports are dropped meant neither was asserting what it named.
    const host = createCaptureHost();
    host.setCamera(aCamera);
    host.setCameraLocks({ exposure: true, whiteBalance: true, focus: true });
    expect(host.cameraLocks().exposure, 'nothing was ever held to forget').toBe(true);

    host.closeCamera();
    expect(host.cameraLocks().exposure).toBe(false);
  });

  it('drops a lock report for a camera it is not holding', () => {
    // The other half of the race `refreshCamera` exists for. `armOnce` pushes the confirmed locks
    // and the live capability set back to back with no `await` between, so a race with the core's
    // own `closeCamera` delivers both — and hardening only the camera half leaves this one landing
    // three held locks on a host that has just cleared its camera.
    //
    // Also the reopen: `clearCamera` and `closeCamera` reset the locks and `setCamera` did not, so
    // a claim made against one camera could be read against its replacement.
    const host = createCaptureHost();
    host.setCameraLocks({ exposure: true, whiteBalance: true, focus: true });
    expect(host.cameraLocks().exposure, 'a lock was held by no camera at all').toBe(false);

    host.setCamera(aCamera);
    host.setCameraLocks({ exposure: true, whiteBalance: true, focus: true });
    host.closeCamera();
    host.setCameraLocks({ exposure: true, whiteBalance: true, focus: true });
    expect(host.cameraLocks().exposure, 'a lock report landed on a closed camera').toBe(false);
  });

  it('a camera arriving brings its own lock state, which is none', () => {
    // `setCamera`'s reset, on its own. The test above reaches the same assertion through
    // `closeCamera`, which zeroes the locks itself — so it was claiming this line and asserting
    // that one, which a reviewer measured by deleting the reset and watching the whole suite
    // stay green.
    //
    // Here nothing else can make it false: one camera takes a lock, a second arrives without
    // anything being closed or cleared in between. That is a device switch, and the new device is
    // holding nothing.
    const host = createCaptureHost();
    host.setCamera(aCamera);
    host.setCameraLocks({ exposure: true, whiteBalance: true, focus: true });
    expect(host.cameraLocks().exposure).toBe(true);

    host.setCamera({ ...aCamera, maxWidth: 1280, maxHeight: 720 });
    expect(host.cameraLocks().exposure, 'a lock claim was read against its replacement')
      .toBe(false);
  });

  it('forgets the locks when the camera is cleared', () => {
    // With a camera open first, for the reason its two siblings above were repaired: a lock report
    // is dropped when the host holds no camera, so setting one on an empty host and then asserting
    // zeros asserts the default. Two of the three were fixed when that drop was added and this one
    // was missed — the same one-of-three shape this branch has now recorded four times.
    const host = createCaptureHost();
    host.setCamera(aCamera);
    host.setCameraLocks({ exposure: true, whiteBalance: true, focus: true });
    expect(host.cameraLocks().focus, 'nothing was ever held to forget').toBe(true);

    host.clearCamera();
    expect(host.cameraLocks().focus).toBe(false);
  });

  it('asks the page to release the locks, since only it holds the track', () => {
    // The mirror of closeCamera: the core can ask, and the page is the only side that can act.
    // Posted rather than awaited, because the burst that held the lock is already over.
    const released: number[] = [];
    const host = createCaptureHost({ onReleaseCameraLocks: () => released.push(1) });
    host.setCameraLocks({ exposure: true, whiteBalance: true, focus: true });

    host.releaseCameraLocks();

    expect(released).toHaveLength(1);
    // Cleared here too, not only when the page gets round to it: the core asked, and a port that
    // kept reporting the lock held would let the next burst arm on a stale confirmation.
    expect(host.cameraLocks().exposure).toBe(false);
  });

  it('carries the lock capabilities the page reported', () => {
    const host = createCaptureHost();
    host.setCamera({
      maxWidth: 1920, maxHeight: 1080, maxBurstFps: 30, supportsTorch: false,
      supportsExposureLock: true, supportsWhiteBalanceLock: false, supportsFocusLock: true,
    });

    const capabilities = host.cameraCapabilities();
    expect(capabilities.supportsExposureLock).toBe(true);
    expect(capabilities.supportsFocusLock).toBe(true);
  });

  it('claims no lock support for a camera it does not have', () => {
    const host = createCaptureHost();
    expect(host.cameraCapabilities().supportsExposureLock).toBe(false);
  });
});
