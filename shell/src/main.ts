/**
 * The page: finds its elements, starts the core, and wires the browser's adapters, the clients and
 * the core to one another. What each of them does is theirs, and tested there.
 */
import type { RuntimeCapabilities, SphanoramaCore } from './bridge/core';
import { connectCore, type RemoteCore } from './bridge/remote-core';
import CoreWorker from './bridge/worker.ts?worker&inline';
import type { BuildId, CapturePlan, ProjectId } from '../../contracts/ts/contracts';
import { createCameraAccess } from './access/camera';
import { issuedAt } from './access/document-host';
import { canShareFiles, createHandOver } from './access/export';
import type { ExportedFile } from './access/export-host';
import { createBendMemory } from './access/compass-bends';
import { createMotionSensorAccess } from './access/motion';
import { createScreenWake } from './access/screen-wake';
import { coreReadsThisPagesMotion, flattenImuSamples } from './access/capture-host';
import { canvasDrawTarget, createFrameSender, fitWithin, GRAB_MAX_EDGE } from './access/preview-frame';
import { createStorageRoom } from './access/storage-room';
import { readStoredCapture } from './access/stored-capture';
import { toImuSample } from './access/orientation';
import { describeAttitude } from './clients/capture/attitude';
import { createBurstArmer } from './clients/capture/burst-armer';
import { createCameraHold } from './clients/capture/camera-hold';
import { createCaptureLoop, type CaptureLoop } from './clients/capture/capture-loop';
import { createGuidanceView } from './clients/capture/guidance-view';
import { photoStorage, startOffer } from './clients/capture/resume';
import { askForRoom, roomFor } from './clients/capture/room';
import { createSession, type Session } from './clients/capture/session';
import {
  CORE_FROM_ANOTHER_UPDATE,
  describeDeleteRefusal,
  formatCapabilities,
  panelToggleLabel,
} from './clients/capture/status';
import { createLibrary } from './clients/library/library';
import { saveRecording } from './clients/library/recording';
import { smallCopy } from './clients/library/small-copy';
import { captureNeedsCore, createBuildClient, yieldWhile } from './clients/panorama/build';
import { createExporter, sphereFileName } from './clients/panorama/export';
import { createQuestion } from './clients/question';
import { createReviewPanel, paintPreviewOnCanvas, type ReviewPanel } from './clients/review/panel';

const el = <T extends Element = HTMLElement>(id: string) => document.getElementById(id) as unknown as T;

/**
 * What the browser tests call the app by, past its buttons. A test asks for it before the page loads
 * (e2e/phone.mjs), so a person's page has nothing on `window`.
 */
const hasHooks = 'sphanoramaHooks' in window;
const offerHooks = (hooks: Record<string, unknown>) => {
  if (hasHooks) Object.assign(window, hooks);
};

const stage = el('stage');
/** Asked before a start, in place of its buttons. */
const question = createQuestion({
  instead: el('offers'),
  box: el('ask'),
  text: el('ask-text'),
  go: el('ask-go'),
  stay: el('ask-stay'),
});
/** How the compass was bent in each capture, so that it goes on facing as it did. */
const bends = createBendMemory(() => localStorage);
const coreCaps = el('core-caps');
const viewfinder = el<HTMLVideoElement>('viewfinder');

// `define` replaces the identifier at build time (see vite.config.mjs), and `vite dev` does not.
el('build').textContent = typeof __SPHANORAMA_BUILD__ === 'string' ? __SPHANORAMA_BUILD__ : 'unknown';

/*
 * The panel covers most of the picture, so it folds when a capture starts, and the user has it from
 * then until the capture stops (ADR 0028). Its button names the press, and `aria-expanded` the state.
 */
const panel = el('panel');
const panelToggle = el('panel-toggle');
/** Whether this page's documents are being kept. Until the boot it has not said otherwise. */
let saving = true;
/** Whether the running capture's photos are reaching the disk, which can fill up while the documents still fit. */
let photosKept = true;
function openPanel(open: boolean) {
  const folds = !open && panel.dataset.open === 'true';
  panel.dataset.open = String(open);
  panelToggle.setAttribute('aria-expanded', String(open));
  panelToggle.dataset.saving = String(saving && photosKept);
  panelToggle.textContent = panelToggleLabel(open, saving && photosKept);
  // Everything else that can be pressed is in the panel.
  if (folds) panelToggle.focus();
}
openPanel(true);
panelToggle.addEventListener('click', () => openPanel(panel.dataset.open !== 'true'));

/** What the capabilities row was last drawn from, or null where a failure has the row. */
let shownCapabilities: { capabilities: RuntimeCapabilities; canSpill: boolean } | null = null;
/**
 * Says whether documents are being kept in both places that say it: the capabilities row, and the
 * panel's button, which stays on screen when the row is folded away (ADR 0078, ADR 0079).
 */
function showSaving(now: boolean) {
  saving = now;
  if (shownCapabilities !== null) {
    coreCaps.textContent = formatCapabilities(
      shownCapabilities.capabilities,
      shownCapabilities.canSpill,
      saving,
    );
  }
  openPanel(panel.dataset.open === 'true');
}

/**
 * Starts the worker the core runs in (ADR 0019). The build puts its script into this one, to start it from a
 * blob: such a worker takes over this page's policy, which lets nothing be sent to another origin. One
 * started from its own address has only the policy that came with that file, and GitHub Pages sends none
 * (ADR 0100).
 */
function startCore() {
  // The build names the core's files by their content and writes the name into the page.
  return connectCore(new CoreWorker(), el<HTMLLinkElement>('core-module').href);
}

/**
 * The capture: the camera, the sensor, the loop over them, and what the page offers to press.
 * `list` is the captures there are, read again when the open one is another, or has stopped.
 */
function wireCapture(
  core: SphanoramaCore,
  remote: RemoteCore,
  list: { refresh(): void; count(): number; hold(held: boolean): void },
) {
  const device = createCameraAccess(navigator.mediaDevices);
  const motion = createMotionSensorAccess(window);
  const storage = createStorageRoom(navigator.storage);
  const screen = createScreenWake((navigator as { wakeLock?: WakeLock }).wakeLock);
  const sendPicture = createFrameSender(remote, canvasDrawTarget(document.createElement('canvas')));
  const locks = el('locks');
  const cameraState = el('camera-state');
  const motionState = el('motion-state');
  const orientation = el('orientation');

  const camera = createCameraHold(
    {
      ...device,
      // The size a frame is stored at, or a camera answers with the browser's default, a quarter of
      // the pixels. And 4:3, the sensor's own shape: 16:9 is that picture with its top and bottom
      // cut off, and needs a third more cells for the same sphere.
      open: () =>
        device.open({
          preferRearCamera: true,
          preferredWidth: GRAB_MAX_EDGE,
          preferredHeight: Math.round((GRAB_MAX_EDGE * 3) / 4),
        }),
    },
    remote,
    {
      show: (stream) => {
        viewfinder.srcObject = stream;
      },
      state: (line) => {
        cameraState.textContent = line;
      },
      locks: (line) => {
        locks.textContent = line;
      },
    },
  );
  remote.onCloseCamera(() => camera.close());
  remote.onReleaseLocks(() => camera.release());

  // The capability is the core's word and the source is the browser's, and it takes both to explain
  // a horizon that looks wrong (ADR 0017).
  let capability = 'unknown';
  // Every tick writes these two rows, and the browser lays the page out again for the same words too.
  const write = (row: Element, line: string) => {
    if (row.textContent !== line) row.textContent = line;
  };
  const showSensor = (lostReason = '') => {
    write(motionState, `${capability} · ${motion.source()}${lostReason ? ` · ${lostReason}` : ''}`);
  };

  /**
   * How large one is stored, by the last camera that said, since none is open while a capture is at rest.
   * Zero until one does, which needs no room.
   */
  let photo = { width: 0, height: 0 };
  const measurePhoto = () => {
    const { maxWidth, maxHeight } = device.capabilities();
    if (maxWidth > 0 && maxHeight > 0) photo = fitWithin(maxWidth, maxHeight, GRAB_MAX_EDGE);
  };

  const callFailed = (reason: string) => {
    el('facade').textContent = `call failed: ${reason}`;
  };

  const view = createGuidanceView(
    {
      line: el('guidance'),
      aimOff: el('aim-off'),
      reticle: el('reticle'),
      horizon: el('horizon-group'),
      cells: el('cell-layer'),
      arrow: el('target-arrow'),
      picture: viewfinder,
    },
    () => performance.now(),
  );

  const armer = createBurstArmer({
    camera,
    arm: (node, burst) => core.captureSession.armBurst(node, burst),
    coreGone: () => loop.coreGone(),
    // An arm can be answered after its capture was closed.
    say: (line) => {
      if (session.current() !== null) view.say(line);
    },
    failed: callFailed,
  });

  let review: ReviewPanel | null = null;
  const loop: CaptureLoop = createCaptureLoop({
    core: core.captureSession,
    drain: () => motion.drain(),
    pushMotion: (samples) => remote.pushMotion(flattenImuSamples(samples.map(toImuSample))),
    pushFrame() {
      // The viewfinder keeps the last picture of a camera that sends none, and the core would take it for
      // a new one. Without any it drops the burst.
      if (!camera.muted()) sendPicture(viewfinder);
    },
    cameraTakenAway: () => camera.takenAway(),
    armer,
    view,
    showAttitude: (attitude) => write(orientation, describeAttitude(attitude)),
    showSensor,
    showCoverage(plan, coverage) {
      // As often as the core writes the capture: a tab that is killed is not told.
      bends.save();
      review?.show(plan, coverage);
    },
    showPhotosKept(kept) {
      if (kept === photosKept) return;
      photosKept = kept;
      openPanel(panel.dataset.open === 'true');
      session.savingChanged();
    },
    keepScreenOn: (on) => screen.keepOn(on),
    failed: callFailed,
    ended(why) {
      session.ended(why);
      list.refresh();
    },
    clock: {
      now: () => performance.now(),
      frame: (run) => {
        requestAnimationFrame(run);
      },
      later: (run, ms) => {
        setTimeout(run, ms);
      },
    },
  });

  const { buildFor, endBuild } = wireBuild(
    core,
    remote,
    () => loop.canFill(),
    (plan) => session.grew(plan),
    () => captureNeedsCore({ stopped: !loop.running(), saving: loop.saving(), ...armer.state() }),
  );

  const emptyGuidance = () => view.write('');
  const session = createSession({
    core: {
      createProject: (title) => core.project.create(title),
      begin: (project, spec) => core.captureSession.begin(project, spec),
      resume: (project) => core.captureSession.resume(project),
      getPlan: () => core.captureSession.getPlan(),
      end: () => core.captureSession.end(),
      deleteProject: (project) => core.project.delete(project),
    },
    motion: {
      capabilities: () => motion.capabilities(),
      start: (capture) => motion.start(60, bends.open(capture)),
      stop() {
        bends.save();
        return motion.stop();
      },
    },
    tellMotion: (found) => remote.setMotion(found),
    showSensor(found) {
      capability = found;
      showSensor();
    },
    camera,
    loop,
    saving: () => saving,
    photos: () => (photosKept || !remote.canSpill() ? photoStorage(remote) : 'refused'),
    async shortOfRoom(plan) {
      measurePhoto();
      const needed = roomFor(plan, photo, shownCapabilities?.capabilities.photoBytesPerMegapixel ?? 0);
      return askForRoom(needed, await storage.free(), list.count());
    },
    keepStorage: () => storage.keep(),
    began(project) {
      bends.belongsTo(project);
      measurePhoto();
      review = createReviewPanel(
        {
          panel: el('review'),
          map: el('coverage-map'),
          stripHeading: el('strip-heading'),
          retake: el('retake'),
          strip: el('strip'),
        },
        {
          candidates: (node) => core.captureSession.candidates(node),
          candidatePreview: (node, candidate, maxEdge) =>
            core.captureSession.candidatePreview(node, candidate, maxEdge),
          setSelection: (node, candidate) => core.project.setSelection(project, node, candidate),
          selection: (node) => core.project.getSelection(project, node),
          async retake(node) {
            const asked = await core.captureSession.requestRetake(node, false);
            if (asked.ok) session.retake(node);
            return asked;
          },
        },
        paintPreviewOnCanvas,
      );
      buildFor(project);
      list.refresh();
    },
    async leaving() {
      review?.close();
      review = null;
      await endBuild();
    },
    left() {
      photosKept = true;
      emptyGuidance();
      openPanel(true);
      list.refresh();
    },
    openPanel,
    emptyGuidance,
    starting: (now) => list.hold(now),
    pause: () =>
      new Promise((resolve) => {
        setTimeout(resolve, 50);
      }),
    question,
    ui: { stage, motion: motionState, start: el('enable'), resume: el('resume') },
  });

  offerHooks({
    sphanoramaCameraCapabilities: () => device.capabilities(),
    sphanoramaCapture: () => loop.capture(),
  });
  return session;
}

/** The build of the open capture, which goes when its session does. */
function wireBuild(
  core: SphanoramaCore,
  remote: RemoteCore,
  canFill: () => boolean,
  filled: (plan: CapturePlan) => void,
  captureBusy: () => boolean,
) {
  const calm = yieldWhile(captureBusy);
  let project: ProjectId | null = null;
  const shares = canShareFiles();
  remote.setCanShare(shares);
  let received: ExportedFile | null = null;
  remote.onFile((file) => {
    received = file;
  });
  const exporter = createExporter(
    {
      box: el('build-keep'),
      button: el<HTMLButtonElement>('build-save'),
      note: el('build-save-note'),
    },
    async (build) => {
      await calm();
      const panorama = await core.panoramaBuild.panorama(build);
      if (!panorama.ok) return panorama;
      const written = await core.project.export(panorama.value, {
        encode: {
          format: 'Jpeg',
          quality: 92,
          attachGPanoXmp: true,
          fullPanoWidth: 0,
          fullPanoHeight: 0,
        },
        filename: sphereFileName(issuedAt(project!)),
        share: true,
      });
      if (!written.ok) return written;
      // It comes before the answer to the call that wrote it.
      const file = received!;
      received = null;
      return { ok: true, value: { name: file.name, handOver: createHandOver(file) } };
    },
    shares,
  );
  const ui = {
    button: el<HTMLButtonElement>('build-button'),
    status: el('build-status'),
    progress: el<HTMLProgressElement>('build-progress'),
    canvas: el<HTMLCanvasElement>('build-canvas'),
    fill: el<HTMLButtonElement>('build-fill'),
    keep: exporter,
  };
  const nothingBuilt = ui.status.textContent;
  /** The core's one build, running or finished. */
  let latest: BuildId | null = null;
  /** Settles when the client has drawn the last thing it will of what was pressed. */
  let drawn: Promise<void> = Promise.resolve();
  let closing = false;
  const cancel = async () => {
    // One the core will not let go of is retried by the next start.
    if (latest !== null) await core.panoramaBuild.cancel(latest).catch(() => {});
    latest = null;
  };
  return {
    buildFor(opened: ProjectId) {
      project = opened;
      const client = createBuildClient(
        ui,
        {
          // The widest preview the core draws: 8 MB of RGBA, held several times over while it crosses
          // (ADR 0071). The other fields have one value each that the core builds, and it refuses the rest.
          async start() {
            const started = await core.panoramaBuild.start(opened, {
              tier: 'Preview',
              projection: 'Equirectangular',
              outputWidth: 2048,
              ghostAware: false,
            });
            if (started.ok) latest = started.value;
            return started;
          },
          async poll(build) {
            // A cancelled build is not found, and so the client asks no further.
            if (closing) await cancel();
            return core.panoramaBuild.poll(build);
          },
          preview: (build) => core.panoramaBuild.panoramaPreview(build),
          gaps: (build) => core.panoramaBuild.gaps(build),
          fill: (found) => core.captureSession.fillGaps(found),
        },
        paintPreviewOnCanvas,
        calm,
        filled,
        canFill,
      );
      ui.button.onclick = () => {
        drawn = client.build();
      };
      ui.fill.onclick = () => {
        drawn = client.fill();
      };
    },
    async endBuild() {
      ui.button.onclick = null;
      ui.fill.onclick = null;
      closing = true;
      await drawn;
      // Not before: a build that was at its last step has only now put its picture up.
      exporter.withdraw();
      await cancel();
      closing = false;
      delete ui.status.dataset.build;
      ui.status.textContent = nothingBuilt;
      ui.progress.value = 0;
    },
  };
}

/** The list of captures, and the presses that follow from it. */
function wireLibrary(core: SphanoramaCore, remote: RemoteCore, session: Session) {
  /**
   * Reads what is stored and puts up what can be done with it (ADR 0036). `say` is to say so as well, where
   * nothing is open.
   */
  let count = 0;
  const read = async (say: boolean) => {
    const listed = await core.project.list();
    count = listed.ok ? listed.value.length : 0;
    const storageError = remote.storageError();
    session.offer(startOffer(listed, storageError, photoStorage(remote)), say);
    library.show(listed.ok ? listed.value : [], session.current());
    return listed;
  };
  const library = createLibrary(
    { section: el('library'), heading: el('library-heading'), list: el('library-list') },
    {
      open: (project, from) => session.open(project, from),
      async remove(project) {
        try {
          if (!(await session.release(project))) return;
          const removed = await core.project.delete(project);
          if (removed.ok) bends.forget(project);
          await read(removed.ok);
          // What was asked before a start may have been about this one, or the room it took.
          if (removed.ok) question.drop();
          else session.tell(describeDeleteRefusal(removed.status));
        } catch (cause) {
          session.tell(`That capture was not deleted: ${String(cause)}.`);
        }
      },
      leaveFocus: () => (el('enable').hidden ? panelToggle : el('enable')).focus(),
      // For a developer: `?record` in the address, or `?record=small` (docs/05 §5.6).
      ...(new URLSearchParams(location.search).has('record') && {
        record(project: ProjectId) {
          const small = new URLSearchParams(location.search).get('record') === 'small';
          remote
            .flush()
            .then(() => readStoredCapture(project))
            .then((stored) => (small ? smallCopy(stored) : stored))
            .then((stored) => {
              stage.textContent = saveRecording(project, stored);
            })
            .catch((cause) => {
              stage.textContent = `That capture was not saved: ${String(cause)}`;
            });
        },
      }),
    },
  );
  return {
    read,
    count: () => count,
    hold: (held: boolean) => library.hold(held),
    /** After something changed. A core that is gone lists nothing, and is reported elsewhere. */
    refresh() {
      read(false).catch(() => library.show([], null));
    },
  };
}

/** Says why there is no core to work with, and marks which of the two it is for whoever waits to know. */
function noCore(why: 'failed' | 'refused', line: string) {
  stage.dataset.core = why;
  stage.textContent = line;
}

async function main() {
  try {
    const { core, remote } = await startCore();
    let library: ReturnType<typeof wireLibrary> | null = null;
    const list = {
      refresh: () => library?.refresh(),
      count: () => library?.count() ?? 0,
      hold: (held: boolean) => library?.hold(held),
    };
    const session = wireCapture(core, remote, list);

    // On the way out, because a phone drops a background tab without warning. On the way back too:
    // whoever left to free some space should see saving resume now, not at the next retry.
    // Nobody waits for the answer: a failed save is on screen already, and a core that is gone has
    // nothing left to write.
    const flush = () => {
      remote.flush().catch(() => {});
    };
    const seen = (visible: boolean) => {
      session.seen(visible);
      flush();
      // Another tab may have captured or deleted since.
      if (visible) list.refresh();
    };
    document.addEventListener('visibilitychange', () => {
      seen(document.visibilityState === 'visible');
    });
    // Not every browser sends the event above to a page that is being left or restored.
    window.addEventListener('pagehide', () => seen(false));
    window.addEventListener('pageshow', (event) => {
      if (event.persisted) seen(true);
    });

    shownCapabilities = {
      capabilities: await core.capabilities({
        hardwareConcurrency: navigator.hardwareConcurrency ?? 1,
        crossOriginIsolated: self.crossOriginIsolated,
      }),
      canSpill: remote.canSpill(),
    };
    const storageError = remote.storageError();
    showSaving(storageError === null);
    // A store that loaded can stop saving in the middle of a capture, and one that did not load
    // never starts (ADR 0079).
    remote.onPersistChange((failing) => {
      showSaving(storageError === null && failing === null);
      session.savingChanged();
    });
    offerHooks({ sphanoramaCore: core, sphanoramaHost: { flush: () => remote.flush() } });

    // Known from the boot, so nothing is asked of a core that this page would misread, and nothing
    // is offered: its own refusal would come after the camera was opened (ADR 0074).
    if (core.sameContracts() && coreReadsThisPagesMotion(core.motionSampleLayout())) {
      library = wireLibrary(core, remote, session);
      const listed = await library.read(true);
      // How many methods and projects the core has: a call that went there and back. An empty listing
      // from a store that would not load is not a count of nothing (ADR 0078).
      el('facade').textContent = !listed.ok
        ? `call failed: ${listed.status.code}`
        : storageError !== null
          ? `${core.methods().length} methods · projects not loaded`
          : `${core.methods().length} methods · ${listed.value.length} projects`;
      // Its counts are as old as the last look at it.
      panelToggle.addEventListener('click', () => {
        if (panel.dataset.open === 'true') list.refresh();
      });
    } else {
      el('enable').hidden = true;
      noCore('refused', CORE_FROM_ANOTHER_UPDATE);
    }
  } catch (cause) {
    // The worker, the module inside it or the document store: the detail says which.
    noCore('failed', 'The core failed to load.');
    // The row is the failure's now, and a later push about saving must not redraw it.
    shownCapabilities = null;
    coreCaps.textContent = String(cause);
    el<HTMLButtonElement>('enable').disabled = true;
  }

  if ('serviceWorker' in navigator && import.meta.env.PROD) {
    // Working offline is a bonus, so a registration that fails stops nothing.
    navigator.serviceWorker.register(`${import.meta.env.BASE_URL}sw.js`).catch(() => {});
  }
}

void main();
