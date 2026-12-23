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
const QUESTION = { text: 'This erases the last one.', go: 'Erase and start new', stay: 'Keep it' };

function rig() {
  document.body.innerHTML = `
    <p id="stage"></p><p id="motion"></p>
    <div id="offers"><button id="resume" hidden></button><button id="start" disabled></button>
      <button id="fresh" hidden></button></div>
    <div id="ask" hidden><p id="text"></p><button id="stay"></button><button id="go"></button></div>`;
  const el = <T extends HTMLElement = HTMLElement>(id: string) =>
    document.getElementById(id) as T;
  const ui = {
    stage: el('stage'), motion: el('motion'), offers: el('offers'),
    start: el<HTMLButtonElement>('start'), resume: el<HTMLButtonElement>('resume'),
    startFresh: el<HTMLButtonElement>('fresh'),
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
    sensor: 'GyroAccel',
    startMotion: async (): Promise<Result<void>> => ok(undefined),
    create: async (): Promise<Result<ProjectId>> => ok(MADE),
    begin: async (_project: ProjectId, _spec: CapturePlanSpec): Promise<Result<SessionId>> =>
      ok(1 as SessionId),
    resume: async (_project: ProjectId): Promise<Result<SessionId>> => ok(1 as SessionId),
    plan: async (): Promise<Result<CapturePlan>> => ok(PLAN),
  };
  const seen = {
    folded: 0, toldMotion: '', began: [] as ProjectId[], plans: [] as (CapturePlan | null)[],
  };
  const session = createSession({
    core: {
      createProject: () => { did.push('create'); return world.create(); },
      begin: (project, spec) => { did.push('begin'); return world.begin(project, spec); },
      resume: (project) => { did.push('resume'); return world.resume(project); },
      getPlan: () => world.plan(),
    },
    motion: {
      capabilities: async () => ok(world.sensor),
      start: () => { did.push('motion'); return world.startMotion(); },
    },
    tellMotion: (capability) => { seen.toldMotion = capability; },
    showSensor: (capability) => { ui.motion.textContent = capability; },
    camera: hold,
    loop: { start: (plan) => { seen.plans.push(plan); } },
    saving: () => world.saving,
    began: (project) => { seen.began.push(project); },
    foldPanel: () => { seen.folded += 1; },
    ui,
  });
  /** What a person could press now, by name. */
  const offered = () => (['resume', 'start', 'startFresh'] as const).filter((name) => {
    const button = ui[name];
    return !ui.offers.hidden && !button.hidden && !button.disabled;
  });
  const press = async (button: HTMLButtonElement) => { button.click(); await settle(); };
  return {
    ...camera, hold, world, seen, did, session, ui, offered, press,
    stage: () => ui.stage.textContent,
  };
}

let r: ReturnType<typeof rig>;
beforeEach(() => { r = rig(); });

describe('starting a capture', () => {
  it('can be pressed only once there is something to answer the press', () => {
    expect(r.offered()).toEqual([]);
    r.session.offer({ resume: null, question: null });
    expect(r.offered()).toEqual(['start']);
  });

  it('plans from the camera, folds the panel and starts the loop', async () => {
    let asked: CapturePlanSpec | null = null;
    r.world.begin = async (_project, spec) => { asked = spec; return ok(1 as SessionId); };
    r.session.offer({ resume: null, question: null });
    await r.press(r.ui.start);
    expect(r.stage()).toBe('capturing — 3 cells planned');
    expect(asked).toMatchObject({ horizontalFovDeg: 0, verticalFovDeg: 0 });
    expect(r.seen).toMatchObject({ folded: 1, began: [MADE], plans: [PLAN] });
    expect(r.offered()).toEqual([]);
  });

  it('asks for the sensor before the camera, inside the press', () => {
    // iOS grants motion only to a press, and the camera's prompt ends one.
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
    r.ui.startFresh.click();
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

  it('says on the sensor row why the sensor did not start, and has the core refuse', async () => {
    r.world.startMotion = async () => refused('SensorPermissionDenied', 'the prompt was declined');
    r.world.begin = async () => refused('SensorUnavailable');
    r.session.offer({ resume: null, question: null });
    await r.press(r.ui.start);
    expect(r.ui.motion.textContent).toBe('unavailable · the prompt was declined');
    expect(r.seen.toldMotion).toBe('None');
    expect(r.stage()).toMatch(/needs motion sensors/i);
  });

  it('can be tried again after the camera was refused', async () => {
    const open = r.device.open;
    r.device.open = async () => refused('SensorPermissionDenied');
    r.session.offer({ resume: STORED, question: null });
    await r.press(r.ui.resume);
    expect(r.stage()).toMatch(/permission/i);
    expect(r.offered()).toEqual(['resume', 'start']);
    r.device.open = open;
    await r.press(r.ui.resume);
    expect(r.stage()).toBe('resumed — 3 cells planned');
  });

  it('can be tried again after the camera went before the session began', async () => {
    const waiting = held<Result<void>>();
    r.world.startMotion = () => waiting.answer;
    r.session.offer({ resume: null, question: null });
    await r.press(r.ui.start);
    r.track().lose();
    waiting.give(ok(undefined));
    await settle();
    expect(r.stage()).toMatch(/taken away/);
    expect(r.did).not.toContain('begin');
    expect(r.offered()).toEqual(['start']);
  });

  it('can be tried again after the core did not answer', async () => {
    r.world.resume = async () => { throw new Error('no memory'); };
    r.session.offer({ resume: STORED, question: null });
    await r.press(r.ui.resume);
    expect(r.stage()).toBe('could not start: no memory');
    expect(r.offered()).toEqual(['resume', 'start']);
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
    expect(r.offered()).toEqual(['resume', 'start']);
    await r.press(r.ui.resume);
    expect(asked).toBe(STORED);
    expect(r.stage()).toBe('resumed — 3 cells planned');
    expect(r.seen.began).toEqual([STORED]);
    expect(r.offered()).toEqual([]);
  });

  it('stays on offer after a refusal another press could clear, on the camera already open',
     async () => {
    r.world.resume = async () => refused('FailedPrecondition', 'the store would not take it back');
    r.session.offer({ resume: STORED, question: null });
    await r.press(r.ui.resume);
    expect(r.stage()).toMatch(/would not take it back.*try again/);
    expect(r.offered()).toEqual(['resume', 'startFresh']);
    await r.press(r.ui.resume);
    // The press that granted the camera is spent, so it is not asked for again.
    expect(r.did).toEqual(['motion', 'camera', 'resume', 'resume']);
    await r.press(r.ui.startFresh);
    expect(r.stage()).toMatch(/^capturing/);
    expect(r.offered()).toEqual([]);
  });

  it('is withdrawn when this build cannot read it, and a new one is offered', async () => {
    r.world.resume = async () => refused('Unsupported', 'a document this build cannot read');
    r.session.offer({ resume: STORED, question: QUESTION });
    await r.press(r.ui.resume);
    expect(r.offered()).toEqual(['startFresh']);
    // The stored one is still kept, so a new one still costs it.
    await r.press(r.ui.startFresh);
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
    expect(r.offered()).toEqual(['resume', 'start']);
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
