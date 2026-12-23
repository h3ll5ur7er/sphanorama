import { afterEach, expect, it, vi } from 'vitest';

import { createIndexedDbStore } from './indexeddb-store';

afterEach(() => vi.unstubAllGlobals());

it('reports an open another tab is blocking, and holds nothing if it opens later', async () => {
  // Only an upgrade can be blocked, and this build asks for the first version, so no browser test
  // can arrange it. A connection left open by an attempt nobody is waiting on would block the next
  // upgrade in turn.
  const request: Record<string, unknown> = {};
  const close = vi.fn();
  vi.stubGlobal('indexedDB', { open: () => request });
  const loading = createIndexedDbStore().loadAll();
  (request.onblocked as () => void)();
  await expect(loading).rejects.toThrow('blocked by another tab');

  request.result = { close };
  (request.onsuccess as () => void)();
  expect(close).toHaveBeenCalledOnce();
});
