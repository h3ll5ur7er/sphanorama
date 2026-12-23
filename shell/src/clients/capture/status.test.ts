// What the core and the browser answer, in words that a person can act on.
import { describe, expect, it } from 'vitest';

import type { Result, Status, StatusCode } from '../../../../contracts/ts/contracts';
import {
  CORE_FROM_ANOTHER_UPDATE,
  describeCameraRefusal,
  describeDeleteRefusal,
  describeFailure,
  describeGuidanceFailure,
  describeLocks,
  describeMotionRefusal,
  describeStatus,
  formatCapabilities,
  NO_MOTION_SENSOR,
  panelToggleLabel,
} from './status';

const ok = <T>(value: T): Result<T> => ({ ok: true, value });
const err = <T>(code: StatusCode, component: string, detail = ''): Result<T> => ({
  ok: false,
  status: { code, component, detail },
});

const refusal = (code: StatusCode, detail = 'the raw detail'): Status => ({ code, component: 'X', detail });

describe('describeFailure', () => {
  it('asks for room where there is none, and never for a reload, which loses unsaved photos', () => {
    for (const code of ['StorageQuotaExceeded', 'FrameStoreExhausted'] as const) {
      const message = describeFailure(refusal(code));
      expect(message).toMatch(/free some space/i);
      expect(message).not.toMatch(/reload|raw detail/i);
    }
  });

  it("gives the core's own reason for what no press can mend", () => {
    expect(describeFailure(refusal('Internal', 'boom'))).toBe('Something in the app failed: boom.');
    expect(describeFailure(refusal('Internal', ''))).toBe('Something in the app failed: X (Internal).');
  });

  it('reads the code and not who sent it', () => {
    // A name is not a contract: a component that is renamed would change what the page says.
    for (const code of ['Unsupported', 'FailedPrecondition', 'SensorUnavailable'] as const) {
      expect(describeFailure({ code, component: 'CameraAccess', detail: 'why' })).toBe(
        describeFailure({ code, component: 'PanoramaBuildManager', detail: 'why' }),
      );
    }
  });
});

describe('describeCameraRefusal', () => {
  it('says what to do about each refusal a person can mend', () => {
    expect(describeCameraRefusal(refusal('SensorPermissionDenied'))).toMatch(
      /permission.*settings.*try again/i,
    );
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
    expect(describeDeleteRefusal(refusal('Internal'))).toBe(
      `That capture was not deleted. ${describeFailure(refusal('Internal'))}`,
    );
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
    // Nothing is wrong with the device, whose sensors are not even consulted.
    expect(CORE_FROM_ANOTHER_UPDATE).toMatch(/update/i);
    expect(CORE_FROM_ANOTHER_UPDATE).toMatch(/wait|moment/i);
    expect(CORE_FROM_ANOTHER_UPDATE).toMatch(/reload/i);
    expect(CORE_FROM_ANOTHER_UPDATE).not.toMatch(/device|sensor|permission/i);
  });
});

describe('formatCapabilities', () => {
  it('says plainly when the core is running single-threaded', () => {
    const text = formatCapabilities(
      {
        simd: true,
        threads: false,
        sharedMemory: false,
        hardwareConcurrency: 0,
        photoBytesPerMegapixel: 0,
      },
      true,
      true,
    );
    expect(text).toMatch(/single-threaded/i);
  });

  it('reports the thread count when there is one', () => {
    const text = formatCapabilities(
      {
        simd: true,
        threads: true,
        sharedMemory: true,
        hardwareConcurrency: 8,
        photoBytesPerMegapixel: 0,
      },
      true,
      true,
    );
    expect(text).toMatch(/8/);
  });

  it('calls out missing SIMD, which is a build mistake rather than a device limit', () => {
    const text = formatCapabilities(
      {
        simd: false,
        threads: false,
        sharedMemory: false,
        hardwareConcurrency: 0,
        photoBytesPerMegapixel: 0,
      },
      true,
      true,
    );
    expect(text).toMatch(/no simd/i);
  });

  it('says for the life of the page that nothing is being saved, and stays quiet otherwise', () => {
    // A store that would not load leaves the app running from memory (ADR 0078). The line at the top says
    // so once, and a capture writes over it. This one it does not.
    const caps = {
      simd: true,
      threads: false,
      sharedMemory: false,
      hardwareConcurrency: 0,
      photoBytesPerMegapixel: 0,
    };
    expect(formatCapabilities(caps, true, false)).toMatch(/not saving/i);
    expect(formatCapabilities(caps, true, true)).not.toMatch(/sav/i);
  });

  it('says when there is nowhere to spill, and stays quiet when there is', () => {
    // Without files for its photos a capture ends at what fits in memory (ADR 0020). This is on the screen
    // before that happens, and in a report of it.
    const capabilities = {
      simd: true,
      threads: false,
      sharedMemory: false,
      hardwareConcurrency: 0,
      photoBytesPerMegapixel: 0,
    };
    expect(formatCapabilities(capabilities, false, true)).toMatch(/no spill/i);
    expect(formatCapabilities(capabilities, true, true)).not.toMatch(/spill/i);
  });
});

describe('what the camera let the burst lock', () => {
  const none = { exposure: false, whiteBalance: false, focus: false };
  const all = { exposure: true, whiteBalance: true, focus: true };
  // What `getCapabilities` said. What the track then did is another question.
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
    // With nothing locked, the camera goes on focusing and metering during a burst, and its photos differ
    // by more than the scene does.
    expect(
      describeLocks(none, ok(none), {
        exposure: ['continuous'],
        whiteBalance: ['continuous'],
        focus: ['continuous'],
      }),
    ).toMatch(/no manual modes/i);
  });

  it('separates a lock that was refused from one that was never asked for', () => {
    // A lock that was refused and one that was never asked for are different faults (ADR 0022).
    const asked = { exposure: true, whiteBalance: false, focus: true };
    const got = { exposure: true, whiteBalance: false, focus: false };

    const line = describeLocks(asked, ok(got), listed);
    expect(line).toContain('exposure');
    expect(line).toMatch(/focus refused/i);
    expect(line).not.toMatch(/white balance refused/i);
  });

  it('names what the camera does offer when it refuses a lock', () => {
    // A camera that lists a manual mode and does not take it contradicts itself (ADR 0022).
    const line = describeLocks({ exposure: true, whiteBalance: false, focus: false }, ok(none), {
      ...unlisted,
      exposure: ['continuous', 'manual'],
    });

    expect(line).toMatch(/exposure refused/i);
    expect(line).toContain('continuous, manual');
  });

  it('says a camera that lists only continuous has nothing to give', () => {
    // Nothing was withheld: there is no lock here.
    const line = describeLocks({ exposure: true, whiteBalance: false, focus: false }, ok(none), {
      ...unlisted,
      exposure: ['continuous'],
    });

    expect(line).toMatch(/exposure refused/i);
    expect(line).toContain('continuous');
    expect(line).not.toContain('manual');
  });

  it('does not pass off a browser that said nothing as a camera that offers nothing', () => {
    // A browser that said nothing of the three. The keys are optional: Chromium's fake camera leaves out
    // `whiteBalanceMode`. "Offers continuous" would be made up.
    const line = describeLocks({ exposure: true, whiteBalance: false, focus: false }, ok(none), unlisted);

    expect(line).toMatch(/exposure refused/i);
    expect(line).toMatch(/not reported/i);
    expect(line).not.toContain('continuous');
  });

  it('leaves a lock that is holding to speak for itself', () => {
    // The row is read at a glance between cells.
    const line = describeLocks(all, ok({ exposure: true, whiteBalance: true, focus: false }), listed);

    expect(line).toContain('exposure · white balance');
    expect(line).toMatch(/focus refused \(/);
    expect(line.match(/\(/g)).toHaveLength(1);
  });

  it('will not claim a camera has no manual modes when nothing was reported', () => {
    // "This camera offers no manual modes" would be concluded from silence.
    const line = describeLocks(none, ok(none), unlisted);

    expect(line).not.toMatch(/offers no manual modes/i);
    expect(line).toMatch(/not report/i);
  });

  it('reports per control when the browser answered for some of them', () => {
    // A browser can answer for one control and not for another.
    const line = describeLocks(none, ok(none), {
      exposure: ['continuous'],
      whiteBalance: null,
      focus: ['continuous'],
    });

    expect(line).toContain('exposure offers continuous');
    expect(line).toMatch(/white balance not reported/i);
  });

  it('says when the camera took a lock nothing asked it for', () => {
    // `advanced` constraints are best effort, and a camera can settle on manual by itself. The line says
    // what holds, and not what was asked for.
    expect(describeLocks(none, ok({ exposure: true, whiteBalance: false, focus: false }), listed)).toContain(
      'exposure',
    );
  });

  it('does not blame the locks when asking about them is what failed', () => {
    // `setLocks` fails where there is no camera to ask. Shown as three locks that are off, it would say
    // that this camera has none to give.
    const line = describeLocks(all, err('CameraUnavailable', 'CameraAccess', 'no camera open'), unlisted);

    expect(line).not.toMatch(/no manual modes/i);
    expect(line).not.toMatch(/refused/i);
    expect(line).toContain('no camera open');
  });

  it('falls back to the code when the failure carried no words', () => {
    // A status can come without a detail, and an empty tail would read as nothing to say.
    expect(describeLocks(all, err('CameraUnavailable', 'CameraAccess'), unlisted)).toContain(
      'CameraUnavailable',
    );
  });
});

describe('a tick that failed', () => {
  const failed = (code: Status['code'], detail = 'the raw detail'): Status => ({
    code,
    component: 'X',
    detail,
  });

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
    expect(describeStatus(failed('FrameStoreExhausted', 'the spill sink last refused a frame'))).toBe(
      'FrameStoreExhausted — the spill sink last refused a frame',
    );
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
