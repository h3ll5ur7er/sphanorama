// The text of licences.txt: our licence, then the notices of the code the core is linked with.
//
// The notices are committed, so a build that was handed a prebuilt core has them too. Each file is
// named for the version it was read from, so moving a pin fails the build until somebody has read
// the new version's: link the core with `-Wl,--trace` to see which files it takes, then read their
// headers.
import { readFile } from 'node:fs/promises';
import { join } from 'node:path';

const PINS = [
  ['opencv', 'cmake/opencv.cmake', /SPHANORAMA_OPENCV_COMMIT\s+"([0-9a-f]{12})/],
  ['stb', 'cmake/stb.cmake', /SPHANORAMA_STB_COMMIT\s+"([0-9a-f]{12})/],
  ['emscripten', 'tools/setup_emsdk.sh', /EMSDK_VERSION\S*?(\d+\.\d+\.\d+)/],
];

export async function licences(root) {
  const texts = [`Sphanorama\n\n${await readFile(join(root, 'LICENSE'), 'utf8')}`];
  for (const [name, file, pin] of PINS) {
    const version = (await readFile(join(root, file), 'utf8')).match(pin)?.[1];
    if (!version) throw new Error(`no version of ${name} in ${file}: correct tools/notices.mjs`);
    const notice = `third_party/notices/${name}-${version}.txt`;
    texts.push(
      await readFile(join(root, notice), 'utf8').catch(() => {
        throw new Error(`no ${notice}: read the notices of the version ${file} pins, and add it`);
      }),
    );
  }
  return texts.join(`\n${'='.repeat(80)}\n\n`);
}
