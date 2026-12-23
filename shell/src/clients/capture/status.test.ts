// The capture client presents; it does not decide. These tests pin the one judgement it is
// allowed to make — turning a Result into words a person can act on — because "something went
// wrong" is the difference between a user fixing their permissions and closing the tab.
import { describe, expect, it } from 'vitest';

import type { Result, Status, StatusCode } from '../../../../contracts/ts/contracts';
import {
  CORE_FROM_ANOTHER_UPDATE, describeCameraRefusal, describeDeleteRefusal, describeFailure,
  describeGuidanceFailure, describeLocks, describeMotionRefusal, describeStatus, formatCapabilities, NO_MOTION_SENSOR,
  panelToggleLabel,
} from './status';

const ok = <T>(value: T): Result<T> => ({ ok: true, value });
const err = <T>(code: StatusCode, component: string, detail = ''): Result<T> =>
  ({ ok: false, status: { code, component, detail } });

const refusal = (code: StatusCode, detail = 'the raw detail'): Status =>
  ({ code, component: 'X', detail });

describe('describeFailure', () => {
  it('asks for room where there is none, and never for a reload, which loses unsaved photos', () => {
    for (const code of ['StorageQuotaExceeded', 'FrameStoreExhausted'] as const) {
      const message = describeFailure(refusal(code));
      expect(message).toMatch(/free some space/i);
      expect(message).not.toMatch(/reload|raw detail/i);
    }
  });

  it('gives the core\'s own reason for what no press can mend', () => {
    expect(describeFailure(refusal('Internal', 'boom'))).toBe('Something in the app failed: boom.');
    expect(describeFailure(refusal('Internal', ''))).toBe('Something in the app failed: X (Internal).');
  });

  it('reads the code and not who sent it', () => {
    // A name is not a contract: a component that is renamed would change what the page says.
    for (const code of ['Unsupported', 'FailedPrecondition', 'SensorUnavailable'] as const) {
      expect(describeFailure({ code, component: 'CameraAccess', detail: 'why' }))
        .toBe(describeFailure({ code, component: 'PanoramaBuildManager', detail: 'why' }));
    }
  });
});

describe('describeCameraRefusal', () => {
  it('says what to do about each refusal a person can mend', () => {
    expect(describeCameraRefusal(refusal('SensorPermissionDenied')))
      .toMatch(/permission.*settings.*try again/i);
    expect(describeCameraRefusal(refusal('CameraUnavailable'))).toMatch(/no camera facing that way/i);
    expect(describeCameraRefusal(refusal('CameraUnavailable'))).not.toMatch(/another/i);
    expect(describeCameraRefusal(refusal('Busy'))).toMatch(/is using the camera.*try again/i);
    expect(describeCameraRefusal(refusal('Unsupported'))).toMatch(/https/i);
    expect(describeCameraRefusal(refusal('Internal'))).toBe(describeFailure(refusal('Internal')));
  });
});

describe('describeDeleteRefusal', () => {
  it('says that the capture is still there, and which tab to close where that is why', () => {
    expect(describeDeleteRefusal(refusal('Busy'))).toMatch(/not deleted.*another tab.*try again/i);
    expect(describeDeleteRefusal(refusal('Internal')))
      .toBe(`That capture was not deleted. ${describeFailure(refusal('Internal'))}`);
  });
});

describe('describeMotionRefusal', () => {
  it('tells a sensor that was refused from one that is slow and from none at all', () => {
    const declined = describeMotionRefusal(refusal('SensorPermissionDenied'));
    expect(declined).toMatch(/declined.*this site's settings.*reload/i);
    expect(declined).not.toMatch(/try again|none/i);
    expect(describeMotionRefusal(refusal('SensorUnavailable'))).toMatch(/answered.*try again/i);
    expect(describeMotionRefusal(refusal('Internal'))).toBe(describeFailure(refusal('Internal')));
    expect(NO_MOTION_SENSOR).not.toMatch(/declined|try again/i);
  });
});

describe('a page and a core from different updates', () => {
  it('blames the update rather than the device, and says to wait before reloading', () => {
    // Nothing is wrong with the device, whose sensors are not even consulted; what is wrong is
    // that the update is half-arrived (ADR 0074). Waiting matters: a reload before the new worker
    // has cached the core can pair the two again.
    expect(CORE_FROM_ANOTHER_UPDATE).toMatch(/update/i);
    expect(CORE_FROM_ANOTHER_UPDATE).toMatch(/wait|moment/i);
    expect(CORE_FROM_ANOTHER_UPDATE).toMatch(/reload/i);
    expect(CORE_FROM_ANOTHER_UPDATE).not.toMatch(/device|sensor|permission/i);
  });
});

describe('formatCapabilities', () => {
  it('says plainly when the core is running single-threaded', () => {
    const text = formatCapabilities({
      simd: true, threads: false, sharedMemory: false, hardwareConcurrency: 0, photoBytesPerMegapixel: 0,
    }, true, true);
    expect(text).toMatch(/single-threaded/i);
  });

  it('reports the thread count when there is one', () => {
    const text = formatCapabilities({
      simd: true, threads: true, sharedMemory: true, hardwareConcurrency: 8, photoBytesPerMegapixel: 0,
    }, true, true);
    expect(text).toMatch(/8/);
  });

  it('calls out missing SIMD, which is a build mistake rather than a device limit', () => {
    const text = formatCapabilities({
      simd: false, threads: false, sharedMemory: false, hardwareConcurrency: 0, photoBytesPerMegapixel: 0,
    }, true, true);
    expect(text).toMatch(/no simd/i);
  });

  it('says for the life of the page that nothing is being saved, and stays quiet otherwise', () => {
    // A store that would not load keeps the app running from memory (ADR 0078). The stage line says
    // so once, and the next stage write replaces it, so a capture started anyway would run to the
    // end looking kept. This line is not rewritten during a capture.
    const caps = {
      simd: true, threads: false, sharedMemory: false, hardwareConcurrency: 0, photoBytesPerMegapixel: 0,
    };
    expect(formatCapabilities(caps, true, false)).toMatch(/not saving/i);
    expect(formatCapabilities(caps, true, true)).not.toMatch(/sav/i);
  });

  it('says when there is nowhere to spill, and stays quiet when there is', () => {
    // A capture with no spill tier is capped at what fits in RAM (ADR 0020). It will look like an
    // arbitrary refusal partway through a sphere unless the reason is on screen before it
    // happens — and it is a fact about the browser, so a bug report can carry it.
    const capabilities = {
      simd: true, threads: false, sharedMemory: false, hardwareConcurrency: 0, photoBytesPerMegapixel: 0,
    };
    expect(formatCapabilities(capabilities, false, true)).toMatch(/no spill/i);
    expect(formatCapabilities(capabilities, true, true)).not.toMatch(/spill/i);
  });
});

describe('what the camera let the burst lock', () => {
  const none = { exposure: false, whiteBalance: false, focus: false };
  const all = { exposure: true, whiteBalance: true, focus: true };
  // What `getCapabilities` said, which is a separate question from what the track then did.
  const listed = {
    exposure: ['continuous', 'manual'],
    whiteBalance: ['continuous', 'manual'],
    focus: ['continuous', 'manual'],
  };
  const unlisted = { exposure: null, whiteBalance: null, focus: null };

  it('names the locks that are actually holding', () => {
    expect(describeLocks(all, ok(all), listed)).toBe('exposure · white balance · focus');
  });

  it('says outright when the camera offers no manual modes at all', () => {
    // The reading this line exists for. With nothing locked, exposure and focus are the camera's
    // to move for the whole ~320 ms a burst spans — so a burst's frames can differ by more than
    // the scene does, and the sharpness spread across a cell is the camera hunting rather than
    // anything selection did. Without it that spread is unattributable.
    expect(describeLocks(none, ok(none), {
      exposure: ['continuous'], whiteBalance: ['continuous'], focus: ['continuous'],
    })).toMatch(/no manual modes/i);
  });

  it('separates a lock that was refused from one that was never asked for', () => {
    // Different faults. A refused lock is a camera that advertised a manual mode and then did not
    // take it, which is the case ADR 0022's read-back exists for; one never asked for is a camera
    // that said up front it could not. Reporting both as "no focus lock" would hide the first.
    const asked = { exposure: true, whiteBalance: false, focus: true };
    const got = { exposure: true, whiteBalance: false, focus: false };

    const line = describeLocks(asked, ok(got), listed);
    expect(line).toContain('exposure');
    expect(line).toMatch(/focus refused/i);
    expect(line).not.toMatch(/white balance refused/i);
  });

  it('names what the camera does offer when it refuses a lock', () => {
    // Two rounds of guessing at one Pixel got us `exposure refused` and no way to tell whether
    // the camera had a manual mode it would not take, or none to take. It listed one: this is
    // the camera contradicting itself, which is the case ADR 0022's read-back exists for.
    const line = describeLocks({ exposure: true, whiteBalance: false, focus: false },
      ok(none), { ...unlisted, exposure: ['continuous', 'manual'] });

    expect(line).toMatch(/exposure refused/i);
    expect(line).toContain('continuous, manual');
  });

  it('says a camera that lists only continuous has nothing to give', () => {
    // The other reading of the same refusal, and the one that ends the search: nothing was
    // withheld, there is no lock here to be had.
    const line = describeLocks({ exposure: true, whiteBalance: false, focus: false },
      ok(none), { ...unlisted, exposure: ['continuous'] });

    expect(line).toMatch(/exposure refused/i);
    expect(line).toContain('continuous');
    expect(line).not.toContain('manual');
  });

  it('does not pass off a browser that said nothing as a camera that offers nothing', () => {
    // A browser that answered for none of the three. Real: these keys are optional and browsers
    // fill the dictionary in as they like — Chromium's own fake device omits `whiteBalanceMode`
    // while listing the other two, so a browser omitting all three is the same behaviour further
    // along. Which browsers do that is not something this repo has measured, and the row does not
    // need to know: what matters is that rendering silence as "offers continuous" would be
    // inventing the evidence, which is the guess this whole change removes.
    const line = describeLocks({ exposure: true, whiteBalance: false, focus: false },
      ok(none), unlisted);

    expect(line).toMatch(/exposure refused/i);
    expect(line).toMatch(/not reported/i);
    expect(line).not.toContain('continuous');
  });

  it('leaves a lock that is holding to speak for itself', () => {
    // The row is read at a glance between cells. What a held lock could have been is not a
    // question anybody has while it holds.
    const line = describeLocks(all, ok({ exposure: true, whiteBalance: true, focus: false }),
      listed);

    expect(line).toContain('exposure · white balance');
    expect(line).toMatch(/focus refused \(/);
    expect(line.match(/\(/g)).toHaveLength(1);
  });

  it('will not claim a camera has no manual modes when nothing was reported', () => {
    // The same collapse one line down. With every lock absent and no lists to read, "this camera
    // offers no manual modes" is a conclusion drawn from silence — and it is the sentence that
    // sends the next reader off to bracket for a camera nobody ever asked.
    const line = describeLocks(none, ok(none), unlisted);

    expect(line).not.toMatch(/offers no manual modes/i);
    expect(line).toMatch(/not report/i);
  });

  it('reports per control when the browser answered for some of them', () => {
    // A browser that fills in one key and not another. Neither blanket sentence is true, so the
    // row says which is which rather than picking whichever is closer.
    const line = describeLocks(none, ok(none),
      { exposure: ['continuous'], whiteBalance: null, focus: ['continuous'] });

    expect(line).toContain('exposure offers continuous');
    expect(line).toMatch(/white balance not reported/i);
  });

  it('says when the camera took a lock nothing asked it for', () => {
    // Not hypothetical: `advanced` constraints are best-effort, and a camera is free to settle on
    // manual for its own reasons. The burst is told what actually holds, so the line has to be
    // the same truth and not a copy of the request.
    expect(describeLocks(none, ok({ exposure: true, whiteBalance: false, focus: false }), listed))
      .toContain('exposure');
  });

  it('does not blame the locks when asking about them is what failed', () => {
    // `setLocks` fails outright when there is no camera to ask — a track pulled away mid-gesture,
    // a stream that ended. Rendering that as all-false makes this row say the camera has no
    // manual modes, which is the one sentence it exists to make trustworthy: it is the reading
    // that sends the next person after bracketing in Phase 2, for a camera that was never asked.
    const line = describeLocks(all, err('CameraUnavailable', 'CameraAccess', 'no camera open'),
      unlisted);

    expect(line).not.toMatch(/no manual modes/i);
    expect(line).not.toMatch(/refused/i);
    expect(line).toContain('no camera open');
  });

  it('falls back to the code when the failure carried no words', () => {
    // Every status has a code; detail is optional and empty for anything that failed without a
    // sentence to offer. An empty tail would read as the row having nothing to say.
    expect(describeLocks(all, err('CameraUnavailable', 'CameraAccess'), unlisted))
      .toContain('CameraUnavailable');
  });
});

describe('a tick that failed', () => {
  const failed = (code: Status['code'], detail = 'the raw detail'): Status =>
    ({ code, component: 'X', detail });

  it('says beside the circle what to do, in words', () => {
    expect(describeGuidanceFailure(failed('CameraUnavailable'))).toMatch(/camera.*try again/i);
    expect(describeGuidanceFailure(failed('FrameStoreExhausted'))).toMatch(/close other tabs/i);
    expect(describeGuidanceFailure(failed('StorageQuotaExceeded'))).toMatch(/free some space/i);
    for (const code of ['CameraUnavailable', 'FrameStoreExhausted', 'Internal'] as const) {
      expect(describeGuidanceFailure(failed(code))).not.toMatch(/raw detail|[a-z][A-Z]/);
    }
  });

  it('keeps the code and the reason for Diagnostics', () => {
    // The store says in the reason which of two opposite problems it was: a sphere too large for
    // the device, or a disk that would not take a frame.
    expect(describeStatus(failed('FrameStoreExhausted', 'the spill sink last refused a frame')))
      .toBe('FrameStoreExhausted — the spill sink last refused a frame');
    expect(describeStatus(failed('Internal', ''))).toBe('Internal');
  });
});

describe('panelToggleLabel', () => {
  it('names the press it offers, and says that nothing is being saved, folded or not', () => {
    // The capabilities row says it too, inside a part of the panel that is closed until it is asked
    // for. This is the one control on screen all the time (ADR 0078).
    expect(panelToggleLabel(true, true)).toBe('hide');
    expect(panelToggleLabel(true, false)).toBe('hide · not saving');
    expect(panelToggleLabel(false, true)).toBe('details');
    expect(panelToggleLabel(false, false)).toBe('details · not saving');
  });
});
