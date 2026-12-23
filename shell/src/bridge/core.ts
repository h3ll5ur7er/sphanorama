/**
 * Loads the core's WebAssembly module and types it (ADR 0012). The module names the fields of its probe and
 * its methods itself, so neither is declared here.
 */
import { createFacadeCall, type FacadeCall, type FacadeModule } from './facade';
import {
  CONTRACT_FINGERPRINT,
  createCaptureSessionManagerProxy,
  createPanoramaBuildManagerProxy,
  createProjectManagerProxy,
} from './facade.generated';

/** The subset of the Emscripten module this loader touches. */
export interface EmscriptenModule extends FacadeModule {
  HEAP32: Int32Array;
  UTF8ToString(pointer: number): string;
  _sph_probe_field_count(): number;
  _sph_probe_field_name(index: number): number;
  _sph_probe_runtime(concurrency: number, crossOriginIsolated: number, out: number): number;
  /** These three are absent from an older core, which a checkout can have. */
  _sph_motion_sample_layout?(): number;
  _sph_contract_fingerprint?(): number;
  _sph_photo_bytes_per_megapixel?(): number;
  _malloc(bytes: number): number;
  _free(pointer: number): void;
}

export interface RuntimeCapabilities {
  simd: boolean;
  threads: boolean;
  sharedMemory: boolean;
  hardwareConcurrency: number;
  /** What a photo takes on the disk, or 0 from a core that does not say. */
  photoBytesPerMegapixel: number;
}

/** What the core cannot see from inside the module. */
export interface HostState {
  hardwareConcurrency: number;
  crossOriginIsolated: boolean;
}

/**
 * What a core offers before it is typed. In the worker the module offers it, and on the page a stand-in
 * that forwards to the worker (ADR 0019).
 */
export interface CoreRuntime {
  methods(): string[];
  /**
   * The motion layout the core reads, or null from a core too old to say. The page asks before it opens a
   * camera (ADR 0074).
   */
  motionSampleLayout(): number | null;
  /**
   * Whether the core was generated from the contracts this page was. In a checkout the two can come from
   * different ones, and then nothing may be called: each would misread the other (ADR 0092).
   */
  sameContracts(): boolean;
  capabilities(host: HostState): Promise<RuntimeCapabilities>;
  call: FacadeCall;
}

export interface SphanoramaCore extends CoreRuntime {
  project: ReturnType<typeof createProjectManagerProxy>;
  captureSession: ReturnType<typeof createCaptureSessionManagerProxy>;
  panoramaBuild: ReturnType<typeof createPanoramaBuildManagerProxy>;
}

/** Puts the generated proxies on a runtime, wherever its module is. */
export function coreFrom(runtime: CoreRuntime): SphanoramaCore {
  return {
    ...runtime,
    project: createProjectManagerProxy(runtime.call),
    captureSession: createCaptureSessionManagerProxy(runtime.call),
    panoramaBuild: createPanoramaBuildManagerProxy(runtime.call),
  };
}

export type ModuleFactory = () => Promise<EmscriptenModule>;

/** The core with its module in this context, so that every call is a direct one. */
export async function loadCoreRuntime(factory: ModuleFactory): Promise<CoreRuntime> {
  const module = await factory();

  const fieldCount = module._sph_probe_field_count();
  if (fieldCount <= 0) {
    throw new Error(
      'core published no probe fields — the export table was probably stripped at link time',
    );
  }
  const fields = Array.from({ length: fieldCount }, (_unused, index) =>
    module.UTF8ToString(module._sph_probe_field_name(index)));

  const call = createFacadeCall(module);
  const methodNames = Array.from(
    { length: module._sph_facade_method_count() },
    (_unused, id) => module.UTF8ToString(module._sph_facade_method_name(id)));

  const motionSampleLayout = typeof module._sph_motion_sample_layout === 'function'
    ? module._sph_motion_sample_layout() : null;

  return {
    methods: () => methodNames,
    motionSampleLayout: () => motionSampleLayout,
    sameContracts: () => module._sph_contract_fingerprint?.() === CONTRACT_FINGERPRINT,
    call,

    async capabilities(host: HostState): Promise<RuntimeCapabilities> {
      const pointer = module._malloc(fieldCount * 4);
      // Zero is a failed allocation, and a valid address too: the fields would go over the start of the
      // memory.
      if (pointer === 0) {
        throw new Error(`core could not allocate ${fieldCount * 4} bytes for its probe`);
      }
      try {
        const status = module._sph_probe_runtime(
          host.hardwareConcurrency,
          host.crossOriginIsolated ? 1 : 0,
          pointer,
        );
        if (status !== 0) throw new Error(`core probe failed with status ${status}`);

        const base = pointer >> 2;
        const raw: Record<string, number> = {};
        fields.forEach((name, index) => {
          raw[name] = module.HEAP32[base + index];
        });

        return {
          simd: raw.simd === 1,
          threads: raw.threads === 1,
          sharedMemory: raw.sharedMemory === 1,
          hardwareConcurrency: raw.hardwareConcurrency ?? 0,
          photoBytesPerMegapixel: module._sph_photo_bytes_per_megapixel?.() ?? 0,
        };
      } finally {
        module._free(pointer);
      }
    },
  };
}

export async function loadCore(factory: ModuleFactory): Promise<SphanoramaCore> {
  return coreFrom(await loadCoreRuntime(factory));
}
