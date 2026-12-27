# Sphanorama

A web app that captures a photo sphere with a phone. You turn on the spot, the app shows you where to
point, and it takes a burst of photos at each place by itself. It then stitches them into a
panorama, on the phone. **No picture ever leaves the device.**

**Open it on a phone: <https://h3ll5ur7er.github.io/sphanorama/>**

It needs a camera and a motion sensor. One phone has captured full spheres with it so far, a Pixel 9
Pro XL.

It works today up to a preview: guided capture, picking a different photo from a burst, continuing
after a reload, and a stitched panorama 2048 pixels wide that you can share or save. Things near the phone
can still show twice where two photos meet, and there is no full-size export yet.
[The roadmap](docs/06-roadmap.md) says what comes next.

## Why

Google removed Photo Sphere from the Pixel camera. It was good, and it had three limits:

1. **One shot per position.** A blink or a passing car spoiled it for good.
2. **No retakes.** One bad spot meant capturing the whole sphere again.
3. **One maker's phones.** It should be a web address.

## Run it in five minutes

You need Git and [Node](https://nodejs.org/) 22, and nothing else. The core of the app is C++ compiled to
WebAssembly. This downloads the one the site is running, so that you do not have to build it:

```sh
git clone https://github.com/h3ll5ur7er/sphanorama.git
cd sphanorama
npm ci
node tools/fetch_core.mjs
npm run build:core        # copies the core to where the page loads it from
npm run dev               # http://localhost:5173, reloads as you edit shell/
```

This is enough to change anything in `shell/`. If you change `contracts/`, `core/` or `bridge/`, build the
core yourself, as below. If the page says that it and the app behind it "are from different updates", the
core you downloaded was built from other contracts than your checkout has. Reloading does not help here:
run the two core commands again, or build the core yourself.

**On a laptop** the page opens and says two seconds after the press that no motion sensor has answered. It
does not ask for the camera, and there is no capture. The browser tests fake a sensor.

**On a phone,** browsers allow the camera and the sensors only over HTTPS or on `localhost`. For an Android
phone on a USB cable, open `chrome://inspect/#devices` on the computer, choose "Port forwarding", and
forward port 5173 to `localhost:5173`. The phone can then open `http://localhost:5173`.

## Build all of it

| Tool | For |
| --- | --- |
| Node 22 | The page and its tests |
| CMake 3.25 or newer, Ninja, a C++20 compiler | The core, natively and for the browser |
| [`uv`](https://docs.astral.sh/uv/) | Every Python tool. It fetches Python itself |
| [Emscripten](https://emscripten.org/) 6.0.9 | The core for the browser. `tools/setup_emsdk.sh` installs this version into `~/emsdk` |

CI runs on Ubuntu. Other systems are untested.

The core builds natively, and that is how you work on it: no browser, no Emscripten.

```sh
cmake --preset native-debug
cmake --build build/native-debug
```

Then for the browser:

```sh
tools/setup_emsdk.sh                 # once
source ~/emsdk/emsdk_env.sh
cmake --preset wasm-release
cmake --build build/wasm-release
npm run build                        # the whole app, into dist/
```

The first build of each preset also downloads and compiles the parts of OpenCV we use, which takes
several minutes.

## Test it

```sh
ctest --test-dir build/native-debug -j4 --output-on-failure                     # the core
build/native-debug/bin/sphanorama_tests --gtest_filter='CaptureSession*'        # some of it
npm test                                                                        # the page's logic
npx playwright install chromium                                                 # once
npx playwright test                                                             # the built app in a browser
```

The browser tests run against `dist/`, so run `npm run build` first.

Before you push, run `tools/format.sh`, which lays the code out, and `tools/gate.sh`, which runs what CI runs
and ends with `GREEN` or `RED`. To run one part, name it: `tools/gate.sh rules`, `native`, `asan` or `web`.
With Node alone, `npm run format` lays out the page's code, and CI checks the rest.

## Release it

Every merge to `main` that passes its checks is deployed. A release is a name for one of them: raise `version`
in `package.json` in the pull request, and once its merge is deployed, tag that commit `v` and the version. The
page shows both the version and the commit under Diagnostics.

## Read next

| Document | Answers |
| --- | --- |
| [Principles](docs/00-principles.md) | How we work: tests first, documents kept true, what "done" means |
| [Scope](docs/01-scope.md) | What we are building, what we are not, and [what our words mean](docs/01-scope.md#14-glossary) |
| [Volatility map](docs/02-volatility-map.md) | Why the components are cut the way they are |
| [Architecture](docs/03-architecture.md) | The components, who may call whom, and the main use cases |
| [What runs where](docs/04-runtime-topology.md) | Threads, memory, what is stored |
| [Build and tests](docs/05-toolchain-and-testing.md) | The tools, the checks, how accuracy is measured |
| [Roadmap](docs/06-roadmap.md) | What works, what is next, what is open |
| [Decision records](docs/adr/README.md) | Why, for the choices that are expensive to reverse |
| [Contracts](contracts/README.md) | The interfaces |

The code is under the [MIT licence](LICENSE). The app also ships OpenCV and other libraries; their notices are
in the `licences.txt` it links to.
