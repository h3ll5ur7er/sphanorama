// @vitest-environment node
// The service worker, run against a stand-in for the browser's caches. It is a classic script with
// placeholders that `tools/build_sw.mjs` fills, so it is filled the same way here and evaluated with a
// stand-in `self` rather than imported.
import { describe, expect, it } from 'vitest';
import script from '../public/sw.js?raw';

const HOME = 'https://example.test/app/';
const PAGE = `${HOME}index.html`;
const CORE = `${HOME}core/0123456789abcdef/sphanorama-core.wasm`;
const MINE = 'sphanorama-shell-this';
/** The SHA-256 of 'this page'. */
const THIS_PAGE = '270e420dd35f9c27db37b181c6ed4e478216044423f94afbfe6ca4946523af2b';

const urlOf = (asked: string | Request) => new URL(typeof asked === 'string' ? asked : asked.url, HOME).href;

/**
 * The browser: a network and caches. `network` answers a request by its address and by how the browser's
 * own cache is to be used, and is asked for one that is `held` in no cache.
 */
function browser({
  held = {} as Record<string, Record<string, string>>,
  network = (_url: string, _how: RequestCache): Response => new Response('this page'),
} = {}) {
  const stores = new Map(Object.entries(held).map(([name, files]) => [name, new Map(Object.entries(files))]));
  const asked: [url: string, how: RequestCache][] = [];
  const get = async (request: string | Request) => {
    const how = typeof request === 'string' ? 'default' : request.cache;
    asked.push([urlOf(request), how]);
    return network(urlOf(request), how);
  };
  const inside = (store: Map<string, string>) => {
    const put = async (request: string | Request, response: Response) => {
      store.set(urlOf(request), await response.text());
    };
    const add = async (request: string | Request) => {
      const response = await get(request);
      if (!response.ok) throw new TypeError('Request failed');
      await put(request, response);
    };
    return {
      put,
      add,
      addAll: async (all: Request[]) => {
        await Promise.all(all.map(add));
      },
      match: async (request: string | Request, { ignoreSearch = false } = {}) => {
        const url = new URL(urlOf(request));
        if (ignoreSearch) url.search = '';
        const body = store.get(url.href);
        return body === undefined ? undefined : new Response(body);
      },
    };
  };
  const caches = {
    keys: async () => [...stores.keys()],
    delete: async (name: string) => stores.delete(name),
    open: async (name: string) => {
      if (!stores.has(name)) stores.set(name, new Map());
      return inside(stores.get(name)!);
    },
    match: async (request: string | Request) => {
      for (const store of stores.values()) {
        const found = await inside(store).match(request);
        if (found) return found;
      }
      return undefined;
    },
  };

  const source = script
    .replace('__BUILD_ID__', 'this')
    .replace('__PAGE_HASH__', THIS_PAGE)
    .replace('__NAMED_BY_CONTENT__', JSON.stringify([CORE]))
    .replace('__SAME_NAME__', JSON.stringify([PAGE]));
  const handlers = new Map<string, (event: unknown) => void>();
  new Function('self', 'caches', 'fetch', source)(
    {
      addEventListener: (type: string, handler: (event: unknown) => void) => {
        handlers.set(type, handler);
      },
      skipWaiting() {},
      clients: { claim: async () => {} },
      location: new URL(`${HOME}sw.js`),
    },
    caches,
    get,
  );

  const during = (type: string) =>
    new Promise<unknown>((resolve, reject) => {
      handlers.get(type)!({
        waitUntil: (work: Promise<unknown>) => {
          work.then(resolve, reject);
        },
      });
    });
  return {
    asked,
    install: () => during('install'),
    activate: () => during('activate'),
    /** What is answered, or null where the browser is left to it. */
    async load(url: string, mode = 'no-cors', method = 'GET') {
      let answer: Promise<Response> | null = null;
      handlers.get('fetch')!({
        request: { url, mode, method, cache: 'default' },
        respondWith: (response: Promise<Response>) => {
          answer = response;
        },
      });
      return answer === null ? null : (await (answer as Promise<Response>)).text();
    },
    cached: () => Object.fromEntries([...stores].map(([name, store]) => [name, Object.fromEntries(store)])),
  };
}

const LAST = 'sphanorama-shell-last';

describe('the service worker install', () => {
  it('fetches the page past the HTTP cache, and the core from it', async () => {
    // The page keeps its address in every deploy, so the browser may have the last one's. The core has just
    // been downloaded by the page of a first visit, on a slow line more than ten minutes ago.
    const at = browser();
    await at.install();
    expect(Object.fromEntries(at.asked)).toEqual({ [PAGE]: 'reload', [CORE]: 'force-cache' });
    expect(Object.keys(at.cached()[MINE]).sort()).toEqual([CORE, PAGE]);
  });

  it("asks for nothing that an earlier deploy's cache has under the same content name", async () => {
    const at = browser({ held: { [LAST]: { [CORE]: 'the core', [PAGE]: 'last page' } } });
    await at.install();
    expect(at.asked.map(([url]) => url)).toEqual([PAGE]);
    expect(at.cached()[MINE]).toEqual({ [CORE]: 'the core', [PAGE]: 'this page' });
  });

  it('asks the site again where the browser remembers that a file was not there', async () => {
    // From a launch while the deploy had arrived in part.
    const at = browser({
      network: (_url, how) =>
        how === 'force-cache' ? new Response('', { status: 404 }) : new Response('this page'),
    });
    await at.install();
    expect(Object.keys(at.cached()[MINE])).toContain(CORE);
  });

  it('fails where a file is missing, so that the last deploy stays in charge', async () => {
    const at = browser({
      network: (url) => (url === CORE ? new Response('', { status: 404 }) : new Response('this page')),
    });
    await expect(at.install()).rejects.toThrow();
  });

  it("fails where the site still answers with another deploy's page", async () => {
    // It names files that this cache lacks, and the app would open to nothing for as long as it is kept.
    const at = browser({ network: () => new Response('last page') });
    await expect(at.install()).rejects.toThrow();
  });
});

describe('the service worker, once it is in charge', () => {
  it('keeps the cache before its own, for a page that is still starting from it', async () => {
    const at = browser({ held: { 'another-app': {}, 'sphanorama-shell-older': {}, [LAST]: {}, [MINE]: {} } });
    await at.activate();
    expect(Object.keys(at.cached())).toEqual(['another-app', LAST, MINE]);
  });

  const held = {
    [LAST]: { [PAGE]: 'last page', [`${HOME}assets/last.js`]: 'last script' },
    [MINE]: { [PAGE]: 'this page', [CORE]: 'the core' },
  };

  it.each([HOME, PAGE, `${HOME}?record`])('opens %s without the network', async (url) => {
    const at = browser({
      held,
      network: () => {
        throw new TypeError('no network');
      },
    });
    expect(await at.load(url, 'navigate')).toBe('this page');
    expect(at.asked).toEqual([]);
  });

  it('answers from its own cache, then from the one before, then from the site', async () => {
    const at = browser({ held, network: () => new Response('from the site') });
    expect(await at.load(CORE)).toBe('the core');
    expect(await at.load(`${HOME}assets/last.js`)).toBe('last script');
    expect(await at.load(`${HOME}icon.png`)).toBe('from the site');
    // A page that is not the app's is not answered with the app.
    expect(await at.load(`${HOME}elsewhere`, 'navigate')).toBe('from the site');
  });

  it('leaves everything else to the browser', async () => {
    const at = browser({ held });
    expect(await at.load(PAGE, 'cors', 'POST')).toBeNull();
    expect(await at.load('https://elsewhere.test/')).toBeNull();
  });
});
