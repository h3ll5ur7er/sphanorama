/**
 * The context the core runs in (ADR 0019).
 *
 * It holds the WASM module, the document host — IndexedDB works here, so that port came across
 * unchanged and ADR 0014 applies to it exactly as written — and the resident halves of the camera
 * and motion ports, which the page keeps fed because `getUserMedia` and `deviceorientation` are
 * page things.
 *
 * Nothing here decides anything. It is the composition root for this side of the boundary, and
 * the reason it exists is that `createSyncAccessHandle` is worker-only: a frame store that has to
 * fault a spilled frame back in synchronously cannot do it from the main thread.
 */
import { createCaptureHost } from '../access/capture-host';
import type { CaptureFiles } from '../access/capture-files';
import type { DocumentHost } from '../access/document-host';
import { createExportHost } from '../access/export-host';
import { createVideoFrameReader } from '../access/preview-frame';
import { loadCoreRuntime, type CoreRuntime } from './core';
import { CoreStopped } from './facade';
import type { FromWorker, ToWorker } from './protocol';
import { callWithFiles, openStores } from './stores';

const scope = self as unknown as {
  postMessage(message: FromWorker, transfer?: Transferable[]): void;
  onmessage: ((event: MessageEvent<ToWorker>) => void) | null;
};

const readVideoFrame = createVideoFrameReader();
const captureHost = createCaptureHost({
  readVideoFrame,
  // The stream lives on the page; all this side can do is ask. Posted rather than awaited,
  // because the C++ call that reached here is synchronous and has nowhere to wait (ADR 0019).
  onCloseCamera: () => scope.postMessage({ kind: 'closeCamera' }),
  // Same shape, same reason: applyConstraints needs the track, and the track is on the page.
  onReleaseCameraLocks: () => scope.postMessage({ kind: 'releaseLocks' }),
  onUnreadableFrame: () => scope.postMessage({ kind: 'unreadableFrame' }),
});

const exportHost = createExportHost(
  (file) => scope.postMessage({ kind: 'file', file }, [file.bytes.buffer]));

/** The call that a picture is sent for, straight before it. */
const TICK = 'CaptureSessionManager.onMotion';

let runtime: CoreRuntime | null = null;
let documents: DocumentHost | null = null;
let files: CaptureFiles | null = null;

function fail(seq: number, cause: unknown): void {
  scope.postMessage({ kind: 'failed', seq, detail: String(cause) });
}

/**
 * Ends this worker, since nothing may enter the module again. An uncaught error is how the page
 * learns that: it fails every call waiting on the worker, this one with them, and terminates it.
 *
 * What the core last wrote is saved first, because termination would take it. Not waited for
 * long: until the page hears, the call that stopped the core has no answer.
 */
async function stop(cause: CoreStopped): Promise<void> {
  await Promise.race([documents?.flush(), new Promise((done) => setTimeout(done, 1000))]);
  reportError(cause);
}

async function boot(seq: number, coreUrl: string): Promise<void> {
  // Before the module, because the core reads documents through a synchronous port and a store
  // that is still loading would answer "no such project" to a session it should resume.
  const stores = await openStores();
  ({ files, documents } = stores);
  stores.documents.onPersistChange((failing) => scope.postMessage({ kind: 'persisting', failing }));

  // Imported at runtime rather than bundled: the module is an artifact of the C++ build. The page
  // resolved the URL, because it is the side that knows the base path.
  const factory = (await import(/* @vite-ignore */ coreUrl)).default;
  const host = { ...documents, ...captureHost, ...exportHost };
  runtime = await loadCoreRuntime(async () => factory({ sphHost: host, sphSpill: files?.sink ?? null }));

  scope.postMessage({
    kind: 'booted', seq, methods: runtime.methods(), spill: files !== null,
    motionSampleLayout: runtime.motionSampleLayout(),
    sameContracts: runtime.sameContracts(),
    storageError: stores.documents.loadError(),
    readsVideoFrames: readVideoFrame !== null,
  });
}

scope.onmessage = (event: MessageEvent<ToWorker>) => {
  const message = event.data;
  void (async () => {
    try {
      switch (message.kind) {
        case 'boot':
          await boot(message.seq, message.coreUrl);
          return;

        case 'call': {
          const core = runtime;
          if (!core) throw new Error('the core is not loaded');
          const { method, args } = message;
          const bytes = await callWithFiles(files, method, args, () => core.call(method, args))
            .finally(() => { if (method === TICK) captureHost.dropPreviewFrame(); });
          // Transferred: the buffer was made by the call path and nothing here reads it again.
          scope.postMessage({ kind: 'result', seq: message.seq, bytes }, [bytes.buffer]);
          return;
        }

        case 'capabilities': {
          if (!runtime) throw new Error('the core is not loaded');
          const value = await runtime.capabilities({
            hardwareConcurrency: message.hardwareConcurrency,
            crossOriginIsolated: message.crossOriginIsolated,
          });
          scope.postMessage({ kind: 'capabilities', seq: message.seq, value });
          return;
        }

        case 'flush': {
          if (documents) await documents.flush();
          scope.postMessage({
            kind: 'flushed',
            seq: message.seq,
            // What is true now, not the last failure ever: a flush that commits everything after a
            // recovery is durable, and one after a failed load never is (ADR 0079).
            failing: documents ? documents.loadError() ?? documents.persistFailing() : null,
          });
          return;
        }

        // The pushes. No reply, and none of them can fail in a way the page could act on: the
        // core reads whatever is here the next time it looks.
        case 'camera':
          // `null` is the signal, and nothing else is. A capability set of all zeros is a legal
          // answer from a browser that will not report a resolution — `open()` produces one, and
          // the host derives an assumed field of view for exactly that case — so it must reach
          // `setCamera` like any other. Written `!== null` rather than as a truthiness test
          // because the truthiness test invites the opposite reading: a reviewer asked whether a
          // zeroed struct was meant to clear the camera, which is a fair question of
          // `if (message.opened)` and not of this.
          //
          // What must never arrive here is a struct read off a camera that is gone. That is the
          // page's to guarantee and it does (`cannotArm` in `burst-armer.ts`, ADR 0045), because only the
          // page can tell "the platform said nothing" from "there is no track left to ask".
          //
          // `!= null` rather than `!== null`, so an *absent* `opened` is refused rather than
          // answered. TypeScript makes that unreachable from this repo's own sender; the cost of
          // being right about it anyway is one character, and the failure it prevents is
          // `cameraOpen()` true with every metric NaN — which reads as a camera and plans like one.
          if (message.opened != null) captureHost.setCamera(message.opened);
          else captureHost.clearCamera();
          return;

        // What the page has just done to the camera it holds, rather than a camera arriving or
        // going (ADR 0045). It cannot create one — the host drops it when there is none — which is
        // what stops a push that lost the race with a `closeCamera` from handing the core a camera
        // back. A guard on the page can only refuse on a close it has already been told about;
        // this one does not have to know.
        case 'camera-refresh':
          if (message.opened != null) captureHost.refreshCamera(message.opened);
          return;

        case 'motion':
          captureHost.setMotion(message.capability);
          return;

        case 'imu':
          captureHost.pushMotion(message.doubles);
          return;

        case 'locks':
          captureHost.setCameraLocks(message.held);
          return;

        case 'can-share':
          exportHost.setCanShare(message.can);
          return;

        case 'frame':
          captureHost.setPreviewFrame(message);
          return;

        case 'video-frame':
          captureHost.setVideoFrame(message.frame);
          return;
      }
    } catch (cause) {
      if (cause instanceof CoreStopped) {
        await stop(cause);
        return;
      }
      // Only requests have somewhere to report to. A push that threw would be a bug here rather
      // than something the page asked for, and swallowing it silently is worse than logging it.
      if ('seq' in message) fail(message.seq, cause);
      else console.error('sphanorama worker: unhandled failure', cause);
    }
  })();
};
