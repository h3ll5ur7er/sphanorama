/**
 * The context the core runs in (ADR 0019): the module, its stores, and what the page has told it of the
 * camera and the motion sensor, which only a page can reach.
 *
 * It is the composition root of this side and decides nothing. It is a worker because the core reads a
 * photo back inside a synchronous call, and only a worker gets a file that it can read that way.
 */
import { createCaptureHost } from '../access/capture-host';
import { createExportHost } from '../access/export-host';
import { createVideoFrameReader } from '../access/preview-frame';
import { loadCoreRuntime, type CoreRuntime } from './core';
import { CoreStopped } from './facade';
import type { FromWorker, ToWorker } from './protocol';
import { callWithStores, openStores, type Stores } from './stores';

const scope = self as unknown as {
  postMessage(message: FromWorker, transfer?: Transferable[]): void;
  onmessage: ((event: MessageEvent<ToWorker>) => void) | null;
};

const readVideoFrame = createVideoFrameReader();
const captureHost = createCaptureHost({
  readVideoFrame,
  // Both can only be asked for: the camera is on the page, and the C++ call that got here cannot wait.
  onCloseCamera: () => scope.postMessage({ kind: 'closeCamera' }),
  onReleaseCameraLocks: () => scope.postMessage({ kind: 'releaseLocks' }),
  onUnreadableFrame: () => scope.postMessage({ kind: 'unreadableFrame' }),
});

const exportHost = createExportHost((file) => scope.postMessage({ kind: 'file', file }, [file.bytes.buffer]));

/** The call that a picture is sent for, straight before it. */
const TICK = 'CaptureSessionManager.onMotion';

let runtime: CoreRuntime | null = null;
let stores: Stores | null = null;

function fail(seq: number, cause: unknown): void {
  scope.postMessage({ kind: 'failed', seq, detail: String(cause) });
}

/**
 * Ends this worker, since nothing may enter the module again. The page learns it from the uncaught error,
 * on which it fails every call that waits and terminates the worker.
 *
 * What the core last wrote is saved first, since it would go with the worker. Not for long: until the page
 * hears, the call that stopped the core has no answer.
 */
async function stop(cause: CoreStopped): Promise<void> {
  await Promise.race([stores?.documents.flush(), new Promise((done) => setTimeout(done, 1000))]);
  reportError(cause);
}

async function boot(seq: number, coreUrl: string): Promise<void> {
  // Before the module, because the core reads documents through a synchronous port and a store
  // that is still loading would answer "no such project" to a session it should resume.
  stores = await openStores();
  const { files, sink, documents } = stores;
  documents.onPersistChange((failing) => scope.postMessage({ kind: 'persisting', failing }));

  // Imported at runtime rather than bundled: the module is an artifact of the C++ build. The page
  // resolved the URL, because it is the side that knows the base path.
  const factory = (await import(/* @vite-ignore */ coreUrl)).default;
  const host = { ...documents, ...captureHost, ...exportHost };
  runtime = await loadCoreRuntime(async () => factory({ sphHost: host, sphSpill: sink }));

  scope.postMessage({
    kind: 'booted',
    seq,
    methods: runtime.methods(),
    spill: files !== null,
    motionSampleLayout: runtime.motionSampleLayout(),
    sameContracts: runtime.sameContracts(),
    storageError: documents.loadError(),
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
          if (!core || !stores) throw new Error('the core is not loaded');
          const { method, args } = message;
          const bytes = await callWithStores(stores, method, args, () => core.call(method, args)).finally(
            () => {
              if (method === TICK) captureHost.dropPreviewFrame();
            },
          );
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
          const documents = stores?.documents;
          await documents?.flush();
          scope.postMessage({
            kind: 'flushed',
            seq: message.seq,
            // What is true now: a flush after a recovery has saved everything, and one after a failed load
            // saves nothing (ADR 0079).
            failing: documents ? (documents.loadError() ?? documents.persistFailing()) : null,
          });
          return;
        }

        // The rest are pushes, which nobody waits for: the core reads what is here the next time it looks.
        case 'camera':
          // Null is a camera that is gone. All zeros are not: a browser that reports no resolution says
          // that, and the host then assumes a field of view.
          if (message.opened != null) captureHost.setCamera(message.opened);
          else captureHost.clearCamera();
          return;

        // What the page has just done to the camera it holds (ADR 0045). The host drops it where there is
        // none, so one that lost a race with `closeCamera` does not bring the camera back.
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
      // Nobody waits for the answer to a push.
      if ('seq' in message) fail(message.seq, cause);
      else console.error('sphanorama worker: unhandled failure', cause);
    }
  })();
};
