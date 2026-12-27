import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';
import type {
  CapturePlan,
  CapturePlanSpec,
  NodeId,
  ProjectId,
  Result,
  SessionId,
} from '../../../../contracts/ts/contracts';
import { createCameraHold } from './camera-hold';
import { fakeDevice, held, ok, planOf, refused, settle } from './fakes';
import { createQuestion, type Question } from '../question';
import { createSession } from './session';

const STORED = 5 as ProjectId;
const MADE = 9 as ProjectId;
const OTHER = 7 as ProjectId;
const PLAN = planOf(1, 2, 3);
const ALL_ON = { camera: true, sensor: true, loop: true };
const ALL_OFF = { camera: false, sensor: false, loop: false };
const QUESTION = { text: 'This one will be lost.', go: 'Start anyway', stay: 'Not now' };

function rig() {
  document.body.innerHTML = `
    <p id="stage"></p><p id="motion"></p>
    <div id="offers"><button id="resume" hidden>Resume</button>
      <button id="start" disabled>Start</button></div>
    <div id="ask" hidden><p id="text"></p><button id="stay"></button><button id="go"></button></div>`;
  const el = <T extends HTMLElement = HTMLElement>(id: string) => document.getElementById(id) as T;
  const ui = {
    stage: el('stage'),
    motion: el('motion'),
    start: el<HTMLButtonElement>('start'),
    resume: el<HTMLButtonElement>('resume'),
  };
  const ask = {
    instead: el('offers'),
    box: el('ask'),
    text: el('text'),
    go: el<HTMLButtonElement>('go'),
    stay: el<HTMLButtonElement>('stay'),
  };
  /** What was asked of the browser and the core, in order. */
  const did: string[] = [];
  const camera = fakeDevice();
  const open = camera.device.open;
  camera.device.open = () => {
    did.push('camera');
    return open();
  };
  const hold = createCameraHold(
    camera.device,
    { setCamera: () => {}, refreshCamera: () => {}, setLocks: () => {} },
    { show: () => {}, state: () => {}, locks: () => {} },
  );
  const world = {
    saving: true,
    photos: 'kept' as 'kept' | 'refused' | 'none',
    /** How many times the loop still says that it is writing photos. */
    unwritten: 0,
    /** What is asked where there is no room for a plan. */
    short: null as Question | null,
    sensor: 'GyroAccel',
    startMotion: async (): Promise<Result<void>> => ok(undefined),
    stopMotion: () => {},
    create: async (): Promise<Result<ProjectId>> => ok(MADE),
    begin: async (_project: ProjectId, _spec: CapturePlanSpec): Promise<Result<SessionId>> =>
      ok(1 as SessionId),
    resume: async (_project: ProjectId): Promise<Result<SessionId>> => ok(1 as SessionId),
    end: async (): Promise<Result<void>> => ok(undefined),
    delete: async (_project: ProjectId): Promise<Result<void>> => ok(undefined),
    plan: async (): Promise<Result<CapturePlan>> => ok(PLAN),
  };
  const seen = {
    toldMotion: '',
    began: [] as ProjectId[],
    /** Whether the panel is open. */
    panel: true,
    /** Whether the other buttons that start a capture were told to wait. */
    starting: false,
    /** Whether the sensor is on, and which capture it was started for each time. */
    sensing: false,
    facing: [] as (ProjectId | null)[],
    /** What the loop was told, in order, and whether it runs. */
    loop: [] as string[],
    running: false,
    /** How often the line above the picture was emptied. */
    emptied: 0,
    plans: [] as CapturePlan[],
    /** The plans that the phone was asked for room for, and how often it was asked to keep things. */
    measured: [] as CapturePlan[],
    kept: 0,
  };
  const session = createSession({
    core: {
      createProject: () => {
        did.push('create');
        return world.create();
      },
      begin: (project, spec) => {
        did.push('begin');
        return world.begin(project, spec);
      },
      resume: (project) => {
        did.push('resume');
        return world.resume(project);
      },
      deleteProject: (project) => {
        did.push(`delete ${project}`);
        return world.delete(project);
      },
      getPlan: () => world.plan(),
      end: () => {
        did.push('end');
        return world.end();
      },
    },
    motion: {
      capabilities: async () => ok(world.sensor),
      start: async (capture) => {
        did.push('motion');
        seen.facing.push(capture);
        const started = await world.startMotion();
        seen.sensing = started.ok;
        return started;
      },
      stop: async () => {
        seen.sensing = false;
        world.stopMotion();
        return ok(undefined);
      },
    },
    tellMotion: (capability) => {
      seen.toldMotion = capability;
    },
    showSensor: (capability) => {
      ui.motion.textContent = capability;
    },
    camera: hold,
    loop: {
      start: (plan) => {
        seen.plans.push(plan);
        seen.running = true;
      },
      goOn: () => {
        seen.loop.push('go on');
        seen.running = true;
      },
      stop: () => {
        seen.running = false;
      },
      replan: (plan) => {
        seen.plans.push(plan);
      },
      leadTo: (node) => {
        seen.loop.push(`to ${node}`);
      },
      saving: () => {
        world.unwritten = Math.max(0, world.unwritten - 1);
        return world.unwritten > 0;
      },
    },
    saving: () => world.saving,
    photos: () => world.photos,
    shortOfRoom: async (plan) => {
      seen.measured.push(plan);
      return world.short;
    },
    keepStorage: () => {
      seen.kept += 1;
    },
    began: (project) => {
      seen.began.push(project);
    },
    leaving: async () => {
      did.push('leaving');
    },
    left: () => {
      did.push('left');
    },
    pause: async () => {
      did.push('pause');
    },
    starting: (now) => {
      seen.starting = now;
    },
    openPanel: (open) => {
      seen.panel = open;
    },
    emptyGuidance: () => {
      seen.emptied += 1;
    },
    question: createQuestion(ask),
    ui,
  });
  /** What a person could press now, by name. */
  const offered = () =>
    [ui.resume, ui.start]
      .filter((button) => !ask.instead.hidden && !button.hidden && !button.disabled)
      .map((button) => button.textContent);
  const press = async (button: HTMLButtonElement) => {
    button.click();
    await settle();
  };
  /** What the list of captures offers, as another look at it does. */
  const offer = (
    resume: ProjectId | null,
    question: Question | null = null,
    message = 'What there is.',
    say = false,
  ) => session.offer({ resume, question, message }, say);
  return {
    ...camera,
    hold,
    world,
    seen,
    did,
    session,
    ui,
    ask,
    offered,
    press,
    offer,
    stage: () => ui.stage.textContent,
    /** What is switched on: a phone left with any of these on goes flat in a pocket. */
    on: () => ({ camera: hold.held(), sensor: seen.sensing, loop: seen.running }),
  };
}

let r: ReturnType<typeof rig>;
beforeEach(() => {
  r = rig();
});

describe('starting a capture', () => {
  it('can be pressed only once there is something to answer the press', () => {
    expect(r.offered()).toEqual([]);
    r.offer(null);
    expect(r.offered()).toEqual(['Start']);
  });

  it('plans from the camera, folds the panel and starts the loop', async () => {
    let asked: CapturePlanSpec | null = null;
    r.world.begin = async (_project, spec) => {
      asked = spec;
      return ok(1 as SessionId);
    };
    r.offer(null);
    await r.press(r.ui.start);
    expect(r.stage()).toBe('capturing — 3 cells planned');
    expect(asked).toMatchObject({ horizontalFovDeg: 0, verticalFovDeg: 0 });
    expect(r.seen).toMatchObject({ panel: false, began: [MADE], plans: [PLAN] });
    expect(r.on()).toEqual(ALL_ON);
    expect(r.offered()).toEqual([]);
  });

  it('asks for the sensor before the camera, inside the press', () => {
    // A browser that asks about motion does so only during a press, which the first wait ends.
    r.offer(null);
    r.ui.start.click();
    expect(r.did).toEqual(['motion']);
    expect(r.seen.kept).toBe(1);
  });

  it('starts once, however often the button is pressed', async () => {
    const answer = held<Result<SessionId>>();
    r.world.begin = () => answer.answer;
    r.offer(STORED);
    r.ui.start.click();
    r.ui.start.click();
    r.ui.resume.click();
    await settle();
    r.offer(STORED);
    expect(r.offered()).toEqual([]);
    expect(r.seen.starting).toBe(true);
    answer.give(ok(1 as SessionId));
    await settle();
    expect(r.seen.starting).toBe(false);
    expect(r.seen.plans).toHaveLength(1);
    expect(r.did.filter((what) => what !== 'motion')).toEqual(['camera', 'create', 'begin']);
  });

  it('starts one thing at a time, where two are on offer', async () => {
    r.world.resume = async () => refused('FailedPrecondition', 'the store would not take it back');
    r.offer(STORED);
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
  it('does not ask for the camera on a device with no sensor, and leaves nothing to press', async () => {
    // It could not capture, so nobody has to answer a prompt on the way to being told (ADR 0044).
    r.world.sensor = 'None';
    r.offer(STORED);
    await r.press(r.ui.resume);
    expect(r.did).toEqual(['motion']);
    expect(r.stage()).toMatch(/needs motion sensors/i);
    expect(r.ui.motion.textContent).toMatch(/no motion sensors on this device/);
    expect(r.offered()).toEqual([]);
  });

  it('says why the sensor did not start, and has made and asked for nothing', async () => {
    r.world.startMotion = async () => refused('SensorUnavailable', 'the motion sensor sent no reading');
    r.offer(null);
    await r.press(r.ui.start);
    expect(r.ui.motion.textContent).toBe('unavailable · the motion sensor sent no reading');
    expect(r.stage()).toMatch(/motion sensor has answered/i);
    expect(r.did).toEqual(['motion']);
    expect(r.on()).toEqual(ALL_OFF);
  });

  it('can be tried again on a phone whose sensor was slow to wake up', async () => {
    r.world.startMotion = async () => refused('SensorUnavailable', 'the motion sensor sent no reading');
    r.offer(STORED);
    await r.press(r.ui.resume);
    expect(r.offered()).toEqual(['Try again', 'Start']);
    r.world.startMotion = async () => ok(undefined);
    await r.press(r.ui.resume);
    expect(r.stage()).toMatch(/^resumed/);
  });

  it('leaves nothing to press where the motion permission was declined', async () => {
    // Safari does not ask twice, so a second press would be refused without a word.
    r.world.startMotion = async () => refused('SensorPermissionDenied', 'permission denied');
    r.offer(null);
    await r.press(r.ui.start);
    expect(r.stage()).toMatch(/permission to use them was declined/);
    expect(r.offered()).toEqual([]);
  });

  it('switches everything off when the core says that this device cannot capture', async () => {
    r.world.begin = async () => refused('SensorUnavailable');
    r.offer(STORED);
    await r.press(r.ui.start);
    expect(r.offered()).toEqual([]);
    expect(r.on()).toEqual(ALL_OFF);

    // Nor by asking again what is stored, which another look at the list does.
    r.offer(STORED);
    expect(r.offered()).toEqual([]);

    r = rig();
    r.world.resume = async () => refused('SensorUnavailable');
    r.offer(STORED);
    await r.press(r.ui.resume);
    expect(r.offered()).toEqual([]);
    expect(r.on()).toEqual(ALL_OFF);
  });

  it('switches everything off when the plan cannot be read', async () => {
    r.world.plan = async () => refused('Internal', 'no plan.');
    r.offer(null);
    await r.press(r.ui.start);
    expect(r.stage()).toMatch(/no plan\. Reload to start again\.$/);
    expect(r.offered()).toEqual([]);
    expect(r.on()).toEqual(ALL_OFF);
    // A press in the list that gets further is no longer stuck.
    r.world.plan = async () => ok(PLAN);
    r.session.open(OTHER);
    await settle();
    expect(r.did.slice(-6)).toEqual(['leaving', 'end', 'left', 'motion', 'camera', 'resume']);
    await r.session.release(OTHER);
    expect(r.offered()).toEqual(['Start']);
  });

  it('can be tried again after the project could not be made', async () => {
    r.world.create = async () => refused('Internal', 'the store did not answer');
    r.offer(null);
    await r.press(r.ui.start);
    expect(r.stage()).toMatch(/the store did not answer/);
    expect(r.offered()).toEqual(['Try again']);
    r.world.create = async () => ok(MADE);
    await r.press(r.ui.start);
    expect(r.stage()).toMatch(/^capturing/);
  });

  it('leaves no empty project behind when the core does not begin on it', async () => {
    const worlds = [
      async () => refused<SessionId>('Internal', 'no room'),
      async () => {
        throw new Error('no answer');
      },
    ];
    for (const begin of worlds) {
      r.world.begin = begin;
      r.world.delete = async () => {
        throw new Error('no answer');
      };
      r.offer(null);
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
    r.offer(STORED);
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
    r.device.open = async () => {
      const opened = await open();
      r.track().lose();
      return opened;
    };
    r.offer(null);
    await r.press(r.ui.start);
    expect(r.stage()).toMatch(/taken away/);
    expect(r.did).not.toContain('create');
    expect(r.offered()).toEqual(['Try again']);
    expect(r.on()).toEqual(ALL_OFF);
  });

  it('still asks what trying again would cost', async () => {
    r.device.open = async () => refused('CameraUnavailable');
    r.offer(null);
    await r.press(r.ui.start);
    r.world.saving = false;
    await r.press(r.ui.start);
    expect(r.ask.text.textContent).toMatch(/will be lost/);
  });

  it('leaves the keyboard where it was, or where it went meanwhile', async () => {
    const elsewhere = r.ask.stay;
    r.offer(null);
    for (const goes of [false, true]) {
      const answer = held<Result<ProjectId>>();
      r.world.create = () => answer.answer;
      r.ui.start.focus();
      await r.press(r.ui.start);
      // A browser takes the focus from a button that is disabled. This DOM does not.
      elsewhere.focus();
      if (!goes) elsewhere.blur();
      answer.give(refused('Internal'));
      await settle();
      expect(document.activeElement).toBe(goes ? elsewhere : r.ui.start);
    }
  });

  it('can be tried again after the core did not answer', async () => {
    r.world.resume = async () => {
      throw new Error('no memory');
    };
    r.offer(STORED);
    await r.press(r.ui.resume);
    expect(r.stage()).toBe('could not start: no memory');
    expect(r.offered()).toEqual(['Try again', 'Start']);
    r.world.resume = async () => ok(1 as SessionId);
    await r.press(r.ui.resume);
    expect(r.stage()).toMatch(/^resumed/);
  });
});

describe('what the page says when nothing is open', () => {
  /** A capture that another one from the list is about to replace. */
  const running = async () => {
    r.offer(STORED);
    await r.press(r.ui.resume);
    r.offer(STORED);
  };

  it('is what it offers, once somebody asks', () => {
    r.ui.stage.textContent = 'starting…';
    r.offer(null);
    expect(r.stage()).toBe('starting…');
    r.offer(null, null, 'What there is.', true);
    expect(r.stage()).toBe('What there is.');
  });

  it('goes with the offer, and leaves any other line alone', () => {
    r.offer(null, null, 'What there is.', true);
    r.offer(STORED, null, 'What there is now.');
    expect(r.stage()).toBe('What there is now.');
    // The same words again would be read out again.
    const words = r.ui.stage.firstChild;
    r.offer(STORED, null, 'What there is now.');
    expect(r.ui.stage.firstChild).toBe(words);
    r.ui.stage.textContent = 'That capture was not deleted.';
    r.offer(null, null, 'What there is.');
    expect(r.stage()).toBe('That capture was not deleted.');
  });

  it('is not of the capture that was closed, where the page was left before the next one', async () => {
    await running();
    r.world.startMotion = async () => refused('Cancelled');
    r.session.open(OTHER);
    await settle();
    expect(r.session.current()).toBeNull();
    expect(r.stage()).toBe('What there is.');
    expect(r.offered()).toEqual(['Resume', 'Start']);
  });

  it('is what it offers while a new capture waits for the answer about room', async () => {
    r.world.short = QUESTION;
    r.ui.stage.textContent = 'starting…';
    r.offer(null);
    await r.press(r.ui.start);
    expect(r.ask.box.hidden).toBe(false);
    expect(r.stage()).toBe('What there is.');
  });

  it('stays why nothing can start, whatever is listed, deleted or refused', async () => {
    r.world.startMotion = async () => refused('SensorPermissionDenied', 'permission denied');
    r.offer(null, null, 'What there is.', true);
    await r.press(r.ui.start);
    const why = r.stage();
    expect(why).toMatch(/permission to use them was declined/);
    r.offer(STORED, null, 'What there is now.', true);
    expect(r.stage()).toBe(why);
    r.session.tell('That capture was not deleted.');
    expect(r.stage()).toBe(`That capture was not deleted. ${why}`);
    r.offer(null, null, 'What there is.', true);
    expect(r.stage()).toBe(why);
    // Nor by another start that nobody waited for.
    r.world.startMotion = async () => refused('Cancelled');
    r.session.open(OTHER);
    await settle();
    expect(r.stage()).toBe(why);
  });

  it('is what came of something else, where that is what was asked', () => {
    r.offer(null, null, 'What there is.', true);
    r.session.tell('That capture was not deleted.');
    expect(r.stage()).toBe('That capture was not deleted.');
  });

  it('is what the open capture waits for again, once what was told is out of date', async () => {
    r.offer(STORED);
    await r.press(r.ui.resume);
    r.session.ended('done');
    const rests = r.stage();
    r.session.tell('That capture was not deleted.');
    r.offer(STORED);
    expect(r.stage()).toBe('That capture was not deleted.');
    r.offer(STORED, null, 'What there is.', true);
    expect(r.stage()).toBe(rests);
  });
});

describe('the state beside the line', () => {
  const state = () => r.ui.stage.dataset.session;

  it('goes with every line that says how far the capture is', async () => {
    r.offer(STORED, null, 'What there is.', true);
    expect(state()).toBe('none');
    await r.press(r.ui.resume);
    expect(state()).toBe('resumed');
    r.session.ended('camera');
    expect(state()).toBe('resting');
    await r.press(r.ui.resume);
    expect(state()).toBe('capturing');
    r.session.ended('done');
    await r.press(r.ui.start);
    expect(state()).toBe('capturing');
    r.world.resume = async () => refused('NotFound');
    r.session.open(OTHER);
    await settle();
    expect(state()).toBe('none');
  });

  it('is still that of the capture where its line says more', async () => {
    r.offer(null);
    await r.press(r.ui.start);
    r.world.end = async () => refused('StorageQuotaExceeded');
    r.session.open(OTHER);
    await settle();
    expect(r.stage()).toMatch(/could not be saved/);
    expect(state()).toBe('resumed');
    r.session.tell('That capture was not deleted.');
    expect(state()).toBe('resumed');
  });

  it('says that none is open as soon as one has been left, whatever the line says next', async () => {
    r.offer(STORED);
    await r.press(r.ui.resume);
    expect(await r.session.release(STORED)).toBe(true);
    expect(state()).toBe('none');
    r.session.tell('That capture was not deleted.');
    expect(state()).toBe('none');
  });
});

describe('picking a capture back up', () => {
  it('is offered beside a new one, and takes the stored project', async () => {
    let asked: ProjectId | null = null;
    r.world.resume = async (project) => {
      asked = project;
      return ok(1 as SessionId);
    };
    r.offer(STORED, QUESTION);
    expect(r.offered()).toEqual(['Resume', 'Start']);
    await r.press(r.ui.resume);
    expect(asked).toBe(STORED);
    expect(r.stage()).toBe('resumed — 3 cells planned');
    expect(r.seen.began).toEqual([STORED]);
    expect(r.offered()).toEqual([]);
  });

  it('stays on offer after a refusal another press could clear, on the camera already open', async () => {
    r.world.resume = async () => refused('Internal', 'the store would not take it back');
    r.offer(STORED);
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
    r.offer(STORED, QUESTION);
    await r.press(r.ui.resume);
    expect(r.offered()).toEqual(['Start']);
    // The stored one is still kept, so a new one still costs it.
    await r.press(r.ui.start);
    expect(r.ask.text.textContent).toBe(QUESTION.text);
  });
});

describe('the question before a new capture', () => {
  beforeEach(() => {
    vi.useFakeTimers();
  });
  afterEach(() => {
    vi.useRealTimers();
  });

  it('asks nothing of the camera, and goes back to where it was asked from', async () => {
    r.offer(STORED, QUESTION);
    await r.press(r.ui.start);
    expect(r.ask.text.textContent).toBe(QUESTION.text);
    expect(r.offered()).toEqual([]);
    expect(r.did).toEqual([]);
    await r.press(r.ask.stay);
    expect(r.offered()).toEqual(['Resume', 'Start']);
    expect(document.activeElement).toBe(r.ui.start);
  });

  it('starts inside the press that answers it', async () => {
    r.offer(STORED, QUESTION);
    await r.press(r.ui.start);
    await vi.advanceTimersByTimeAsync(600);
    r.ask.go.click();
    expect(r.did).toEqual(['motion']);
    await settle();
    expect(r.stage()).toMatch(/^capturing/);
  });

  it('is about the new one alone where nothing is open', async () => {
    r.world.photos = 'none';
    r.offer(STORED, QUESTION);
    await r.press(r.ui.start);
    expect(r.ask.text.textContent).toBe(QUESTION.text);
    r.session.open(OTHER);
    await settle();
    expect(r.session.current()).toBe(OTHER);
  });

  it('is asked where nothing is being saved, even if nothing would be lost by starting', async () => {
    r.offer(null);
    r.world.saving = false;
    await r.press(r.ui.start);
    expect(r.ask.text.textContent).toMatch(/will be lost/);
  });
});

describe('a new capture that there is no room for', () => {
  const SHORT = { text: '530 MB are missing.', go: 'Start anyway', stay: 'Not now' };
  beforeEach(async () => {
    vi.useFakeTimers();
    r.world.short = SHORT;
    r.offer(STORED);
    await r.press(r.ui.start);
  });
  afterEach(() => {
    vi.useRealTimers();
  });

  it('is asked about with nothing left on, open or stored while the answer is awaited', async () => {
    expect(r.ask.text.textContent).toBe(SHORT.text);
    expect(r.seen.measured).toEqual([PLAN]);
    expect(r.did.slice(-3)).toEqual(['begin', 'end', `delete ${MADE}`]);
    expect(r.session.current()).toBeNull();
    expect(r.on()).toEqual(ALL_OFF);
    expect(r.seen.began).toEqual([]);
    expect(r.seen.panel).toBe(true);
    await r.press(r.ask.stay);
    expect(r.offered()).toEqual(['Resume', 'Start']);
  });

  it('starts all the same where the answer is yes, and is not asked twice', async () => {
    await vi.advanceTimersByTimeAsync(600);
    await r.press(r.ask.go);
    expect(r.seen.measured).toHaveLength(1);
    expect(r.stage()).toMatch(/^capturing/);
    expect(r.on()).toEqual(ALL_ON);
  });

  it('goes when the open capture goes on, and gives its buttons their place back', async () => {
    await r.press(r.ask.stay);
    await r.press(r.ui.resume);
    r.session.ended('camera');
    await r.press(r.ui.start);
    expect(r.ask.text.textContent).toBe(SHORT.text);
    r.session.retake(PLAN.nodes[0].id);
    await settle();
    expect(r.on()).toEqual(ALL_ON);
    r.session.ended('camera');
    expect(r.ask.box.hidden).toBe(true);
    expect(r.offered()).toEqual(['Go on', 'Start']);
  });

  it('is not the last word where the open capture would lose photos by then', async () => {
    await r.press(r.ask.stay);
    await r.press(r.ui.resume);
    r.session.ended('camera');
    await r.press(r.ui.start);
    r.world.photos = 'refused';
    await vi.advanceTimersByTimeAsync(600);
    r.did.length = 0;
    await r.press(r.ask.go);
    expect(r.ask.text.textContent).toMatch(/not all photos of the open capture are saved/i);
    expect(r.did).toEqual([]);
    expect(r.session.current()).toBe(STORED);
    await vi.advanceTimersByTimeAsync(600);
    await r.press(r.ask.go);
    expect(r.session.current()).toBe(MADE);
  });

  it('is not asked about one that goes on, which has much of its room already', async () => {
    await r.press(r.ask.stay);
    await r.press(r.ui.resume);
    expect(r.seen.measured).toHaveLength(1);
    expect(r.stage()).toMatch(/^resumed/);
  });
});

describe('a capture that stops', () => {
  beforeEach(async () => {
    r.offer(STORED, QUESTION);
    await r.press(r.ui.resume);
    r.did.length = 0;
  });

  it('is switched off when the sphere is complete, and leads to the preview or the next one', () => {
    r.session.ended('done');
    expect(r.on()).toEqual(ALL_OFF);
    expect(r.stage()).toMatch(/complete.*preview/);
    expect(r.seen.panel).toBe(true);
    expect(r.offered()).toEqual(['Start']);
  });

  it('says what is kept when the camera is taken away, and goes on with the same capture', async () => {
    r.track().lose();
    r.session.ended('camera');
    expect(r.on()).toEqual(ALL_OFF);
    expect(r.stage()).toMatch(/taken away.*kept/);
    expect(r.seen.panel).toBe(true);
    expect(r.offered()).toEqual(['Go on', 'Start']);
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
    r.world.photos = 'refused';
    for (const [why, saved] of [
      ['camera', /taken away.*is kept/],
      ['done', /complete.*preview/],
    ] as const) {
      r.session.ended(why);
      expect(r.stage()).toMatch(/not all of your photos are saved.*leave this page open/i);
      expect(r.stage()).not.toMatch(saved);
      r.world.photos = 'kept';
      r.session.savingChanged();
      expect(r.stage()).toMatch(saved);
      r.world.photos = 'refused';
      r.session.savingChanged();
      expect(r.stage()).not.toMatch(saved);
    }
    // Only the line about a capture at rest is about its photos.
    r.world.photos = 'kept';
    r.session.grew(PLAN);
    await settle();
    r.session.savingChanged();
    expect(r.stage()).toMatch(/^capturing/);
  });

  it('does not call anything kept while the page cannot save, and says so once it can', async () => {
    // The photos can be on the disk and what names them not, and then a reload finds none of them.
    r.world.saving = false;
    for (const [why, saved] of [
      ['camera', /taken away.*is kept/],
      ['done', /complete.*preview/],
    ] as const) {
      r.session.ended(why);
      expect(r.stage()).toMatch(/not saving.*may be lost when you close it/i);
      expect(r.stage()).not.toMatch(saved);
      r.world.saving = true;
      r.session.savingChanged();
      expect(r.stage()).toMatch(saved);
      r.world.saving = false;
      r.session.savingChanged();
      expect(r.stage()).not.toMatch(saved);
    }
  });

  it('keeps the way on while the camera is still away', async () => {
    const open = r.device.open;
    r.session.ended('camera');
    expect(r.seen.emptied).toBe(0);
    r.device.open = async () => refused('CameraUnavailable');
    await r.press(r.ui.resume);
    expect(r.stage()).toMatch(/camera.*What you captured is kept/i);
    // It would go on asking for a phone held still, over no picture.
    expect(r.seen.emptied).toBe(1);
    expect(r.offered()).toEqual(['Go on', 'Start']);
    expect(r.on()).toEqual(ALL_OFF);
    r.device.open = async () => {
      throw new Error('no answer');
    };
    await r.press(r.ui.resume);
    expect(r.offered()).toEqual(['Go on', 'Start']);
    expect(r.seen.emptied).toBe(2);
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

  it('goes back to the picture for a cell to be retaken, running or not', async () => {
    r.seen.panel = true;
    r.session.retake(2 as NodeId);
    expect(r.seen.panel).toBe(false);
    expect(r.did).toEqual([]);
    expect(r.seen.loop).toEqual(['to 2']);

    r.session.ended('done');
    r.session.retake(3 as NodeId);
    await settle();
    expect(r.seen.loop).toEqual(['to 2', 'to 3', 'go on']);
    expect(r.on()).toEqual(ALL_ON);
    expect(r.seen.panel).toBe(false);
    expect(r.seen.plans).toEqual([PLAN, PLAN, PLAN]);

    r.session.ended('camera');
    r.device.open = async () => refused('CameraUnavailable');
    r.session.retake(1 as NodeId);
    await settle();
    expect(r.seen.panel).toBe(true);
    expect(r.offered()).toEqual(['Go on', 'Start']);
  });

  it('only takes the new plan where it never stopped', async () => {
    r.session.grew(planOf(1, 2, 3, 4));
    await settle();
    expect(r.seen.plans).toHaveLength(2);
    expect(r.did).toEqual([]);
  });
});

describe('a new capture that there is no room for, with another one open', () => {
  const SHORT = { text: '530 MB are missing.', go: 'Start anyway', stay: 'Not now' };
  beforeEach(async () => {
    vi.useFakeTimers();
    r.offer(null);
    await r.press(r.ui.start);
    r.session.grew(planOf(1, 2, 3, 4));
    r.session.ended('camera');
    r.world.short = SHORT;
    r.seen.measured.length = 0;
    r.did.length = 0;
    await r.press(r.ui.start);
  });
  afterEach(() => {
    vi.useRealTimers();
  });

  it('is asked about before the open one is touched, and "not now" costs nothing', async () => {
    const before = r.stage();
    expect(r.ask.text.textContent).toBe(SHORT.text);
    // The cells that a fill has added are not part of what a new one needs.
    expect(r.seen.measured).toEqual([PLAN]);
    await r.press(r.ask.stay);
    expect(r.did).toEqual([]);
    expect(r.session.current()).toBe(MADE);
    expect(r.stage()).toBe(before);
    expect(r.offered()).toEqual(['Go on', 'Start']);
    expect(document.activeElement).toBe(r.ui.start);
    await r.press(r.ui.resume);
    expect(r.on()).toEqual(ALL_ON);
  });

  it("takes the open one's place where the answer is yes, and is not asked about twice", async () => {
    await vi.advanceTimersByTimeAsync(600);
    r.world.create = async () => ok(OTHER);
    await r.press(r.ask.go);
    expect(r.did.slice(0, 3)).toEqual(['leaving', 'end', 'left']);
    expect(r.session.current()).toBe(OTHER);
    expect(r.seen.measured).toHaveLength(1);
    expect(r.on()).toEqual(ALL_ON);
  });

  it('does not come up for one that is opened', async () => {
    await r.press(r.ask.stay);
    r.session.open(OTHER);
    await settle();
    expect(r.session.current()).toBe(OTHER);
    expect(r.seen.measured).toHaveLength(1);
  });

  it('is not asked once there is room, and then the open one is left', async () => {
    await r.press(r.ask.stay);
    r.world.short = null;
    r.world.create = async () => ok(OTHER);
    await r.press(r.ui.start);
    expect(r.session.current()).toBe(OTHER);
    expect(r.seen.measured).toHaveLength(2);
  });
});

describe('changing to another capture', () => {
  const capturing = async () => {
    r.offer(STORED);
    await r.press(r.ui.resume);
    r.did.length = 0;
  };

  it('goes on with any stored one, inside the press where nothing is open yet', async () => {
    r.offer(STORED, QUESTION);
    r.session.open(OTHER);
    expect(r.did).toEqual(['motion']);
    await settle();
    expect(r.seen.began).toEqual([OTHER]);
    expect(r.session.current()).toBe(OTHER);
    expect(r.stage()).toBe('resumed — 3 cells planned');
  });

  it('takes away a question about another start', async () => {
    r.offer(STORED, QUESTION);
    await r.press(r.ui.start);
    r.session.open(OTHER);
    await settle();
    r.session.ended('camera');
    expect(r.ask.box.hidden).toBe(true);
    expect(r.offered()).toEqual(['Go on', 'Start']);
  });

  it('ends the open one first, with its last photos written', async () => {
    await capturing();
    r.world.unwritten = 3;
    r.session.open(OTHER);
    expect(r.on()).toEqual(ALL_OFF);
    await settle();
    expect(r.did).toEqual(['pause', 'pause', 'leaving', 'end', 'left', 'motion', 'camera', 'resume']);
    expect(r.session.current()).toBe(OTHER);
    expect(r.on()).toEqual(ALL_ON);
  });

  it('says so when the open one could not be saved to the end', async () => {
    r.world.end = async () => refused('StorageQuotaExceeded');
    await capturing();
    r.session.open(OTHER);
    await settle();
    expect(r.stage()).toBe('resumed — 3 cells planned. Some photos of the last capture could not be saved.');
    expect(r.on()).toEqual(ALL_ON);
    r.world.resume = async () => refused('NotFound');
    r.session.open(STORED);
    await settle();
    expect(r.stage()).toMatch(/not on this phone any more\. Some photos/);
  });

  it('starts a new one after a sphere is complete', async () => {
    await capturing();
    r.session.ended('done');
    await r.press(r.ui.start);
    expect(r.did.slice(0, 3)).toEqual(['leaving', 'end', 'left']);
    expect(r.session.current()).toBe(MADE);
    expect(r.offered()).toEqual([]);
  });

  it('asks first where photos of the open one are in memory only', async () => {
    await capturing();
    r.world.photos = 'refused';
    r.session.ended('done');
    const listed = document.body.appendChild(document.createElement('button'));
    listed.onclick = () => r.session.open(OTHER, listed);
    for (const button of [listed, r.ui.start]) {
      await r.press(button);
      expect(r.ask.text.textContent).toMatch(/not all photos.*lost/i);
      expect(r.did).toEqual([]);
      await r.press(r.ask.stay);
      expect(r.session.current()).toBe(STORED);
      expect(document.activeElement).toBe(button);
    }
  });

  it('asks that before anything about the new one', async () => {
    // Answered by a reload, "nothing is being saved" would lose the photos that are in memory.
    await capturing();
    r.offer(STORED, QUESTION);
    r.world.photos = 'refused';
    r.world.saving = false;
    r.session.ended('done');
    await r.press(r.ui.start);
    expect(r.ask.text.textContent).toMatch(/not all photos of the open capture/i);
    expect(r.ask.text.textContent).not.toMatch(/reload/i);
  });

  it('advises no reload where only the documents are not saved', async () => {
    await capturing();
    r.world.saving = false;
    r.session.ended('done');
    await r.press(r.ui.start);
    expect(r.ask.text.textContent).toMatch(/nothing is being saved.*do not reload/i);
  });

  it('asks first, too, in a browser that keeps no photos, and never calls one kept', async () => {
    await capturing();
    r.world.photos = 'none';
    r.offer(null, QUESTION);
    for (const why of ['camera', 'done'] as const) {
      r.session.ended(why);
      expect(r.stage()).toMatch(/cannot keep your photos.*leave this page open/i);
      expect(r.stage()).not.toMatch(/is kept|make room/i);
      for (const leave of [() => r.session.open(OTHER), () => r.ui.start.click()]) {
        leave();
        await settle();
        expect(r.ask.text.textContent).toMatch(/those of the open capture are lost/i);
        await r.press(r.ask.stay);
      }
    }
    expect(r.did).toEqual([]);
    expect(r.session.current()).toBe(STORED);
  });

  it('puts up what there was before when it is refused, and none of it as another try', async () => {
    // The button that would say so goes on with the last capture, and this was not that one.
    await capturing();
    r.world.resume = async () => refused('Unsupported');
    r.session.open(OTHER);
    await settle();
    expect(r.stage()).toMatch(/another version/);
    expect(r.offered()).toEqual(['Resume', 'Start']);
    expect(r.session.current()).toBeNull();
    r.world.resume = async () => refused('Internal');
    r.session.open(OTHER);
    await settle();
    expect(r.offered()).toEqual(['Resume', 'Start']);
  });

  it('puts nothing up while one is running, however often the list is read', async () => {
    await capturing();
    r.offer(STORED);
    expect(r.offered()).toEqual([]);
  });
});

describe('freeing a project, so that it can be deleted', () => {
  it('ends the session that would write it back, and offers what is left', async () => {
    r.offer(STORED);
    await r.press(r.ui.resume);
    r.session.ended('done');
    r.did.length = 0;
    expect(await r.session.release(STORED)).toBe(true);
    expect(r.did).toEqual(['leaving', 'end', 'left']);
    expect(r.on()).toEqual(ALL_OFF);
    expect(r.offered()).toEqual(['Resume', 'Start']);
    // Nothing brings it back, and nothing more is said of it.
    r.ui.stage.textContent = 'what the page says now';
    r.session.savingChanged();
    r.session.seen(false);
    r.session.seen(true);
    await settle();
    expect(r.did).toEqual(['leaving', 'end', 'left']);
    expect(r.stage()).toBe('what the page says now');
    expect(r.offered()).toEqual(['Resume', 'Start']);
  });

  it('leaves a session on another project alone', async () => {
    r.offer(STORED);
    await r.press(r.ui.resume);
    r.did.length = 0;
    expect(await r.session.release(OTHER)).toBe(true);
    expect(r.did).toEqual([]);
    expect(r.on()).toEqual(ALL_ON);
  });

  it('waits for a start that is under way, which may be on it', async () => {
    const answer = held<Result<SessionId>>();
    r.world.resume = () => answer.answer;
    r.offer(STORED);
    await r.press(r.ui.resume);
    const released = r.session.release(STORED);
    await settle();
    answer.give(ok(1 as SessionId));
    expect(await released).toBe(true);
    expect(r.did.at(-1)).toBe('left');
    expect(r.on()).toEqual(ALL_OFF);
  });

  it('says that it is not free when the core did not answer', async () => {
    r.offer(STORED);
    await r.press(r.ui.resume);
    r.world.end = async () => {
      throw new Error('no answer');
    };
    expect(await r.session.release(STORED)).toBe(false);
    expect(r.offered()).toEqual(['Go on', 'Start']);
  });
});

describe('which capture the sensors are started for', () => {
  // Each start of a sensor could face another way, and the photos taken after it with it.
  it('is none for a new one, and the same one again when it goes on', async () => {
    r.offer(null);
    await r.press(r.ui.start);
    r.session.seen(false);
    r.session.seen(true);
    await settle();
    r.session.ended('camera');
    await r.press(r.ui.resume);
    expect(r.seen.facing).toEqual([null, MADE, MADE]);
  });

  it('is the stored one that is picked up, and another one where that was refused', async () => {
    r.world.resume = async (project) =>
      project === STORED ? refused('Internal', 'the store would not take it back') : ok(1 as SessionId);
    r.offer(STORED);
    await r.press(r.ui.resume);
    await r.press(r.ui.resume);
    expect(r.seen.facing).toEqual([STORED]);
    r.session.open(MADE, r.ui.start);
    await settle();
    expect(r.seen.facing).toEqual([STORED, MADE]);
    expect(r.on()).toEqual(ALL_ON);
  });
});

describe('leaving the page', () => {
  const capturing = async () => {
    r.offer(STORED);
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
    r.offer(STORED);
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
    expect(r.offered()).toEqual(['Go on', 'Start']);
  });

  it('leaves a camera that a refused resume had open switched off too', async () => {
    r.world.resume = async () => refused('Internal', 'the store would not take it back');
    r.offer(STORED);
    await r.press(r.ui.resume);
    expect(r.hold.held()).toBe(true);
    r.session.seen(false);
    expect(r.on()).toEqual(ALL_OFF);
  });

  it('switches off for a start that is refused while nobody is looking, and starts it whole again', async () => {
    for (const backFirst of [false, true]) {
      const answer = held<Result<SessionId>>();
      r.world.resume = () => answer.answer;
      r.offer(STORED);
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
    r.offer(STORED);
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
    r.offer(null);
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
    r.offer(null);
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
