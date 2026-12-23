/**
 * Starting a capture and picking one back up, and what the page offers to press.
 *
 * The camera and the sensor are asked for inside the press, because iOS grants motion only to one.
 */
import type {
  CapturePlan, CapturePlanSpec, ProjectId, Result, SessionId,
} from '../../../../contracts/ts/contracts';
import type { CameraHold } from './camera-hold';
import type { CaptureLoop } from './capture-loop';
import { askWhileNotSaving, describeResumeRefusal, type StartQuestion } from './resume';
import { describeFailure } from './status';

export interface SessionElements {
  stage: Element;
  motion: Element;
  /** The buttons below, which the question takes the place of. */
  offers: HTMLElement;
  start: HTMLButtonElement;
  resume: HTMLButtonElement;
  /** The way on from a refused resume. */
  startFresh: HTMLButtonElement;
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
  };
  motion: {
    capabilities(): Promise<Result<string>>;
    start(): Promise<Result<void>>;
  };
  tellMotion(capability: string): void;
  /** Shows which sensor is running, and what the browser calls it. */
  showSensor(capability: string): void;
  camera: Pick<CameraHold, 'open' | 'held'>;
  loop: Pick<CaptureLoop, 'start'>;
  /** Whether this page's documents are being kept, which can stop at any time. */
  saving(): boolean;
  /** A session is under way on this project, and its loop is about to start. */
  began(project: ProjectId): void;
  /** Folds the panel: from here on the picture is the interface. */
  foldPanel(): void;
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
}

/** Zeros are for the core to fill in from the camera, and so is the sensor (ADR 0044). */
const PLAN_SPEC: CapturePlanSpec = {
  strategy: 'Rings', horizontalFovDeg: 0, verticalFovDeg: 0, overlapTarget: 0.3,
  acceptanceConeDeg: 4, coverPoles: true, motion: 'None',
};

/** The buttons change places under the finger, and the second tap of a double one must not erase. */
const ASK_WAIT_MS = 600;

export function createSession(ports: SessionPorts): Session {
  const { core, motion, camera, loop, ui } = ports;
  let waiting: Waiting = { resume: null, question: null };
  let starting = false;
  // A press after a refused resume uses the camera and the sensor the first one opened.
  let motionRunning = false;

  const stage = (line: string) => { ui.stage.textContent = line; };

  /** Puts back what was offered at load, after a start that ended with nothing running. */
  const offerAgain = () => {
    ui.startFresh.hidden = true;
    ui.start.hidden = false;
    ui.start.disabled = false;
    ui.resume.hidden = waiting.resume === null;
    ui.resume.disabled = false;
  };

  const run = (plan: CapturePlan | null) => {
    ui.startFresh.hidden = true;
    ui.resume.hidden = true;
    loop.start(plan, motionRunning);
  };

  /** A new project with a session on it, or null after saying why there is none. */
  const startFresh = async (): Promise<ProjectId | null> => {
    const created = await core.createProject(`sphere ${new Date().toISOString().slice(0, 16)}`);
    if (!created.ok) {
      stage(describeFailure(created.status));
      return null;
    }
    const begun = await core.begin(created.value, PLAN_SPEC);
    if (!begun.ok) {
      stage(describeFailure(begun.status));
      // The camera can go while the project is made, and then a press can fix it.
      if (camera.held()) run(null);
      else offerAgain();
      return null;
    }
    waiting = { resume: null, question: null };
    return created.value;
  };

  /** Picks a capture back up, or says why it could not and leaves a way on. */
  const pickUp = async (project: ProjectId): Promise<ProjectId | null> => {
    const resumed = await core.resume(project);
    if (resumed.ok) return project;
    const refusal = describeResumeRefusal(resumed.status);
    stage(refusal.message);
    ui.resume.hidden = !refusal.offerAgain;
    if (!refusal.offerAgain) waiting.resume = null;
    ui.startFresh.hidden = !refusal.offerFresh;
    return null;
  };

  /** A session on the camera and the sensor that are already running, then the loop over its plan. */
  const begin = async (resume: ProjectId | null) => {
    const project = resume === null ? await startFresh() : await pickUp(resume);
    if (project === null) return;
    const plan = await core.getPlan();
    if (!plan.ok) {
      stage(describeFailure(plan.status));
      run(null);
      return;
    }
    stage(`${resume === null ? 'capturing' : 'resumed'} — ${plan.value.nodes.length} cells planned`);
    ports.foldPanel();
    ports.began(project);
    run(plan.value);
  };

  /** Asks for the sensor and the camera, and begins once both are there. */
  const enable = async (resume: ProjectId | null) => {
    ui.start.disabled = true;
    ui.resume.disabled = true;

    // Before the first await, which ends the press as far as iOS is concerned, and answered after
    // the camera is.
    const startingMotion = motion.start();
    const detected = await motion.capabilities();
    if (detected.ok && detected.value === 'None') {
      // The core would refuse too, but only after the camera's permission had been asked for
      // (ADR 0044).
      const detail = 'no motion sensors on this device';
      ui.motion.textContent = `unavailable · ${detail}`;
      stage(describeFailure({
        code: 'SensorUnavailable', component: 'MotionSensorAccess', detail,
      }));
      // No press changes the answer, and no sensor appears without a reload.
      ui.start.hidden = true;
      ui.resume.hidden = true;
      return;
    }

    const opened = await camera.open();
    if (!opened.ok) stage(describeFailure(opened.status));

    const capability = await motion.capabilities();
    if (capability.ok) ports.tellMotion(capability.value);
    const started = await startingMotion;
    if (started.ok) {
      ports.showSensor(capability.ok ? capability.value : 'unknown');
    } else {
      // The core refuses a session without a sensor, and says so on the stage line (ADR 0044).
      ports.tellMotion('None');
      ui.motion.textContent = `unavailable · ${started.status.detail || started.status.code}`;
    }

    ui.start.hidden = true;
    ui.resume.hidden = true;
    motionRunning = started.ok;
    // Asked of the camera again, since it can have gone during the waits since it opened.
    if (opened.ok && camera.held()) {
      await begin(resume);
      return;
    }
    if (opened.ok) stage('the camera was taken away before the capture could start');
    offerAgain();
  };

  /** One start at a time, however many buttons are up. */
  const startOnce = (attempt: () => Promise<void>) => {
    if (starting) return;
    starting = true;
    void attempt()
      .catch((cause: unknown) => {
        stage(`could not start: ${cause instanceof Error ? cause.message : String(cause)}`);
        offerAgain();
      })
      .finally(() => { starting = false; });
  };

  let askTimer: ReturnType<typeof setTimeout> | undefined;
  /** Says what a new capture would cost before it starts one, inside the press that answers. */
  const askThenStart = (pressed: HTMLButtonElement, start: () => void) => {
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
    ui.askStay.onclick = () => { answered(); pressed.focus(); };
    ui.offers.hidden = true;
    ui.ask.hidden = false;
    ui.askStay.focus();
    ui.askGo.disabled = true;
    clearTimeout(askTimer);
    askTimer = setTimeout(() => { ui.askGo.disabled = false; }, ASK_WAIT_MS);
  };

  /** On the camera in hand, since the press that granted it is spent, or on a newly opened one. */
  const startOn = async (button: HTMLButtonElement, resume: ProjectId | null) => {
    button.disabled = true;
    try {
      await (camera.held() ? begin(resume) : enable(resume));
    } finally {
      button.disabled = false;
    }
  };

  return {
    offer(offered) {
      waiting = { ...offered };
      ui.resume.hidden = waiting.resume === null;
      ui.start.hidden = false;
      ui.start.onclick = () => askThenStart(ui.start, () => startOnce(() => enable(null)));
      ui.resume.onclick = () => {
        const { resume } = waiting;
        if (resume !== null) startOnce(() => startOn(ui.resume, resume));
      };
      ui.startFresh.onclick = () =>
        askThenStart(ui.startFresh, () => startOnce(() => startOn(ui.startFresh, null)));
      ui.start.disabled = false;
    },
  };
}
