import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';
import type {
  CapturePlan, CapturePlanSpec, ProjectId, Result, SessionId,
} from '../../../../contracts/ts/contracts';
import { createCameraHold } from './camera-hold';
import { fakeDevice, held, ok, planOf, refused, settle } from './fakes';
import { createSession } from './session';

const STORED = 5 as ProjectId;
const MADE = 9 as ProjectId;
const PLAN = planOf(1, 2, 3);
const ALL_ON = { camera: true, sensor: true, loop: true };
const ALL_OFF = { camera: false, sensor: false, loop: false };
const QUESTION = { text: 'This erases the last one.', go: 'Erase and start new', stay: 'Keep it' };

function rig() {
  document.body.innerHTML = `
    <p id="stage"></p><p id="motion"></p>
    <div id="offers"><button id="resume" hidden>Resume</button>
      <button id="start" disabled>Start</button></div>
    <div id="ask" hidden><p id="text"></p><button id="stay"></button><button id="go"></button></div>`;
  const el = <T extends HTMLElement = HTMLElement>(id: string) =>
    document.getElementById(id) as T;
  const ui = {
    stage: el('stage'), motion: el('motion'), offers: el('offers'),
    start: el<HTMLButtonElement>('start'), resume: el<HTMLButtonElement>('resume'),
    ask: el('ask'), askText: el('text'),
    askGo: el<HTMLButtonElement>('go'), askStay: el<HTMLButtonElement>('stay'),
  };
  /** What was asked of the browser and the core, in order. */
  const did: string[] = [];
  const camera = fakeDevice();
  const open = camera.device.open;
  camera.device.open = () => { did.push('camera'); return open(); };
  const hold = createCameraHold(camera.device,
    { setCamera: () => {}, refreshCamera: () => {}, setLocks: () => {} },
    { show: () => {}, state: () => {}, locks: () => {} });
  const world = {
    saving: true,
    photosKept: true,
    sensor: 'GyroAccel',
    startMotion: async (): Promise<Result<void>> => ok(undefined),
    stopMotion: () => {},
    create: async (): Promise<Result<ProjectId>> => ok(MADE),
    begin: async (_project: ProjectId, _spec: CapturePlanSpec): Promise<Result<SessionId>> =>
      ok(1 as SessionId),
    resume: async (_project: ProjectId): Promise<Result<SessionId>> => ok(1 as SessionId),
    delete: async (_project: ProjectId): Promise<Result<void>> => ok(undefined),
    plan: async (): Promise<Result<CapturePlan>> => ok(PLAN),
  };
  const seen = {
    toldMotion: '', began: [] as ProjectId[],
    /** Whether the panel is open. */
    panel: true,
    /** Whether the sensor is on. */
    sensing: false,
    /** What the loop was told, in order, and whether it runs. */
    loop: [] as string[],
    running: false,
    plans: [] as CapturePlan[],
  };
  const session = createSession({
    core: {
      createProject: () => { did.push('create'); return world.create(); },
      begin: (project, spec) => { did.push('begin'); return world.begin(project, spec); },
      resume: (project) => { did.push('resume'); return world.resume(project); },
      deleteProject: (project) => { did.push(`delete ${project}`); return world.delete(project); },
      getPlan: () => world.plan(),
    },
    motion: {
      capabilities: async () => ok(world.sensor),
      start: async () => {
        did.push('motion');
        const started = await world.startMotion();
        seen.sensing = started.ok;
        return started;
      },
      stop: async () => { seen.sensing = false; world.stopMotion(); return ok(undefined); },
    },
    tellMotion: (capability) => { seen.toldMotion = capability; },
    showSensor: (capability) => { ui.motion.textContent = capability; },
    camera: hold,
    loop: {
      start: (plan) => { seen.plans.push(plan); seen.running = true; },
      goOn: () => { seen.loop.push('go on'); seen.running = true; },
      stop: () => { seen.running = false; },
      replan: (plan) => { seen.plans.push(plan); },
    },
    saving: () => world.saving,
    photosKept: () => world.photosKept,
    began: (project) => { seen.began.push(project); },
    openPanel: (open) => { seen.panel = open; },
    ui,
  });
  /** What a person could press now, by name. */
  const offered = () => [ui.resume, ui.start]
    .filter((button) => !ui.offers.hidden && !button.hidden && !button.disabled)
    .map((button) => button.textContent);
  const press = async (button: HTMLButtonElement) => { button.click(); await settle(); };
  return {
    ...camera, hold, world, seen, did, session, ui, offered, press,
    stage: () => ui.stage.textContent,
    /** What is switched on: a phone left with any of these on goes flat in a pocket. */
    on: () => ({ camera: hold.held(), sensor: seen.sensing, loop: seen.running }),
  };
}

let r: ReturnType<typeof rig>;
beforeEach(() => { r = rig(); });

describe('starting a capture', () => {
  it('can be pressed only once there is something to answer the press', () => {
    expect(r.offered()).toEqual([]);
    r.session.offer({ resume: null, question: null });
    expect(r.offered()).toEqual(['Start']);
  });

  it('plans from the camera, folds the panel and starts the loop', async () => {
    let asked: CapturePlanSpec | null = null;
    r.world.begin = async (_project, spec) => { asked = spec; return ok(1 as SessionId); };
    r.session.offer({ resume: null, question: null });
    await r.press(r.ui.start);
    expect(r.stage()).toBe('capturing — 3 cells planned');
    expect(asked).toMatchObject({ horizontalFovDeg: 0, verticalFovDeg: 0 });
    expect(r.seen).toMatchObject({ panel: false, began: [MADE], plans: [PLAN] });
    expect(r.on()).toEqual(ALL_ON);
    expect(r.offered()).toEqual([]);
  });

  it('asks for the sensor before the camera, inside the press', () => {
    // A browser that asks about motion does so only during a press, which the first wait ends.
    r.session.offer({ resume: null, question: null });
    r.ui.start.click();
    expect(r.did).toEqual(['motion']);
  });

  it('starts once, however often the button is pressed', async () => {
    const answer = held<Result<SessionId>>();
    r.world.begin = () => answer.answer;
    r.session.offer({ resume: STORED, question: null });
    r.ui.start.click();
    r.ui.start.click();
    r.ui.resume.click();
    await settle();
    answer.give(ok(1 as SessionId));
    await settle();
    expect(r.seen.plans).toHaveLength(1);
    expect(r.did.filter((what) => what !== 'motion')).toEqual(['camera', 'create', 'begin']);
  });

  it('starts one thing at a time, where two are on offer', async () => {
    r.world.resume = async () => refused('FailedPrecondition', 'the store would not take it back');
    r.session.offer({ resume: STORED, question: null });
    await r.press(r.ui.resume);
    const answer = held<Result<SessionId>>();
    r.world.begin = () => answer.answer;
    r.ui.start.click();
    r.ui.resume.click();
    await settle();
    answer.give(ok(1 as SessionId));
    await settle();
    expect(r.seen.began).toEqual([MADE]);
    expect(r.did.filter((what) => what === 'resume')).toHaveLength(1);
  });
});

describe('a start that comes to nothing', () => {
  it('does not ask for the camera on a device with no sensor, and leaves nothing to press',
     async () => {
    // It could not capture, so nobody has to answer a prompt on the way to being told (ADR 0044).
    r.world.sensor = 'None';
    r.session.offer({ resume: STORED, question: null });
    await r.press(r.ui.resume);
    expect(r.did).toEqual(['motion']);
    expect(r.stage()).toMatch(/needs motion sensors/i);
    expect(r.ui.motion.textContent).toMatch(/no motion sensors on this device/);
    expect(r.offered()).toEqual([]);
  });

  it('says why the sensor did not start, and has made and asked for nothing', async () => {
    r.world.startMotion = async () => refused('SensorUnavailable', 'the motion sensor sent no reading');
    r.session.offer({ resume: null, question: null });
    await r.press(r.ui.start);
    expect(r.ui.motion.textContent).toBe('unavailable · the motion sensor sent no reading');
    expect(r.stage()).toMatch(/motion sensor has answered/i);
    expect(r.did).toEqual(['motion']);
    expect(r.on()).toEqual(ALL_OFF);
  });

  it('can be tried again on a phone whose sensor was slow to wake up', async () => {
    r.world.startMotion = async () => refused('SensorUnavailable', 'the motion sensor sent no reading');
    r.session.offer({ resume: STORED, question: null });
    await r.press(r.ui.resume);
    expect(r.offered()).toEqual(['Try again', 'Start']);
    r.world.startMotion = async () => ok(undefined);
    await r.press(r.ui.resume);
    expect(r.stage()).toMatch(/^resumed/);
  });

  it('leaves nothing to press where the motion permission was declined', async () => {
    // Safari does not ask twice, so a second press would be refused without a word.
    r.world.startMotion = async () => refused('SensorPermissionDenied', 'permission denied');
    r.session.offer({ resume: null, question: null });
    await r.press(r.ui.start);
    expect(r.stage()).toMatch(/permission to use them was declined/);
    expect(r.offered()).toEqual([]);
  });

  it('switches everything off when the core says that this device cannot capture', async () => {
    r.world.begin = async () => refused('SensorUnavailable');
    r.session.offer({ resume: STORED, question: null });
    await r.press(r.ui.start);
    expect(r.offered()).toEqual([]);
    expect(r.on()).toEqual(ALL_OFF);

    r.world.resume = async () => refused('SensorUnavailable');
    r.session.offer({ resume: STORED, question: null });
    await r.press(r.ui.resume);
    expect(r.offered()).toEqual([]);
    expect(r.on()).toEqual(ALL_OFF);
  });

  it('switches everything off when the plan cannot be read', async () => {
    r.world.plan = async () => refused('Internal', 'no plan.');
    r.session.offer({ resume: null, question: null });
    await r.press(r.ui.start);
    expect(r.stage()).toMatch(/no plan\. Reload to start again\.$/);
    expect(r.offered()).toEqual([]);
    expect(r.on()).toEqual(ALL_OFF);
  });

  it('can be tried again after the project could not be made', async () => {
    r.world.create = async () => refused('Internal', 'the store did not answer');
    r.session.offer({ resume: null, question: null });
    await r.press(r.ui.start);
    expect(r.stage()).toMatch(/the store did not answer/);
    expect(r.offered()).toEqual(['Try again']);
    r.world.create = async () => ok(MADE);
    await r.press(r.ui.start);
    expect(r.stage()).toMatch(/^capturing/);
  });

  it('leaves no empty project behind when the core does not begin on it', async () => {
    const worlds = [async () => refused<SessionId>('Internal', 'no room'),
                    async () => { throw new Error('no answer'); }];
    for (const begin of worlds) {
      r.world.begin = begin;
      r.world.delete = async () => { throw new Error('no answer'); };
      r.session.offer({ resume: null, question: null });
      r.did.length = 0;
      await r.press(r.ui.start);
      expect(r.did.slice(-2)).toEqual(['begin', `delete ${MADE}`]);
      expect(r.stage()).toMatch(/no room|no answer/);
      expect(r.offered()).toEqual(['Try again']);
    }
  });

  it('can be tried again after the camera was refused', async () => {
    const open = r.device.open;
    r.device.open = async () => refused('SensorPermissionDenied');
    r.session.offer({ resume: STORED, question: null });
    await r.press(r.ui.resume);
    expect(r.stage()).toMatch(/camera permission was declined/i);
    expect(r.offered()).toEqual(['Try again', 'Start']);
    expect(r.on()).toEqual(ALL_OFF);
    r.device.open = open;
    await r.press(r.ui.resume);
    expect(r.stage()).toBe('resumed — 3 cells planned');
  });

  it('can be tried again after the camera went before the session began', async () => {
    const open = r.device.open;
    r.device.open = async () => { const opened = await open(); r.track().lose(); return opened; };
    r.session.offer({ resume: null, question: null });
    await r.press(r.ui.start);
    expect(r.stage()).toMatch(/taken away/);
    expect(r.did).not.toContain('create');
    expect(r.offered()).toEqual(['Try again']);
    expect(r.on()).toEqual(ALL_OFF);
  });

  it('still asks what trying again would cost', async () => {
    r.device.open = async () => refused('CameraUnavailable');
    r.session.offer({ resume: null, question: null });
    await r.press(r.ui.start);
    r.world.saving = false;
    await r.press(r.ui.start);
    expect(r.ui.askText.textContent).toMatch(/will be lost/);
  });

  it('can be tried again after the core did not answer', async () => {
    r.world.resume = async () => { throw new Error('no memory'); };
    r.session.offer({ resume: STORED, question: null });
    await r.press(r.ui.resume);
    expect(r.stage()).toBe('could not start: no memory');
    expect(r.offered()).toEqual(['Try again', 'Start']);
    r.world.resume = async () => ok(1 as SessionId);
    await r.press(r.ui.resume);
    expect(r.stage()).toMatch(/^resumed/);
  });
});

describe('picking a capture back up', () => {
  it('is offered beside a new one, and takes the stored project', async () => {
    let asked: ProjectId | null = null;
    r.world.resume = async (project) => { asked = project; return ok(1 as SessionId); };
    r.session.offer({ resume: STORED, question: QUESTION });
    expect(r.offered()).toEqual(['Resume', 'Start']);
    await r.press(r.ui.resume);
    expect(asked).toBe(STORED);
    expect(r.stage()).toBe('resumed — 3 cells planned');
    expect(r.seen.began).toEqual([STORED]);
    expect(r.offered()).toEqual([]);
  });

  it('stays on offer after a refusal another press could clear, on the camera already open',
     async () => {
    r.world.resume = async () => refused('Internal', 'the store would not take it back');
    r.session.offer({ resume: STORED, question: null });
    await r.press(r.ui.resume);
    expect(r.stage()).toMatch(/would not take it back.*try again/);
    expect(r.offered()).toEqual(['Try again', 'Start']);
    await r.press(r.ui.resume);
    // The press that granted the camera is spent, so it is not asked for again.
    expect(r.did).toEqual(['motion', 'camera', 'resume', 'resume']);
    await r.press(r.ui.start);
    expect(r.stage()).toMatch(/^capturing/);
    expect(r.offered()).toEqual([]);
  });

  it('is withdrawn when this build cannot read it, and a new one is offered', async () => {
    r.world.resume = async () => refused('Unsupported', 'a document this build cannot read');
    r.session.offer({ resume: STORED, question: QUESTION });
    await r.press(r.ui.resume);
    expect(r.offered()).toEqual(['Start']);
    // The stored one is still kept, so a new one still costs it.
    await r.press(r.ui.start);
    expect(r.ui.askText.textContent).toBe(QUESTION.text);
  });
});

describe('the question before a new capture', () => {
  beforeEach(() => { vi.useFakeTimers(); });
  afterEach(() => { vi.useRealTimers(); });

  it('takes the place of the buttons, and asks nothing of the camera', async () => {
    r.session.offer({ resume: STORED, question: QUESTION });
    await r.press(r.ui.start);
    expect(r.ui.ask.hidden).toBe(false);
    expect(r.ui.askText.textContent).toBe(QUESTION.text);
    expect(document.activeElement).toBe(r.ui.askStay);
    expect(r.offered()).toEqual([]);
    expect(r.did).toEqual([]);
  });

  it('goes back to where it was asked from', async () => {
    r.session.offer({ resume: STORED, question: QUESTION });
    await r.press(r.ui.start);
    await r.press(r.ui.askStay);
    expect(r.ui.ask.hidden).toBe(true);
    expect(r.offered()).toEqual(['Resume', 'Start']);
    expect(document.activeElement).toBe(r.ui.start);
  });

  it('starts inside the press that answers it', async () => {
    r.session.offer({ resume: STORED, question: QUESTION });
    await r.press(r.ui.start);
    await vi.advanceTimersByTimeAsync(600);
    r.ui.askGo.click();
    expect(r.did).toEqual(['motion']);
    await settle();
    expect(r.stage()).toMatch(/^capturing/);
  });

  it('cannot be answered by the second tap of a double one', async () => {
    r.session.offer({ resume: STORED, question: QUESTION });
    await r.press(r.ui.start);
    await r.press(r.ui.askGo);
    expect(r.did).toEqual([]);
  });

  it('waits its own time, however soon after the last one it comes', async () => {
    r.session.offer({ resume: STORED, question: QUESTION });
    await r.press(r.ui.start);
    await vi.advanceTimersByTimeAsync(450);
    await r.press(r.ui.askStay);
    await r.press(r.ui.start);
    await vi.advanceTimersByTimeAsync(300);
    expect(r.ui.askGo.disabled).toBe(true);
    await vi.advanceTimersByTimeAsync(400);
    expect(r.ui.askGo.disabled).toBe(false);
  });

  it('is asked where nothing is being saved, even if nothing would be lost by starting', async () => {
    r.session.offer({ resume: null, question: null });
    r.world.saving = false;
    await r.press(r.ui.start);
    expect(r.ui.askText.textContent).toMatch(/will be lost/);
  });
});

describe('a capture that stops', () => {
  beforeEach(async () => {
    r.session.offer({ resume: STORED, question: QUESTION });
    await r.press(r.ui.resume);
    r.did.length = 0;
  });

  it('is switched off when the sphere is complete, and leads to the preview', () => {
    r.session.ended('done');
    expect(r.on()).toEqual(ALL_OFF);
    expect(r.stage()).toMatch(/complete.*preview/);
    expect(r.seen.panel).toBe(true);
    expect(r.offered()).toEqual([]);
  });

  it('says what is kept when the camera is taken away, and goes on with the same capture',
     async () => {
    r.track().lose();
    r.session.ended('camera');
    expect(r.on()).toEqual(ALL_OFF);
    expect(r.stage()).toMatch(/taken away.*kept/);
    expect(r.seen.panel).toBe(true);
    expect(r.offered()).toEqual(['Go on']);
    await r.press(r.ui.resume);
    // Nothing is asked of the core, which would refuse a second session, or of the person.
    expect(r.did).toEqual(['motion', 'camera']);
    expect(r.on()).toEqual(ALL_ON);
    expect(r.seen.loop).toEqual(['go on']);
    expect(r.seen.panel).toBe(false);
    expect(r.stage()).toMatch(/^capturing/);
    expect(r.offered()).toEqual([]);
  });

  it('does not call photos kept that found no room, and says so once they are', async () => {
    r.world.photosKept = false;
    for (const [why, saved] of [['camera', /taken away.*is kept/], ['done', /complete.*preview/]] as const) {
      r.session.ended(why);
      expect(r.stage()).toMatch(/not all of your photos are saved.*leave this page open/i);
      expect(r.stage()).not.toMatch(saved);
      r.world.photosKept = true;
      r.session.photosKeptChanged();
      expect(r.stage()).toMatch(saved);
      r.world.photosKept = false;
      r.session.photosKeptChanged();
      expect(r.stage()).not.toMatch(saved);
    }
    // Only the line about a capture at rest is about its photos.
    r.world.photosKept = true;
    r.session.grew(PLAN);
    await settle();
    r.session.photosKeptChanged();
    expect(r.stage()).toMatch(/^capturing/);
  });

  it('keeps the way on while the camera is still away', async () => {
    const open = r.device.open;
    r.session.ended('camera');
    r.device.open = async () => refused('CameraUnavailable');
    await r.press(r.ui.resume);
    expect(r.stage()).toMatch(/camera.*What you captured is kept/i);
    expect(r.offered()).toEqual(['Go on']);
    expect(r.on()).toEqual(ALL_OFF);
    r.device.open = async () => { throw new Error('no answer'); };
    await r.press(r.ui.resume);
    expect(r.offered()).toEqual(['Go on']);
    expect(r.on()).toEqual(ALL_OFF);
    r.device.open = open;
    await r.press(r.ui.resume);
    expect(r.on()).toEqual(ALL_ON);
  });

  it('asks for a reload when the core is gone, and nothing brings it back', async () => {
    r.session.ended('core');
    expect(r.on()).toEqual(ALL_OFF);
    expect(r.stage()).toMatch(/reload/i);
    expect(r.offered()).toEqual([]);
    r.session.seen(false);
    r.session.seen(true);
    r.session.grew(planOf(1, 2, 3, 4));
    await settle();
    expect(r.did).toEqual([]);
  });

  it('goes on when a fill has given it more to capture', async () => {
    const grown = planOf(1, 2, 3, 4);
    r.session.ended('done');
    r.session.grew(grown);
    await settle();
    expect(r.seen.plans).toEqual([PLAN, grown]);
    expect(r.on()).toEqual(ALL_ON);
    expect(r.stage()).toBe('capturing — 4 cells planned');
  });

  it('only takes the new plan where it never stopped', async () => {
    r.session.grew(planOf(1, 2, 3, 4));
    await settle();
    expect(r.seen.plans).toHaveLength(2);
    expect(r.did).toEqual([]);
  });
});

describe('leaving the page', () => {
  const capturing = async () => {
    r.session.offer({ resume: STORED, question: null });
    await r.press(r.ui.start);
    r.did.length = 0;
  };

  it('switches everything off, and on again when it is back', async () => {
    await capturing();
    r.session.seen(false);
    r.session.seen(false);
    expect(r.on()).toEqual(ALL_OFF);
    expect(r.ui.motion.textContent).toBe('off');
    await settle();
    expect(r.did).toEqual([]);
    r.session.seen(true);
    r.session.seen(true);
    await settle();
    expect(r.did).toEqual(['motion', 'camera']);
    expect(r.on()).toEqual(ALL_ON);
    expect(r.ui.motion.textContent).toBe(r.world.sensor);
    expect(r.seen.loop).toEqual(['go on']);
  });

  it('starts nothing on the way back that was not running before', async () => {
    r.session.offer({ resume: STORED, question: null });
    r.session.seen(false);
    r.session.seen(true);
    await settle();
    expect(r.did).toEqual([]);
    await capturing();
    for (const why of ['done', 'camera'] as const) {
      r.session.ended(why);
      r.session.seen(false);
      r.session.seen(true);
      await settle();
      expect(r.did).toEqual([]);
    }
    expect(r.offered()).toEqual(['Go on']);
  });

  it('leaves a camera that a refused resume had open switched off too', async () => {
    r.world.resume = async () => refused('Internal', 'the store would not take it back');
    r.session.offer({ resume: STORED, question: null });
    await r.press(r.ui.resume);
    expect(r.hold.held()).toBe(true);
    r.session.seen(false);
    expect(r.on()).toEqual(ALL_OFF);
  });

  it('switches off for a start that is refused while nobody is looking, and starts it whole again',
     async () => {
    for (const backFirst of [false, true]) {
      const answer = held<Result<SessionId>>();
      r.world.resume = () => answer.answer;
      r.session.offer({ resume: STORED, question: null });
      await r.press(r.ui.resume);
      r.session.seen(false);
      if (backFirst) r.session.seen(true);
      answer.give(refused('Internal', 'the store would not take it back'));
      await settle();
      expect(r.on()).toEqual(ALL_OFF);
      if (!backFirst) r.session.seen(true);
    }
    r.world.resume = async () => ok(1 as SessionId);
    await r.press(r.ui.resume);
    expect(r.on()).toEqual(ALL_ON);
  });

  it('offers a start again that it interrupted, and calls it no failure', async () => {
    const answer = held<Result<void>>();
    r.world.startMotion = () => answer.answer;
    r.world.stopMotion = () => answer.give(refused('Cancelled'));
    r.session.offer({ resume: STORED, question: null });
    const before = r.stage();
    r.ui.start.click();
    r.session.seen(false);
    await settle();
    r.session.seen(true);
    await settle();
    expect(r.stage()).toBe(before);
    expect(r.offered()).toEqual(['Resume', 'Start']);
    expect(r.did).toEqual(['motion']);
    expect(r.on()).toEqual(ALL_OFF);
  });

  it('switches off a capture that began while nobody was looking', async () => {
    const answer = held<Result<SessionId>>();
    r.world.begin = () => answer.answer;
    r.session.offer({ resume: null, question: null });
    await r.press(r.ui.start);
    r.session.seen(false);
    answer.give(ok(1 as SessionId));
    await settle();
    expect(r.on()).toEqual(ALL_OFF);
    r.session.seen(true);
    await settle();
    expect(r.on()).toEqual(ALL_ON);
  });

  it('gets the sensor back that it lost by leaving in the middle of a start', async () => {
    const answer = held<Result<SessionId>>();
    r.world.begin = () => answer.answer;
    r.session.offer({ resume: null, question: null });
    await r.press(r.ui.start);
    r.session.seen(false);
    r.session.seen(true);
    answer.give(ok(1 as SessionId));
    await settle();
    expect(r.on()).toEqual(ALL_ON);
  });

  it('goes on once it is back to stay, whatever stopped it before', async () => {
    await capturing();
    r.session.ended('camera');
    const answer = held<Result<void>>();
    r.world.startMotion = () => answer.answer;
    r.world.stopMotion = () => answer.give(refused('Cancelled'));
    r.ui.resume.click();
    r.session.seen(false);
    await settle();
    expect(r.on()).toEqual(ALL_OFF);
    r.world.startMotion = async () => ok(undefined);
    r.world.stopMotion = () => {};
    r.session.seen(true);
    await settle();
    expect(r.on()).toEqual(ALL_ON);
  });

  it('waits to capture what a fill added until somebody is looking', async () => {
    await capturing();
    r.session.ended('done');
    r.session.seen(false);
    r.session.grew(planOf(1, 2, 3, 4));
    await settle();
    expect(r.did).toEqual([]);
    r.session.seen(true);
    await settle();
    expect(r.on()).toEqual(ALL_ON);
  });
});
