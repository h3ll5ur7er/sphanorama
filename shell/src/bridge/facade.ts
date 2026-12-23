/**
 * The one way into the core: a method id and bytes in, bytes out (ADR 0012, ADR 0013). The ids are looked
 * up from the names the core publishes, because they shift when a method is added above them.
 */
import type { Reader } from './wire';
import type { Status, StatusCode } from '../../../contracts/ts/contracts';
import { StatusCodeValues } from './codec.generated';

/** The subset of the Emscripten module the facade touches. */
export interface FacadeModule {
  readonly HEAPU8: Uint8Array;
  UTF8ToString(pointer: number): string;
  _sph_facade_method_count(): number;
  _sph_facade_method_name(id: number): number;
  _sph_facade_call(id: number, args: number, length: number): number;
  _sph_facade_result(): number;
  _malloc(bytes: number): number;
  _free(pointer: number): void;
}

export type FacadeCall = (name: string, args: Uint8Array) => Promise<Uint8Array>;

/**
 * Something was thrown out of the core: a trap, or an exception from the host that a port called.
 *
 * It ends the module and not only the call. The core's C++ does not unwind, so the frames it was thrown
 * past keep their stack, and what they were changing stays half changed.
 */
export class CoreStopped extends Error {
  constructor(cause: unknown) {
    super(`the core stopped: ${String(cause)}`, { cause });
    this.name = 'CoreStopped';
  }
}

/** A response that did not decode. Shaped like any other failure so a client branches on it. */
export function malformedResponse(detail: string): Status {
  return { code: 'Internal', component: 'facade', detail };
}

export function decodeStatus(input: Reader): Status {
  const index = input.i32();
  const component = input.string();
  const detail = input.string();
  // Before the fields are used: a failed Reader reads zeros, and zero is the index of Ok.
  if (!input.ok) {
    return malformedResponse('malformed response: the status did not decode');
  }
  const code: StatusCode = StatusCodeValues[index] ?? 'Internal';
  return { code, component, detail };
}

export function createFacadeCall(module: FacadeModule): FacadeCall {
  const ids = new Map<string, number>();
  for (let id = 0; id < module._sph_facade_method_count(); id++) {
    ids.set(module.UTF8ToString(module._sph_facade_method_name(id)), id);
  }

  let stopped: CoreStopped | null = null;

  return async function call(name: string, args: Uint8Array): Promise<Uint8Array> {
    if (stopped) throw stopped;
    const id = ids.get(name);
    if (id === undefined) {
      throw new Error(`core has no method '${name}' — the bundle and the core disagree`);
    }

    // `malloc(0)` may return null, which here is a failure.
    const pointer = module._malloc(Math.max(args.length, 1));
    // A phone that holds a sphere of photos can run out. Zero is a valid address too, so the arguments
    // would go over the start of the memory.
    if (pointer === 0) {
      throw new Error(`core could not allocate ${args.length} bytes for '${name}'`);
    }
    try {
      // Read fresh each time: Emscripten makes a new view when the memory grows, and the old one is
      // detached.
      module.HEAPU8.set(args, pointer);
      let length: number;
      try {
        length = module._sph_facade_call(id, pointer, args.length);
      } catch (cause) {
        stopped = new CoreStopped(cause);
        throw stopped;
      }
      const at = module._sph_facade_result();
      // A copy, because the core frees this buffer on the next call.
      return new Uint8Array(module.HEAPU8.subarray(at, at + length));
    } finally {
      // Not after a stop: the allocator is inside the module.
      if (!stopped) module._free(pointer);
    }
  };
}
