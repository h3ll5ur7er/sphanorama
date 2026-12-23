import { test, expect } from '@playwright/test';
import { existsSync } from 'node:fs';

import { dist, serve } from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

test('the bundle carries the notices of the code in it, offline too', async ({ request }) => {
  const server = await serve();
  try {
    const url = new URL('licences.txt', server.appUrl);
    const answer = await request.get(url.href);
    expect(answer.headers()['content-type']).toContain('text/plain');
    const text = await answer.text();
    for (const words of ['OpenCV', 'Willow Garage', 'stb_image_write', 'Sean Barrett']) {
      expect(text).toContain(words);
    }

    const worker = await (await request.get(new URL('sw.js', server.appUrl).href)).text();
    expect(worker).toContain(`"${url.pathname}"`);
  } finally {
    await server.close();
  }
});
