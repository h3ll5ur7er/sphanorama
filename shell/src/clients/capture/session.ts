/**
 * Starting a capture, picking one back up, and turning the phone's camera and sensor off whenever
 * nothing is being captured.
 *
 * What can be pressed and what is switched on are decided in one place, so that a page with nothing
 * to press never keeps the camera running behind it.
 */
import type {
  CapturePlan, CapturePlanSpec, ProjectId, Result, SessionId, Status,
} from '../../../../contracts/ts/contracts';
import type { CameraHold } from './camera-hold';
import type { CaptureLoop, Ending } from './capture-loop';
import { askWhileNotSaving, describeResumeRefusal, type StartQuestion } from './resume';
import { describeFailure, SENSOR_SILENT } from './status';

export interface SessionElements {
  stage: Element;
  motion: Element;
  /** The buttons below, which the question takes the place of. */
  offers: HTMLElement;
  start: HTMLButtonElement;
  /** Also the way on in a capture that had to stop. */
  resume: HTMLButtonElement;
  ask: HTMLElement;
  askText: HTMLElement;
  askGo: HTMLButtonElement;
  askStay: HTMLButtonElement;
}

export interface SessionPorts {
  core: {
    createProject(title: string): Promise<Result<ProjectId>>;
    begin(project: ProjectId, spec: CapturePlanSpec): Promise<Result<SessionId>>;
    resume(project: ProjectId): Promise<Result<SessionId>>;
    getPlan(): Promise<Result<CapturePlan>>;
    deleteProject(project: ProjectId): Promise<Result<void>>;
  };
  motion: {
    capabilities(): Promise<Result<string>>;
    /** Answers on the first reading, or that there is no sensor, or `Cancelled` if stopped first. */
    start(): Promise<Result<void>>;
    stop(): Promise<Result<void>>;
  };
  tellMotion(capability: string): void;
  /** Shows which sensor is running, and what the browser calls it. */
  showSensor(capability: string): void;
  camera: Pick<CameraHold, 'open' | 'held' | 'close'>;
  loop: Pick<CaptureLoop, 'start' | 'goOn' | 'stop' | 'replan'>;
  /** Whether this page's documents are being kept, which can stop at any time. */
  saving(): boolean;
  /** Whether the photos taken so far are reaching the disk, which can fill up and be freed again. */
  photosKept(): boolean;
  /** A session is under way on this project, and its loop is about to start. */
  began(project: ProjectId): void;
  /** The panel is folded while the picture is the interface, and open when there is something to press. */
  openPanel(open: boolean): void;
  ui: SessionElements;
}

export interface Waiting {
  /** The capture that can be picked back up. */
  resume: ProjectId | null;
  /** What a new one has to be asked first. */
  question: StartQuestion | null;
}

export interface Session {
  /** Puts up what can be started. The buttons do nothing before this. */
  offer(waiting: Waiting): void;
  /** The loop ended by itself. */
  ended(why: Ending): void;
  /** The photos began to reach the disk, or stopped. */
  photosKeptChanged(): void;
  /** The page went out of sight, or came back. */
  seen(visible: boolean): void;
  /** The plan has new cells, so there is something to capture again. */
  grew(plan: CapturePlan): void;
}

type Button = 'start' | 'resume';

/** Zeros are for the core to fill in from the camera, and so is the sensor (ADR 0044). */
const PLAN_SPEC: CapturePlanSpec = {
  strategy: 'Rings', horizontalFovDeg: 0, verticalFovDeg: 0, overlapTarget: 0.3,
  acceptanceConeDeg: 4, coverPoles: true, motion: 'None',
};

/** The buttons change places under the finger, and the second tap of a double one must not erase. */
const ASK_WAIT_MS = 600;

const TRY_AGAIN = 'Try again';
const GO_ON = 'Go on';
const KEPT = 'What you captured is kept.';
/** The page has to stay, because the photos that found no room are in its memory and nowhere else. */
const NOT_KEPT = 'Not all of your photos are saved: make room on the phone, and leave this page open '
  + 'until they are.';

/** Why there is not both a sensor and a camera. */
interface Missing {
  /** What to say, or null where the page was left while it waited, which is no failure. */
  line: string | null;
  /** Whether another press could find both. */
  again: boolean;
}

export function createSession(ports: SessionPorts): Session {
  const { core, motion, camera, loop, ui } = ports;
  const labels = { start: ui.start.textContent ?? '', resume: ui.resume.textContent ?? '' };
  let waiting: Waiting = { resume: null, question: null };
  /** The running session's, or null before there is one. */
  let plan: CapturePlan | null = null;
  /** Why a session is not capturing at the moment. */
  let resting: Ending | 'hidden' | null = null;
  let starting = false;
  let sensing = false;
  let hidden = false;
  /** The page went out of sight during a start, which stops the sensor that start is waiting for. */
  let leftWhileStarting = false;

  /** Says again what is said of a capture at rest, which changes with its photos. */
  let atRest = () => {};
  const stage = (line: string) => {
    atRest = () => {};
    ui.stage.textContent = line;
  };
  /** Says why nothing is being captured, and then `kept`, or that some of the photos are not. */
  const stageAtRest = (line: string, kept: string) => {
    atRest = () => { ui.stage.textContent = `${line} ${ports.photosKept() ? kept : NOT_KEPT}`; };
    atRest();
  };

  /** Puts these buttons up, in these words, and takes the others down. */
  const put = (offered: Partial<Record<Button, string>>) => {
    for (const name of ['start', 'resume'] as const) {
      const words = offered[name];
      ui[name].hidden = words === undefined;
      ui[name].disabled = false;
      if (words !== undefined) ui[name].textContent = words;
    }
  };

  /** What was offered at load, after a start that came to nothing. */
  const offerAgain = (pressed?: Button) => {
    put({
      start: pressed === 'start' ? TRY_AGAIN : labels.start,
      ...(waiting.resume !== null && {
        resume: pressed === 'resume' ? TRY_AGAIN : labels.resume,
      }),
    });
  };

  const switchOff = () => {
    camera.close();
    void motion.stop();
    // A sensor that never ran keeps the reason that is shown for it.
    if (sensing) ui.motion.textContent = 'off';
    sensing = false;
  };

  /** Ends a start that no press can mend. */
  const giveUp = (line: string) => {
    switchOff();
    stage(line);
    put({});
  };

  const rest = (why: Ending | 'hidden') => {
    resting = why;
    loop.stop();
    switchOff();
  };

  /** `slow` is a sensor that has not answered, which a laptop's and one that is waking up look like. */
  const noSensor = (detail: string, slow = false): Missing => {
    ui.motion.textContent = `unavailable · ${detail}`;
    return {
      line: slow ? SENSOR_SILENT
        : describeFailure({ code: 'SensorUnavailable', component: 'MotionSensorAccess', detail }),
      again: slow,
    };
  };

  /**
   * Switches the sensor on and then the camera, or says why there are not both and leaves neither on.
   *
   * The sensor first: a device without one is not asked for its camera (ADR 0044), and a browser
   * takes the question about motion only during the press, which the first wait ends.
   */
  const switchOn = async (): Promise<Missing | null> => {
    const startingMotion = motion.start();
    const found = await motion.capabilities();
    const capability = found.ok ? found.value : 'unknown';
    if (capability === 'None') return noSensor('no motion sensors on this device');
    const started = await startingMotion;
    if (!started.ok) {
      const { code, detail } = started.status;
      return code === 'Cancelled' ? { line: null, again: true }
        : noSensor(detail || code, code === 'SensorUnavailable');
    }
    ports.tellMotion(capability);
    ports.showSensor(capability);
    sensing = true;

    const opened = await camera.open();
    if (opened.ok && camera.held()) return null;
    switchOff();
    return {
      line: opened.ok ? 'The camera was taken away before the capture could start.'
        : describeFailure(opened.status),
      again: true,
    };
  };

  /** Says why the core would not start a new capture. */
  const refused = ({ status }: { status: Status }): null => {
    const line = describeFailure(status);
    if (status.code === 'SensorUnavailable') giveUp(line);
    else {
      stage(line);
      offerAgain('start');
    }
    return null;
  };

  /** A new project with a session on it. */
  const startFresh = async (): Promise<ProjectId | null> => {
    const created = await core.createProject(`sphere ${new Date().toISOString().slice(0, 16)}`);
    if (!created.ok) return refused(created);
    const project = created.value;
    let begun: Result<SessionId> | null = null;
    try {
      begun = await core.begin(project, PLAN_SPEC);
    } finally {
      // Nobody waits: a project that stays is listed, and can be deleted there.
      if (begun === null || !begun.ok) core.deleteProject(project).catch(() => {});
    }
    return begun.ok ? project : refused(begun);
  };

  /** Picks a capture back up, or says why it could not and leaves a way on. */
  const pickUp = async (project: ProjectId): Promise<ProjectId | null> => {
    const resumed = await core.resume(project);
    if (resumed.ok) return project;
    const refusal = describeResumeRefusal(resumed.status);
    if (!refusal.offerAgain) waiting.resume = null;
    if (!refusal.offerFresh) giveUp(refusal.message);
    else {
      stage(refusal.message);
      offerAgain(refusal.offerAgain ? 'resume' : undefined);
    }
    return null;
  };

  const capturing = (how: string, over: CapturePlan) => {
    resting = null;
    stage(`${how} — ${over.nodes.length} cells planned`);
    put({});
  };

  /** A session, and the loop over its plan. */
  const begin = async (pressed: Button, resume: ProjectId | null) => {
    // Already on after a resume that the core refused.
    const missing = camera.held() ? null : await switchOn();
    if (missing !== null) {
      if (missing.line === null) offerAgain();
      else if (!missing.again) giveUp(missing.line);
      else {
        stage(missing.line);
        offerAgain(pressed);
      }
      return;
    }
    const project = resume === null ? await startFresh() : await pickUp(resume);
    if (project === null) return;
    const planned = await core.getPlan();
    if (!planned.ok) {
      giveUp(`${describeFailure(planned.status)} Reload to start again.`);
      return;
    }
    plan = planned.value;
    capturing(resume === null ? 'capturing' : 'resumed', plan);
    ports.openPanel(false);
    ports.began(project);
    loop.start(plan);
  };

  /** Captures again where the session left off. The core has kept it, so it is not asked. */
  const goOn = async () => {
    if (plan === null) return;
    const missing = await switchOn();
    if (missing === null) {
      capturing('capturing', plan);
      loop.goOn();
    } else if (missing.line === null) {
      // Goes on when the page is back, whatever stopped it before.
      resting = 'hidden';
    } else {
      stageAtRest(missing.line, KEPT);
      put({ resume: GO_ON });
      ports.openPanel(true);
    }
  };

  /** One start at a time, however many buttons are up. */
  const attempt = (pressed: Button, start: () => Promise<void>) => {
    if (starting) return;
    starting = true;
    ui.start.disabled = true;
    ui.resume.disabled = true;
    void start()
      .catch((cause: unknown) => {
        stage(`could not start: ${cause instanceof Error ? cause.message : String(cause)}`);
        if (plan === null) offerAgain(pressed);
        else {
          switchOff();
          put({ resume: GO_ON });
        }
      })
      .finally(() => {
        starting = false;
        if (!leftWhileStarting) return;
        leftWhileStarting = false;
        // A start that was refused has left the camera on for another try, and its sensor is off.
        if (plan === null) switchOff();
        else if (resting === null) rest('hidden');
        if (!hidden) comeBack();
      });
  };

  const comeBack = () => {
    if (resting === 'hidden') attempt('resume', goOn);
  };

  let askTimer: ReturnType<typeof setTimeout> | undefined;
  /** Says what a new capture would cost before it starts one, inside the press that answers. */
  const askThenStart = (start: () => void) => {
    if (starting) return;
    const question = ports.saving() ? waiting.question : askWhileNotSaving(waiting.question);
    if (question === null) {
      start();
      return;
    }
    const answered = () => { ui.ask.hidden = true; ui.offers.hidden = false; };
    ui.askText.textContent = question.text;
    ui.askGo.textContent = question.go;
    ui.askStay.textContent = question.stay;
    ui.askGo.onclick = () => { answered(); start(); };
    ui.askStay.onclick = () => { answered(); ui.start.focus(); };
    ui.offers.hidden = true;
    ui.ask.hidden = false;
    ui.askStay.focus();
    ui.askGo.disabled = true;
    clearTimeout(askTimer);
    askTimer = setTimeout(() => { ui.askGo.disabled = false; }, ASK_WAIT_MS);
  };

  return {
    offer(offered) {
      waiting = { ...offered };
      ui.start.onclick = () => askThenStart(() => attempt('start', () => begin('start', null)));
      ui.resume.onclick = () => attempt('resume', async () => {
        if (plan === null) return begin('resume', waiting.resume);
        await goOn();
        if (resting === null) ports.openPanel(false);
      });
      offerAgain();
    },

    ended(why) {
      rest(why);
      if (why === 'done') {
        stageAtRest('The sphere is complete.', 'You can build a preview of it now.');
      } else if (why === 'camera') {
        stageAtRest('The camera was taken away.', KEPT);
        put({ resume: GO_ON });
      } else {
        stage('The app stopped working. Reload the page to go on.');
      }
      ports.openPanel(true);
    },

    photosKeptChanged: () => atRest(),

    seen(visible) {
      hidden = !visible;
      if (starting) {
        if (!hidden) return;
        // The start hears of it as `Cancelled`, instead of taking a phone in a pocket for one that
        // has no sensor.
        leftWhileStarting = true;
        void motion.stop();
      } else if (!hidden) comeBack();
      else if (plan !== null && resting === null) rest('hidden');
      else switchOff();
    },

    grew(grown) {
      plan = grown;
      loop.replan(grown);
      if (resting === null || resting === 'core') return;
      if (hidden) resting = 'hidden';
      else attempt('resume', goOn);
    },
  };
}
