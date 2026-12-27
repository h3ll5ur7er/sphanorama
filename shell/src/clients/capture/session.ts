/**
 * Starting a capture, picking one back up, and turning the phone's camera and sensor off whenever
 * nothing is being captured.
 *
 * What can be pressed and what is switched on are decided in one place, so that a page with nothing
 * to press never keeps the camera running behind it.
 */
import type {
  CapturePlan,
  CapturePlanSpec,
  NodeId,
  ProjectId,
  Result,
  SessionId,
  Status,
} from '../../../../contracts/ts/contracts';
import type { Asking, Question } from '../question';
import type { CameraHold } from './camera-hold';
import type { CaptureLoop, Ending } from './capture-loop';
import { askWhileNotSaving, describeResumeRefusal, type PhotoStorage } from './resume';
import { describeCameraRefusal, describeFailure, describeMotionRefusal, NO_MOTION_SENSOR } from './status';

export interface SessionElements {
  /** Its `data-session` says what its line does, as an `Open`, to whoever waits for that. */
  stage: HTMLElement;
  motion: Element;
  start: HTMLButtonElement;
  /** Also the way on in a capture that had to stop. */
  resume: HTMLButtonElement;
}

/** To files, or nowhere but this page's memory, or to files that a full disk refuses for now. */
type Photos = PhotoStorage | 'refused';

export interface SessionPorts {
  core: {
    createProject(title: string): Promise<Result<ProjectId>>;
    begin(project: ProjectId, spec: CapturePlanSpec): Promise<Result<SessionId>>;
    resume(project: ProjectId): Promise<Result<SessionId>>;
    getPlan(): Promise<Result<CapturePlan>>;
    end(): Promise<Result<void>>;
    deleteProject(project: ProjectId): Promise<Result<void>>;
  };
  motion: {
    capabilities(): Promise<Result<string>>;
    /**
     * Answers on the first reading, or that there is no sensor, or `Cancelled` if stopped first. For a
     * capture that goes on, so that its directions stay what they were, or for a new one.
     */
    start(capture: ProjectId | null): Promise<Result<void>>;
    stop(): Promise<Result<void>>;
  };
  tellMotion(capability: string): void;
  /** Shows which sensor is running, and what the browser calls it. */
  showSensor(capability: string): void;
  camera: Pick<CameraHold, 'open' | 'held' | 'close'>;
  loop: Pick<CaptureLoop, 'start' | 'goOn' | 'stop' | 'replan' | 'leadTo' | 'saving'>;
  /** Whether this page's documents are being kept, which can stop at any time. */
  saving(): boolean;
  /** Where the open capture's photos go now. */
  photos(): Photos;
  /** What to ask before a new capture of this plan, where there is no room for all of it. */
  shortOfRoom(plan: CapturePlan): Promise<Question | null>;
  /** Asks the browser not to clear what is stored. */
  keepStorage(): void;
  /** A session is under way on this project, and its loop is about to start. */
  began(project: ProjectId): void;
  /** The session is about to end: takes it off the page, and settles once nothing here uses it. */
  leaving(): Promise<void>;
  /** The session has ended, and the page has none. */
  left(): void;
  /** The panel is folded while the picture is the interface, and open when there is something to press. */
  openPanel(open: boolean): void;
  /** Takes away the line that says what to do with the phone. */
  emptyGuidance(): void;
  /** Whether a capture is starting. Whatever else would start one does nothing until that is over. */
  starting(now: boolean): void;
  /** Asks in place of the two buttons. */
  question: Asking;
  /** Resolves a moment later. */
  pause(): Promise<void>;
  ui: SessionElements;
}

export interface Waiting {
  /** The capture that can be picked back up. */
  resume: ProjectId | null;
  /** What a new one has to be asked first. */
  question: Question | null;
  /** Says which presses these are. */
  message: string;
}

export interface Session {
  /**
   * Puts up what can be started, where nothing is. The buttons do nothing before the first of these.
   * `say` is to put its message on the stage line too, whatever is there, or what the open capture waits
   * for.
   */
  offer(waiting: Waiting, say?: boolean): void;
  /** Says what came of something that was asked of another capture. */
  tell(line: string): void;
  /** Goes on with this capture, in place of the one that is open. Called in a press, of `from`. */
  open(project: ProjectId, from?: HTMLElement): void;
  /** The project whose session is open. */
  current(): ProjectId | null;
  /** Ends the session if it is this project's, and says whether the project is free of it. */
  release(project: ProjectId): Promise<boolean>;
  /** The loop ended by itself. */
  ended(why: Ending): void;
  /** The photos or the documents began to reach the disk, or stopped. */
  savingChanged(): void;
  /** The page went out of sight, or came back. */
  seen(visible: boolean): void;
  /** The plan has new cells, so there is something to capture again. */
  grew(plan: CapturePlan): void;
  /** This cell of the plan is to be captured once more. */
  retake(node: NodeId): void;
}

type Button = 'start' | 'resume';

/** Whether a capture is open, and whether it is being captured: a new one, or one picked back up. */
type Open = 'none' | 'capturing' | 'resumed' | 'resting';

/** Zeros are for the core to fill in from the camera, and so is the sensor (ADR 0044). */
const PLAN_SPEC: CapturePlanSpec = {
  strategy: 'Rings',
  horizontalFovDeg: 0,
  verticalFovDeg: 0,
  overlapTarget: 0.3,
  acceptanceConeDeg: 4,
  coverPoles: true,
  motion: 'None',
};

/** Asked before the session is left whose photos are in this page's memory and nowhere else. */
const leaveUnsaved = (text: string): Question => ({ text, go: 'Leave it anyway', stay: 'Stay with it' });
const LEAVE_UNSAVED: Partial<Record<Photos, Question>> = {
  refused: leaveUnsaved(
    'Not all photos of the open capture are saved, and the rest are lost if you ' +
      'leave it. Make room on the phone first.',
  ),
  none: leaveUnsaved(
    'This browser cannot keep photos, so those of the open capture are lost if you leave it.',
  ),
};

/** Said beside whatever came of leaving a session that could not write everything down. */
const LOST_SOME = 'Some photos of the last capture could not be saved.';

const TRY_AGAIN = 'Try again';
const GO_ON = 'Go on';
const KEPT = 'What you captured is kept.';
/** The page has to stay, because these photos are in its memory and nowhere else. */
const NOT_KEPT: Partial<Record<Photos, string>> = {
  refused:
    'Not all of your photos are saved: make room on the phone, and leave this page open until they are.',
  none:
    'This browser cannot keep your photos: leave this page open until you have built a preview and ' +
    'saved it.',
};
/** What names the photos is not being written down, and a photo that nothing names is not found again. */
const NOT_SAVING = 'The page is not saving right now: what you captured last may be lost when you close it.';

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
  let waiting: Waiting = { resume: null, question: null, message: '' };
  /** Whose session the core has open. */
  let project: ProjectId | null = null;
  /** That session's, or null where it could not be read. */
  let plan: CapturePlan | null = null;
  /** The same as it was laid, so without the cells that a fill adds. A new capture gets one like it. */
  let laid: CapturePlan | null = null;
  /** Why a session is not capturing at the moment. */
  let resting: Ending | 'hidden' | null = null;
  let starting = false;
  /** Settles when what is starting has started, or has not. */
  let underWay: Promise<void> = Promise.resolve();
  /** Why nothing can start before a reload, or null where something can. */
  let stuck: string | null = null;
  let sensing = false;
  /** Whose directions the sensors were last started with. */
  let facing: ProjectId | null = null;
  let hidden = false;
  /** The page went out of sight during a start, which stops the sensor that start is waiting for. */
  let leftWhileStarting = false;

  /** Says again what is said of a capture at rest, which changes with what reaches the disk. */
  let atRest = () => {};
  const write = (line: string, open: Open = project === null ? 'none' : 'resting') => {
    ui.stage.dataset.session = open;
    ui.stage.textContent = line;
  };
  const stage = (line: string, open?: Open) => {
    atRest = () => {};
    write(line, open);
  };
  /** Says why nothing is being captured, and then `kept`, or that not everything is. */
  const stageAtRest = (line: string, kept: string) => {
    atRest = () => {
      write(`${line} ${NOT_KEPT[ports.photos()] ?? (ports.saving() ? kept : NOT_SAVING)}`);
    };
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

  /** The ways on from a capture that had to stop. */
  const offerToGoOn = () => put({ resume: GO_ON, start: labels.start });

  /** What can be started where nothing is, after `pressed` came to nothing. */
  const offerAgain = (pressed: Button | null = null) => {
    if (stuck !== null) {
      put({});
      return;
    }
    put({
      start: pressed === 'start' ? TRY_AGAIN : labels.start,
      ...(waiting.resume !== null && {
        resume: pressed === 'resume' ? TRY_AGAIN : labels.resume,
      }),
    });
  };

  /** Says what is offered, or why nothing is. */
  const sayOffer = () => {
    const line = stuck ?? waiting.message;
    // Written again, a line is read out again.
    if (ui.stage.textContent !== line) stage(line);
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
    stuck = line;
    switchOff();
    stage(line);
    put({});
  };

  const rest = (why: Ending | 'hidden') => {
    resting = why;
    loop.stop();
    switchOff();
  };

  /** `why` is for Diagnostics, `line` for the person. */
  const noSensor = (why: string, line: string, again = false): Missing => {
    ui.motion.textContent = `unavailable · ${why}`;
    return { line, again };
  };

  /**
   * Switches the sensor on and then the camera, or says why there are not both and leaves neither on.
   *
   * The sensor first: a device without one is not asked for its camera (ADR 0044), and a browser
   * takes the question about motion only during the press, which the first wait ends.
   */
  const switchOn = async (capture: ProjectId | null): Promise<Missing | null> => {
    const startingMotion = motion.start(capture);
    facing = capture;
    const found = await motion.capabilities();
    const capability = found.ok ? found.value : 'unknown';
    if (capability === 'None') {
      return noSensor('no motion sensors on this device', NO_MOTION_SENSOR);
    }
    const started = await startingMotion;
    if (!started.ok) {
      const { code, detail } = started.status;
      if (code === 'Cancelled') return { line: null, again: true };
      return noSensor(detail || code, describeMotionRefusal(started.status), code === 'SensorUnavailable');
    }
    ports.tellMotion(capability);
    ports.showSensor(capability);
    sensing = true;

    const opened = await camera.open();
    if (opened.ok && camera.held()) return null;
    switchOff();
    return {
      line: opened.ok
        ? 'The camera was taken away before the capture could start.'
        : describeCameraRefusal(opened.status),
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
    // Named by when it was made, as whoever holds the phone would say it: the list shows nothing else.
    const created = await core.createProject(
      new Date().toLocaleString([], { dateStyle: 'medium', timeStyle: 'short' }),
    );
    if (!created.ok) return refused(created);
    const made = created.value;
    let begun: Result<SessionId> | null = null;
    try {
      begun = await core.begin(made, PLAN_SPEC);
    } finally {
      // Nobody waits: a project that stays is listed, and can be deleted there.
      if (begun === null || !begun.ok) core.deleteProject(made).catch(() => {});
    }
    return begun.ok ? made : refused(begun);
  };

  /** Picks a capture back up, or says why it could not and leaves a way on. */
  const pickUp = async (stored: ProjectId, pressed: Button | null): Promise<ProjectId | null> => {
    const resumed = await core.resume(stored);
    if (resumed.ok) return stored;
    const refusal = describeResumeRefusal(resumed.status);
    if (!refusal.offerAgain && stored === waiting.resume) waiting.resume = null;
    if (!refusal.offerFresh) giveUp(refusal.message);
    else {
      stage(refusal.message);
      offerAgain(refusal.offerAgain ? pressed : null);
    }
    return null;
  };

  const capturing = (how: 'capturing' | 'resumed', over: CapturePlan) => {
    resting = null;
    stuck = null;
    stage(`${how} — ${over.nodes.length} cells planned`, how);
    put({});
  };

  // The disk can have filled up before the answer, and an open capture then has photos to lose.
  const askAboutRoom = (short: Question) =>
    ports.question.ask(
      short,
      () => askFirst(null, ui.start, () => change('start', null, true)),
      () => ui.start.focus(),
    );

  /**
   * A session, and the loop over its plan. No `pressed` is a press in the list of captures, and `anyway`
   * a new capture that has been told that there is little room.
   */
  const begin = async (pressed: Button | null, resume: ProjectId | null, anyway: boolean) => {
    // Already on after a resume that the core refused, and facing as that capture does.
    if (camera.held() && resume !== null && resume !== facing) switchOff();
    const missing = camera.held() ? null : await switchOn(resume);
    if (missing !== null) {
      if (missing.line === null) {
        offerAgain();
        sayOffer();
      } else if (!missing.again) giveUp(missing.line);
      else {
        stage(missing.line);
        offerAgain(pressed);
      }
      return;
    }
    const begun = resume === null ? await startFresh() : await pickUp(resume, pressed);
    if (begun === null) return;
    project = begun;
    facing = begun;
    const planned = await core.getPlan();
    if (!planned.ok) {
      giveUp(`${describeFailure(planned.status)} Reload to start again.`);
      return;
    }
    // Only the core lays a plan, and only for a session, so this cannot be asked before one begins.
    const short = resume !== null || anyway ? null : await ports.shortOfRoom(planned.value);
    if (short !== null) {
      // Nothing is open and nothing is switched on until the answer, which may never come.
      switchOff();
      await core.end();
      project = null;
      await core.deleteProject(begun);
      offerAgain();
      sayOffer();
      askAboutRoom(short);
      return;
    }
    plan = planned.value;
    laid = plan;
    capturing(resume === null ? 'capturing' : 'resumed', plan);
    ports.openPanel(false);
    ports.began(begun);
    loop.start(plan);
  };

  /** Captures again where the session left off. The core has kept it, so it is not asked. */
  const goOn = async () => {
    if (plan === null) return;
    const missing = await switchOn(project);
    if (missing === null) {
      capturing('capturing', plan);
      loop.goOn();
    } else if (missing.line === null) {
      // Goes on when the page is back, whatever stopped it before.
      resting = 'hidden';
    } else {
      ports.emptyGuidance();
      stageAtRest(missing.line, KEPT);
      offerToGoOn();
      ports.openPanel(true);
    }
  };

  /**
   * Ends the session, once its last photos are on the disk or the disk has refused them. Whatever the
   * core answers, the session is over. Answers whether all of it is kept.
   */
  const leave = async (): Promise<boolean> => {
    rest('hidden');
    while (loop.saving()) await ports.pause();
    await ports.leaving();
    const ended = await core.end();
    project = null;
    plan = null;
    resting = null;
    atRest = () => {};
    // The line is written by whoever left. Until then it is about a capture that is over.
    ui.stage.dataset.session = 'none' satisfies Open;
    ports.left();
    return ended.ok;
  };

  /** One start at a time, however many buttons are up. */
  const attempt = (pressed: Button | null, start: () => Promise<void>) => {
    if (starting) return;
    starting = true;
    // Asked before this, it is about how things were.
    ports.question.drop();
    const focused = document.activeElement;
    ui.start.disabled = true;
    ui.resume.disabled = true;
    ports.starting(true);
    underWay = start()
      .catch((cause: unknown) => {
        stage(`could not start: ${cause instanceof Error ? cause.message : String(cause)}`);
        if (plan === null) offerAgain(pressed);
        else {
          ports.emptyGuidance();
          switchOff();
          offerToGoOn();
        }
      })
      .finally(() => {
        starting = false;
        ports.starting(false);
        // A browser takes the focus from a button that is disabled.
        if (focused instanceof HTMLElement && document.activeElement === document.body) focused.focus();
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

  /** Starts a new capture, or goes on with `resume`, in place of the one that is open. */
  const change = (pressed: Button | null, resume: ProjectId | null, anyway = false) => {
    attempt(pressed, async () => {
      const replaces = project !== null;
      if (replaces && laid !== null && resume === null && !anyway) {
        // Before the open one is touched, so that the answer can be no.
        const short = await ports.shortOfRoom(laid);
        if (short !== null) {
          ui.start.disabled = false;
          ui.resume.disabled = false;
          askAboutRoom(short);
          return;
        }
      }
      // Without a wait where there is nothing to leave: `begin` asks for the sensor inside the press.
      const kept = !replaces || (await leave());
      await begin(pressed, resume, anyway || replaces);
      if (!kept) ui.stage.textContent = `${ui.stage.textContent?.replace(/\.$/, '')}. ${LOST_SOME}`;
    });
    ports.keepStorage();
  };

  /** Says what a press would cost before it does it, and first what it would cost the open capture. */
  const askFirst = (question: Question | null, from: HTMLElement | undefined, go: () => void) => {
    if (starting) return;
    const asked = (project !== null && LEAVE_UNSAVED[ports.photos()]) || question;
    if (asked === null) go();
    else ports.question.ask(asked, go, () => from?.focus());
  };

  /** Captures over a plan that has cells to shoot again, which a session at rest wakes up for. */
  const captureMore = (over: CapturePlan, start: () => Promise<void>) => {
    plan = over;
    loop.replan(over);
    if (resting === null || resting === 'core') return;
    if (hidden) resting = 'hidden';
    else attempt('resume', start);
  };

  /** Goes on, and folds the panel where that worked. */
  const goOnAndFold = async () => {
    await goOn();
    if (resting === null) ports.openPanel(false);
  };

  return {
    offer(offered, say = false) {
      const shown = ui.stage.textContent === waiting.message;
      waiting = { ...offered };
      ui.start.onclick = () =>
        askFirst(
          ports.saving() ? waiting.question : askWhileNotSaving(waiting.question, project !== null),
          ui.start,
          () => change('start', null),
        );
      ui.resume.onclick = () => {
        if (project === null) {
          change('resume', waiting.resume);
          return;
        }
        attempt('resume', goOnAndFold);
      };
      if (starting) return;
      if (project !== null) {
        if (say) atRest();
        return;
      }
      offerAgain();
      if (say || shown) sayOffer();
    },

    tell: (line) => {
      ui.stage.textContent = stuck === null ? line : `${line} ${stuck}`;
    },

    open: (stored, from) => askFirst(null, from, () => change(null, stored)),

    current: () => project,

    async release(stored) {
      while (starting) await underWay;
      if (project === stored) {
        attempt(null, async () => {
          await leave();
        });
        await underWay;
        if (project === null) offerAgain();
      }
      return project !== stored;
    },

    ended(why) {
      rest(why);
      if (why === 'done') {
        stageAtRest('The sphere is complete.', 'You can build a preview of it now.');
        put({ start: labels.start });
      } else if (why === 'camera') {
        stageAtRest('The camera was taken away.', KEPT);
        offerToGoOn();
      } else {
        stage('The app stopped working. Reload the page to go on.');
      }
      ports.openPanel(true);
    },

    savingChanged: () => atRest(),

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

    grew: (grown) => captureMore(grown, goOn),

    retake(node) {
      if (plan === null) return;
      loop.leadTo(node);
      captureMore(plan, goOnAndFold);
      if (resting === null) ports.openPanel(false);
    },
  };
}
