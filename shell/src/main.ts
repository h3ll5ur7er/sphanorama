/**
 * The page: finds its elements, starts the core, and wires the browser's adapters, the clients and
 * the core to one another. What each of them does is theirs, and tested there.
 */
import type { RuntimeCapabilities, SphanoramaCore } from './bridge/core';
import { connectCore, type RemoteCore } from './bridge/remote-core';
import { type LockManagerLike, tierAccess, type TierAccess } from './bridge/tier-claim';
import type { CapturePlan, ProjectId, ProjectSummary, Result } from '../../contracts/ts/contracts';
import { createCameraAccess } from './access/camera';
import { createMotionSensorAccess } from './access/motion';
import { createScreenWake } from './access/screen-wake';
import { coreReadsThisPagesMotion, flattenImuSamples } from './access/capture-host';
import { canvasDrawTarget, createFrameGrabber, GRAB_MAX_EDGE } from './access/preview-frame';
import { toImuSample } from './access/orientation';
import { describeAttitude } from './clients/capture/attitude';
import { createBurstArmer } from './clients/capture/burst-armer';
import { createCameraHold } from './clients/capture/camera-hold';
import { createCaptureLoop, type CaptureLoop } from './clients/capture/capture-loop';
import { createGuidanceView } from './clients/capture/guidance-view';
import { photoStorage, startOffer } from './clients/capture/resume';
import { createSession } from './clients/capture/session';
import {
  CORE_FROM_ANOTHER_UPDATE, formatCapabilities, panelToggleLabel,
} from './clients/capture/status';
import {
  captureNeedsCore, createBuildClient, savePreview, yieldWhile,
} from './clients/panorama/build';
import {
  createReviewPanel, paintPreviewOnCanvas, type ReviewPanel,
} from './clients/review/panel';

const el = <T extends Element = HTMLElement>(id: string) =>
  document.getElementById(id) as unknown as T;

const stage = el('stage');
const coreCaps = el('core-caps');
const viewfinder = el<HTMLVideoElement>('viewfinder');

// `define` replaces the identifier at build time (see vite.config.mjs), and `vite dev` does not.
el('build').textContent =
  typeof __SPHANORAMA_BUILD__ === 'string' ? __SPHANORAMA_BUILD__ : 'unknown';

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
  panel.dataset.open = String(open);
  panelToggle.setAttribute('aria-expanded', String(open));
  panelToggle.textContent = panelToggleLabel(open, saving && photosKept);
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
      shownCapabilities.capabilities, shownCapabilities.canSpill, saving);
  }
  openPanel(panel.dataset.open === 'true');
}

/** Starts the worker the core runs in (ADR 0019). The page is the side that knows the base path. */
function startCore(tier: TierAccess) {
  const worker = new Worker(new URL('./bridge/worker.ts', import.meta.url), { type: 'module' });
  const base = new URL(import.meta.env.BASE_URL, location.href).href;
  return connectCore(worker, `${base}core/sphanorama-core.js`, tier);
}

/** The capture: the camera, the sensor, the loop over them, and what the page offers to press. */
function wireCapture(core: SphanoramaCore, remote: RemoteCore) {
  const device = createCameraAccess(navigator.mediaDevices);
  const motion = createMotionSensorAccess(window);
  const screen = createScreenWake((navigator as { wakeLock?: WakeLock }).wakeLock);
  // Drawing the viewfinder and reading it back is the only way from a <video> to bytes that works
  // in every browser (ADR 0021).
  const grabFrame = createFrameGrabber(canvasDrawTarget(document.createElement('canvas')));
  const locks = el('locks');
  const cameraState = el('camera-state');
  const motionState = el('motion-state');
  const orientation = el('orientation');

  const camera = createCameraHold(
    {
      ...device,
      // The size the grabber stores, or a camera answers with the browser's default, a quarter of
      // the pixels. And 4:3, the sensor's own shape: 16:9 is that picture with its top and bottom
      // cut off, and needs a third more cells for the same sphere.
      open: () => device.open({
        preferRearCamera: true,
        preferredWidth: GRAB_MAX_EDGE,
        preferredHeight: Math.round((GRAB_MAX_EDGE * 3) / 4),
      }),
    },
    remote,
    {
      show: (stream) => { viewfinder.srcObject = stream; },
      state: (line) => { cameraState.textContent = line; },
      locks: (line) => { locks.textContent = line; },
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

  const callFailed = (reason: string) => { el('facade').textContent = `call failed: ${reason}`; };

  const view = createGuidanceView({
    line: el('guidance'), aimOff: el('aim-off'), reticle: el('reticle'),
    horizon: el('horizon-group'), cells: el('cell-layer'), arrow: el('target-arrow'),
    picture: viewfinder,
  }, () => performance.now());

  const armer = createBurstArmer({
    camera,
    arm: (node, burst) => core.captureSession.armBurst(node, burst),
    coreGone: () => loop.coreGone(),
    say: (line) => view.say(line),
    failed: callFailed,
  });

  let review: ReviewPanel | null = null;
  const loop: CaptureLoop = createCaptureLoop({
    core: core.captureSession,
    drain: () => motion.drain(32),
    pushMotion: (samples) => remote.pushMotion(flattenImuSamples(samples.map(toImuSample))),
    pushFrame() {
      // The viewfinder keeps the last picture of a camera that sends none. The core drops the burst for
      // an empty frame, and would take that picture for a new one.
      const grabbed = camera.muted()
        ? { width: 0, height: 0, bytes: new Uint8Array() } : grabFrame(viewfinder);
      if (grabbed !== null) remote.pushFrame(grabbed);
    },
    cameraTakenAway: () => camera.takenAway(),
    armer,
    view,
    showAttitude: (attitude) => write(orientation, describeAttitude(attitude)),
    showSensor,
    showCoverage: (plan, coverage) => review?.show(plan, coverage),
    showPhotosKept(kept) {
      if (kept === photosKept) return;
      photosKept = kept;
      openPanel(panel.dataset.open === 'true');
      session.photosKeptChanged();
    },
    keepScreenOn: (on) => screen.keepOn(on),
    failed: callFailed,
    ended: (why) => session.ended(why),
    clock: {
      now: () => performance.now(),
      frame: (run) => { requestAnimationFrame(run); },
      later: (run, ms) => { setTimeout(run, ms); },
    },
  });

  const buildFor = wireBuild(core, () => loop.canFill(), (plan) => session.grew(plan),
    () => captureNeedsCore({ stopped: !loop.running(), saving: loop.saving(), ...armer.state() }));

  const session = createSession({
    core: {
      createProject: (title) => core.project.create(title),
      begin: (project, spec) => core.captureSession.begin(project, spec),
      resume: (project) => core.captureSession.resume(project),
      getPlan: () => core.captureSession.getPlan(),
    },
    motion: {
      capabilities: () => motion.capabilities(),
      start: () => motion.start(60),
      stop: () => motion.stop(),
    },
    tellMotion: (found) => remote.setMotion(found),
    showSensor(found) {
      capability = found;
      showSensor();
    },
    camera,
    loop,
    saving: () => saving,
    photosKept: () => photosKept,
    began(project) {
      review = createReviewPanel(
        {
          panel: el('review'), map: el('coverage-map'), stripHeading: el('strip-heading'),
          strip: el('strip'),
        },
        {
          candidates: (node) => core.captureSession.candidates(node),
          candidatePreview: (node, candidate, maxEdge) =>
            core.captureSession.candidatePreview(node, candidate, maxEdge),
          setSelection: (node, candidate) => core.project.setSelection(project, node, candidate),
          selection: (node) => core.project.getSelection(project, node),
        },
        paintPreviewOnCanvas);
      buildFor(project);
    },
    openPanel,
    ui: {
      stage, motion: motionState, offers: el('offers'), start: el('enable'), resume: el('resume'),
      ask: el('ask'), askText: el('ask-text'), askGo: el('ask-go'), askStay: el('ask-stay'),
    },
  });

  // For the browser tests, which drive a capture the way the loop does. The page reads none of it.
  Object.assign(window as unknown as Record<string, unknown>, {
    sphanoramaCameraCapabilities: () => device.capabilities(),
    sphanoramaCapture: () => loop.capture(),
  });
  return session;
}

/**
 * The build client, made for the first session and handed each later one's project. The core holds
 * one build, so the guard against a second has to outlive the session that started it.
 */
function wireBuild(core: SphanoramaCore, canFill: () => boolean,
                   filled: (plan: CapturePlan) => void, captureBusy: () => boolean) {
  let project: ProjectId | null = null;
  const ui = {
    button: el<HTMLButtonElement>('build-button'),
    status: el('build-status'),
    progress: el<HTMLProgressElement>('build-progress'),
    canvas: el<HTMLCanvasElement>('build-canvas'),
    fill: el<HTMLButtonElement>('build-fill'),
    keep: el('build-keep'),
  };
  el('build-save').onclick = () => { savePreview(ui.canvas, ui.status); };
  return (next: ProjectId) => {
    const first = project === null;
    project = next;
    if (!first) return;
    const client = createBuildClient(ui, {
      // The widest preview the core draws: 8 MB of RGBA, held several times over while it crosses
      // (ADR 0071). The other fields have one value each that the core builds, and it refuses the rest.
      start: () => core.panoramaBuild.start(project as ProjectId, {
        tier: 'Preview', projection: 'Equirectangular', outputWidth: 2048, ghostAware: false,
      }),
      poll: (build) => core.panoramaBuild.poll(build),
      preview: (build) => core.panoramaBuild.panoramaPreview(build),
      gaps: (build) => core.panoramaBuild.gaps(build),
      fill: (found) => core.captureSession.fillGaps(found),
    }, paintPreviewOnCanvas, yieldWhile(captureBusy), filled, canFill);
    ui.button.onclick = () => { void client.build(); };
    ui.fill.onclick = () => { void client.fill(); };
  };
}

/**
 * Lists the projects, which is what there may be to resume (ADR 0036), and shows the count beside
 * how many methods the core has: a call that went to the core and back.
 */
async function listProjects(core: SphanoramaCore,
                            storageError: string | null): Promise<Result<ProjectSummary[]>> {
  const listed = await core.project.list();
  // An empty listing from a store that would not load is not a count of nothing (ADR 0078).
  el('facade').textContent = !listed.ok
    ? `call failed: ${listed.status.code}`
    : storageError !== null
      ? `${core.methods().length} methods · projects not loaded`
      : `${core.methods().length} methods · ${listed.value.length} projects`;
  return listed;
}

async function main() {
  try {
    // First, because the right to the resident spill pair goes to whoever asks for it first once the
    // page this one replaced is gone (ADR 0063).
    const tier = await tierAccess({
      session: () => globalThis.sessionStorage,
      local: () => globalThis.localStorage,
      locks: (navigator as { locks?: LockManagerLike }).locks,
    });
    window.addEventListener('pagehide', () => tier.depart());
    window.addEventListener('pageshow', (event) => { if (event.persisted) tier.resume(); });
    const { core, remote } = await startCore(tier);
    const session = wireCapture(core, remote);

    // On the way out, because a phone drops a background tab without warning. On the way back too:
    // whoever left to free some space should see saving resume now, not at the next retry.
    // Nobody waits for the answer: a failed save is on screen already, and a core that is gone has
    // nothing left to write.
    const flush = () => { remote.flush().catch(() => {}); };
    const seen = (visible: boolean) => {
      session.seen(visible);
      flush();
    };
    document.addEventListener('visibilitychange', () => {
      seen(document.visibilityState === 'visible');
    });
    // Not every browser sends the event above to a page that is being left or restored.
    window.addEventListener('pagehide', () => seen(false));
    window.addEventListener('pageshow', (event) => { if (event.persisted) seen(true); });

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
    remote.onPersistChange((failing) => showSaving(storageError === null && failing === null));
    // For the browser tests, which drive the boundary directly.
    Object.assign(window as unknown as Record<string, unknown>, {
      sphanoramaCore: core,
      sphanoramaHost: { flush: () => remote.flush() },
    });

    // Known from the boot, so nothing is asked of a core that this page would misread, and nothing
    // is offered: its own refusal would come after the camera was opened (ADR 0074).
    if (core.sameContracts() && coreReadsThisPagesMotion(core.motionSampleLayout())) {
      const offer = startOffer(await listProjects(core, storageError), storageError,
                               photoStorage(remote));
      session.offer(offer);
      stage.textContent = offer.message;
    } else {
      el('enable').hidden = true;
      stage.textContent = CORE_FROM_ANOTHER_UPDATE;
    }
  } catch (cause) {
    // The worker, the module inside it or the document store: the detail says which.
    stage.textContent = 'The core failed to load.';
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
