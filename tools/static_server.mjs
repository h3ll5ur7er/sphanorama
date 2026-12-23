// A static file server that sends what GitHub Pages sends, for the browser tests and for trying a
// build by hand.
//
// Usage as a CLI:  node tools/static_server.mjs --root dist [--port 8080]
import { createServer } from 'node:http';
import { readFile, stat } from 'node:fs/promises';
import { extname, join, normalize, resolve } from 'node:path';

const CONTENT_TYPES = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.mjs': 'text/javascript; charset=utf-8',
  '.wasm': 'application/wasm',
  '.json': 'application/json',
  '.css': 'text/css; charset=utf-8',
  '.txt': 'text/plain; charset=utf-8',
  '.svg': 'image/svg+xml',
  '.png': 'image/png',
  '.webmanifest': 'application/manifest+json; charset=utf-8',
};

/**
 * @param {{roots: string[], port?: number, basePath?: string}} options
 * Roots are searched in order, so a test fixture can sit alongside a build directory without
 * either being copied into the other.
 *
 * `basePath` mounts everything under a prefix, because that is what GitHub Pages does to a
 * project site: the bundle is built with a `/<repo>/` base and its asset URLs carry that prefix.
 * Serving it at `/` instead means every asset 404s, so a deploy verified that way is not verified.
 */
export async function startServer({ roots, port = 0, basePath = '/' }) {
  const resolved = roots.map((root) => resolve(root));
  const mount = `/${basePath.replace(/^\/+|\/+$/g, '')}`.replace(/\/$/, '');
  const sent = [];

  const server = createServer(async (request, response) => {
    let urlPath = decodeURIComponent(new URL(request.url, 'http://localhost').pathname);
    if (mount !== '' && mount !== '/') {
      // Outside the mount is a 404 the same way it would be on Pages, so a bundle built for the
      // wrong base fails here rather than silently working in the test and not in production.
      if (urlPath !== mount && !urlPath.startsWith(`${mount}/`)) {
        response.writeHead(404, { 'Content-Type': 'text/plain' });
        response.end(`not found: ${urlPath} (this site is mounted at ${mount}/)`);
        return;
      }
      urlPath = urlPath.slice(mount.length) || '/';
    }
    // normalize() collapses ".." before it is joined to a root, so a request cannot climb out.
    let relative = normalize(urlPath).replace(/^(\.\.[/\\])+/, '').replace(/^\//, '');
    // Directory requests get index.html, the way any static host serves a single-page app.
    // Without this the app under test is a 404 page, and assertions fail for the wrong reason.
    if (relative === '' || relative.endsWith('/')) relative += 'index.html';

    for (const root of resolved) {
      const candidate = join(root, relative);
      if (!candidate.startsWith(root)) continue;
      try {
        const info = await stat(candidate);
        if (!info.isFile()) continue;
        const type = CONTENT_TYPES[extname(candidate)] ?? 'application/octet-stream';
        const body = await readFile(candidate);
        // Ten minutes, whatever the file: Pages sets this and lets nobody change it.
        response.writeHead(200, { 'Content-Type': type, 'Cache-Control': 'max-age=600' });
        response.end(body);
        sent.push(relative);
        return;
      } catch {
        // try the next root
      }
    }
    response.writeHead(404, { 'Content-Type': 'text/plain' });
    response.end(`not found: ${relative}`);
  });

  await new Promise((done) => server.listen(port, '127.0.0.1', done));
  const actualPort = server.address().port;
  const origin = `http://127.0.0.1:${actualPort}`;
  return {
    origin,
    /** Where the app actually lives, which is the origin only when nothing is mounted. */
    appUrl: `${origin}${mount}/`,
    /** Every file that was downloaded, in order, by its path in the site. */
    sent,
    async close() {
      // Closing waits for open connections, and a browser keeps one open for seconds after its last
      // request.
      const closed = new Promise((done) => server.close(done));
      server.closeAllConnections();
      await closed;
    },
  };
}

if (import.meta.url === `file://${process.argv[1]}`) {
  const args = process.argv.slice(2);
  const roots = args.reduce((acc, arg, i) => (arg === '--root' ? [...acc, args[i + 1]] : acc), []);
  const portIndex = args.indexOf('--port');
  const server = await startServer({
    roots: roots.length ? roots : ['.'],
    port: portIndex >= 0 ? Number(args[portIndex + 1]) : 8080,
  });
  console.log(`serving ${roots.join(', ')} at ${server.origin}`);
}
