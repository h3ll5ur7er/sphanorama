// How a call crosses to the module and back, against a stand-in for it: names, memory and failures. What
// the core does with one is tested natively.
import { describe, expect, it, vi } from 'vitest';

import { CoreStopped, createFacadeCall, decodeStatus, type FacadeModule } from './facade';
import { Reader, Writer } from './wire';

/** A module that echoes a scripted response and records what it was handed. */
function fakeModule(options: {
  methods?: string[];
  respond?: (id: number, args: Uint8Array<ArrayBufferLike>) => Uint8Array<ArrayBufferLike>;
  growHeapOnCall?: boolean;
} = {}) {
  const methods = options.methods ?? ['ProjectManager.create', 'ProjectManager.list'];
  let heap = new Uint8Array(4096);
  const nameOffsets = new Map<number, string>();
  let next = 1024;
  let lastResult: Uint8Array<ArrayBufferLike> = new Uint8Array(0);
  const calls: Array<{ id: number; args: Uint8Array<ArrayBufferLike> }> = [];
  const freed: number[] = [];

  const module: FacadeModule & { calls: typeof calls; freed: number[] } = {
    get HEAPU8() {
      return heap;
    },
    UTF8ToString: (pointer: number) => nameOffsets.get(pointer) ?? '',
    _sph_facade_method_count: () => methods.length,
    _sph_facade_method_name: (id: number) => {
      const pointer = 100 + id;
      nameOffsets.set(pointer, methods[id] ?? '');
      return pointer;
    },
    _sph_facade_call: (id: number, argsPointer: number, length: number) => {
      const args = heap.slice(argsPointer, argsPointer + length);
      calls.push({ id, args });
      // Emscripten puts a new view in place of HEAPU8 when memory grows, and the old one is detached.
      if (options.growHeapOnCall) heap = new Uint8Array(heap.length * 2);
      lastResult = options.respond?.(id, args) ?? new Uint8Array(0);
      heap.set(lastResult, 2048);
      return lastResult.length;
    },
    _sph_facade_result: () => 2048,
    _malloc: (bytes: number) => {
      const pointer = next;
      next += bytes;
      return pointer;
    },
    _free: (pointer: number) => {
      freed.push(pointer);
    },
    calls,
    freed,
  };
  return module;
}

function okStatus(): Uint8Array {
  const w = new Writer();
  w.i32(0);          // StatusCode.Ok
  w.string('');
  w.string('');
  return w.finish();
}

describe('createFacadeCall', () => {
  it('resolves method names to ids once, at construction', () => {
    const module = fakeModule();
    const spy = vi.spyOn(module, '_sph_facade_method_name');
    const call = createFacadeCall(module);
    const before = spy.mock.calls.length;
    void call('ProjectManager.list', new Uint8Array(0));
    expect(spy.mock.calls.length).toBe(before);
  });

  it('calls the id the core published for that name', async () => {
    const module = fakeModule({ respond: () => okStatus() });
    const call = createFacadeCall(module);
    await call('ProjectManager.list', new Uint8Array(0));
    expect(module.calls[0]?.id).toBe(1);
  });

  it('passes the encoded arguments through unchanged', async () => {
    const module = fakeModule({ respond: () => okStatus() });
    const call = createFacadeCall(module);
    await call('ProjectManager.create', new Uint8Array([1, 2, 3, 4]));
    expect(Array.from(module.calls[0]!.args)).toEqual([1, 2, 3, 4]);
  });

  it('rejects a method the core does not have', async () => {
    // The page and the core can be from different builds, and the failure names the method.
    const call = createFacadeCall(fakeModule());
    await expect(call('ProjectManager.nope', new Uint8Array(0)))
      .rejects.toThrow(/ProjectManager\.nope/);
  });

  it('frees the argument buffer it allocated', async () => {
    const module = fakeModule({ respond: () => okStatus() });
    const call = createFacadeCall(module);
    await call('ProjectManager.create', new Uint8Array([1, 2, 3]));
    expect(module.freed.length).toBe(1);
  });

  it('copies the result out of the heap rather than viewing into it', async () => {
    // The core uses one buffer for every result, and Emscripten puts a new view in place of HEAPU8 when
    // memory grows. A view into either would read the bytes of a later call.
    const module = fakeModule({ growHeapOnCall: true, respond: () => okStatus() });
    const call = createFacadeCall(module);
    const first = await call('ProjectManager.list', new Uint8Array(0));
    await call('ProjectManager.list', new Uint8Array(0));
    expect(first.length).toBe(okStatus().length);
    expect(Array.from(first)).toEqual(Array.from(okStatus()));
  });

  it('handles an empty argument list without allocating nothing', async () => {
    const module = fakeModule({ respond: () => okStatus() });
    const call = createFacadeCall(module);
    const result = await call('ProjectManager.list', new Uint8Array(0));
    expect(result.length).toBeGreaterThan(0);
  });
});

describe('an allocation the core cannot satisfy', () => {
  it('reports a failed malloc instead of writing to heap offset zero', async () => {
    // `_malloc` answers 0 when there is no memory left, which happens on a phone in the middle of a
    // capture. Taken for an address, the arguments would be written over the start of the heap, and
    // something else would fail later.
    const module = fakeModule();
    module._malloc = () => 0;

    const call = createFacadeCall(module);
    await expect(call('ProjectManager.list', new Uint8Array([1, 2, 3])))
      .rejects.toThrow(/allocate/i);
    expect(module.calls).toHaveLength(0);
    expect(module.freed).toHaveLength(0);
  });
});

describe('something thrown out of the core', () => {
  it('is the end of the module: nothing enters it again', async () => {
    // The core's C++ does not unwind, so each throw leaves its frames on the stack and whatever it
    // was changing half changed. Entered again, the core answers for a while and then overwrites
    // its own statics.
    let throws = true;
    const module = fakeModule({
      respond: () => { if (throws) throw new TypeError('the host threw'); return okStatus(); },
    });
    const call = createFacadeCall(module);

    const first = call('ProjectManager.list', new Uint8Array([1]));
    await expect(first).rejects.toBeInstanceOf(CoreStopped);
    await expect(first).rejects.toThrow(/stopped.*the host threw/);

    throws = false;
    const allocate = vi.spyOn(module, '_malloc');
    await expect(call('ProjectManager.list', new Uint8Array())).rejects.toThrow(/the host threw/);
    expect(module.calls).toHaveLength(1);
    expect(allocate).not.toHaveBeenCalled();
    // The arguments are left where they are: the allocator is inside the module too.
    expect(module.freed).toEqual([]);
  });

  it('is not what an allocation the core refused is', async () => {
    // Nothing had entered the core, so the next call may find the room this one did not.
    const module = fakeModule({ respond: () => okStatus() });
    const allocate = module._malloc;
    const call = createFacadeCall(module);
    module._malloc = () => 0;
    await expect(call('ProjectManager.list', new Uint8Array())).rejects.not.toBeInstanceOf(CoreStopped);
    module._malloc = allocate;
    await expect(call('ProjectManager.list', new Uint8Array())).resolves.toEqual(okStatus());
  });
});

describe('decodeStatus', () => {
  it('reads a success status', () => {
    const status = decodeStatus(new Reader(okStatus()));
    expect(status.code).toBe('Ok');
  });

  it('reads a failure with its component and detail', () => {
    const w = new Writer();
    w.i32(1);                        // InvalidArgument
    w.string('ProjectManager');
    w.string('a project needs a title');
    const status = decodeStatus(new Reader(w.finish()));
    expect(status.code).toBe('InvalidArgument');
    expect(status.component).toBe('ProjectManager');
    expect(status.detail).toBe('a project needs a title');
  });

  it('refuses a truncated status rather than reading it as success', () => {
    // Every read past the end of a failed Reader answers zero, and zero is the index of Ok. A payload that
    // was cut short would arrive as a call that went well.
    const w = new Writer();
    w.i32(0);
    // no component, no detail: the payload stops here
    const status = decodeStatus(new Reader(w.finish()));
    expect(status.code).toBe('Internal');
    expect(status.detail).toMatch(/malformed/i);
  });

  it('refuses an empty response', () => {
    const status = decodeStatus(new Reader(new Uint8Array()));
    expect(status.code).toBe('Internal');
    expect(status.detail).toMatch(/malformed/i);
  });

  it('reads its code names from the generated table, not a copy of it', async () => {
    // A second list of the codes, written by hand, would shift every code after one that is added in the
    // C++ header, and still compile.
    const codec = await import('./codec.generated');
    const w = new Writer();
    w.i32(codec.StatusCodeValues.indexOf('FrameStoreExhausted'));
    w.string('FrameStore');
    w.string('out of room');
    expect(decodeStatus(new Reader(w.finish())).code).toBe('FrameStoreExhausted');
  });

  it('does not invent a code for an index it does not know', () => {
    // A core newer than this bundle can return a status code this build has never heard of.
    const w = new Writer();
    w.i32(9999);
    w.string('X');
    w.string('from the future');
    const status = decodeStatus(new Reader(w.finish()));
    expect(status.code).toBe('Internal');
    expect(status.detail).toContain('from the future');
  });
});
