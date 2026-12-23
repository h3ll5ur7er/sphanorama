// The page that the contract suites are run against: the hosts that ship, over a made-up camera, sensor,
// database and disk. ports.mjs loads it, and browser_ports.h calls it as `Module.page`.
import { openCaptureFiles, filesOf } from '../../shell/src/access/capture-files';
import { createCaptureHost, flattenImuSamples } from '../../shell/src/access/capture-host';
import { createDocumentHost } from '../../shell/src/access/document-host';
import { createExportHost } from '../../shell/src/access/export-host';
import { fakeDisk } from '../../shell/src/access/fake-files';
import { parseIndex } from '../../shell/src/access/spill-host';

const WIDTH = 32;
const HEIGHT = 24;
const EVERY_LOCK = { exposure: true, whiteBalance: true, focus: true };
const CAMERA = {
  maxWidth: WIDTH,
  maxHeight: HEIGHT,
  maxBurstFps: 30,
  supportsTorch: false,
  supportsExposureLock: true,
  supportsWhiteBalanceLock: true,
  supportsFocusLock: true,
};

/** `settle` runs what is waiting on a promise, there and then, for a caller that cannot wait. */
export function createPage(module, settle) {
  const settled = (promise) => {
    let answer = { cause: new Error('the page is still waiting for something') };
    promise.then(
      (value) => {
        answer = { value };
      },
      (cause) => {
        answer = { cause };
      },
    );
    settle();
    if ('cause' in answer) throw answer.cause;
    return answer.value;
  };

  let exported;
  let device;
  let database;
  let disk;
  let faults;
  let files;
  let open;
  let done;

  /** The disk as this page's worker sees it, with the faults that `fakeDisk` has no word for. */
  const directory = () => {
    const real = disk.directory();
    return {
      ...real,
      async getFileHandle(name, options) {
        const file = await real.getFileHandle(name, options);
        return {
          ...file,
          async getFile() {
            if (faults.unseen) throw new Error('the file would not say');
            return file.getFile();
          },
          async createSyncAccessHandle() {
            if (faults.elsewhere) {
              throw Object.assign(new Error(name), { name: 'NoModificationAllowedError' });
            }
            const handle = await file.createSyncAccessHandle();
            if (name.includes('.index-')) return handle;
            return {
              ...handle,
              read(into, at) {
                if (faults.broken) throw new Error('the handle would not read');
                return handle.read(into, at);
              },
              getSize() {
                if (faults.broken) throw new Error('the handle would not say');
                return handle.getSize();
              },
            };
          },
        };
      },
    };
  };

  const startWorker = () => {
    open = null;
    files = settled(openCaptureFiles({ directory: directory(), sleep: async () => {} }));
    files.recognise({
      projectIds: () => [],
      read: () => undefined,
      loadError: () => 'no documents here',
      refresh: async () => {},
      saved: async () => {},
    });
  };

  // What the worker does around a call that opens or deletes a capture (shell/src/bridge/stores.ts).
  const ask = (project, create, call) => settled(files.around(project, create, async () => call(files.sink)));

  /** The photos on the disk by frame, read as the next page would read them. */
  const photosOf = (project) => {
    const [photos, ...copies] = filesOf(project);
    const there = copies.filter((name) => disk.names().includes(name));
    const newest = there
      .map((name) => parseIndex(new TextDecoder().decode(disk.bytes(name))))
      .reduce((one, other) => ((other?.n ?? 0) > (one?.n ?? 0) ? other : one), null);
    return new Map(
      (newest?.slots ?? []).map(([frame, offset, length]) => [
        frame,
        disk.bytes(photos).subarray(offset, offset + length),
      ]),
    );
  };

  return {
    openCamera() {
      // What became of the device, which only the page that holds it knows.
      device = { on: true, locked: true };
      module.sphHost = createCaptureHost({
        onCloseCamera() {
          device.on = false;
        },
        onReleaseCameraLocks() {
          device.locked = false;
        },
      });
      module.sphHost.setCamera(CAMERA);
      module.sphHost.setCameraLocks(EVERY_LOCK);
      module.sphHost.setPreviewFrame({
        width: WIDTH,
        height: HEIGHT,
        bytes: new Uint8ClampedArray(WIDTH * HEIGHT * 4).fill(200),
      });
    },
    holdLocks(exposure, whiteBalance, focus) {
      module.sphHost.setCameraLocks({
        exposure: !!exposure,
        whiteBalance: !!whiteBalance,
        focus: !!focus,
      });
    },
    // A camera just opened, which has had nothing grabbed from it.
    dropPicture: () => module.sphHost.setCamera(CAMERA),
    endStream: () => module.sphHost.clearCamera(),
    cameraIsOn: () => device.on,
    cameraIsLocked: () => device.locked,

    openMotion() {
      module.sphHost = createCaptureHost();
    },
    grantMotion: () => module.sphHost.setMotion('GyroAccel'),
    feed: (sample) => module.sphHost.pushMotion(flattenImuSamples([sample])),

    openExports(canShare) {
      exported = [];
      module.sphHost = createExportHost((file) => {
        exported.push(file);
      });
      module.sphHost.setCanShare(canShare);
    },
    files: () => exported,
    textOf: (file, which) =>
      new TextEncoder().encode(which === 0 ? exported[file].name : exported[file].type),

    openDocuments() {
      const saved = new Map();
      database = { full: false };
      module.sphHost = settled(
        createDocumentHost({
          loadAll: async () => Object.fromEntries(saved),
          async put(key, value) {
            if (database.full) throw new Error('QuotaExceededError');
            saved.set(key, value);
          },
          async remove(prefix) {
            for (const key of [...saved.keys()]) if (key.startsWith(prefix)) saved.delete(key);
          },
        }),
      );
    },
    fillDatabase() {
      database.full = true;
    },

    openFiles() {
      disk = fakeDisk();
      faults = { elsewhere: false, broken: false, unseen: false };
      done = { writes: 0, drops: 0 };
      startWorker();
      module.sphSpill = {
        write(frame, bytes, hash) {
          const wrote = files.sink.write(frame, bytes, hash);
          if (wrote) done.writes += 1;
          return wrote;
        },
        read: (frame, into) => files.sink.read(frame, into),
        has: (frame, size) => files.sink.has(frame, size),
        drop(frame) {
          const dropped = files.sink.drop(frame);
          if (dropped) done.drops += 1;
          return dropped;
        },
        open(project) {
          const said = ask(project, true, (sink) => sink.open(project));
          if (said === 'ok') open = project;
          return said;
        },
        remove(project) {
          const said = ask(project, false, (sink) => sink.remove(project));
          if (said === 'ok' && open === project) open = null;
          return said;
        },
        hasPhotosOf: (project) => files.sink.hasPhotosOf(project),
      };
    },
    reload() {
      disk.endWorkers();
      startWorker();
    },
    writes: () => done.writes,
    drops: () => done.drops,
    photosOf: (project) => photosOf(project).size,
    photo: (frame) => photosOf(open).get(frame) ?? null,

    fillDisk(full) {
      disk.setRoom(full ? disk.names().reduce((sum, name) => sum + disk.bytes(name).length, 0) : Infinity);
    },
    refuseNextChange: (refuse) => disk.refuseAfter(refuse ? 0 : Infinity),
    /** Another tab has every file open that this one has not. */
    holdFilesElsewhere(held) {
      faults.elsewhere = !!held;
    },
    /** The photos' own file answers nothing. Its index still does. */
    breakPhotos(broken) {
      faults.broken = !!broken;
    },
    /** No file says how large it is to somebody who has not opened it. */
    breakLooks(broken) {
      faults.unseen = !!broken;
    },
  };
}
