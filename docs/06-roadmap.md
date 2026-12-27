# 6. Roadmap

What works, what is next, what is open. How we got here is in `git log` and the
[decision records](adr/README.md).

## What works

On a phone, in the deployed app:

- **A guided capture.** The core lays out the cells for the camera's shape and guides to each one. Two
  seconds held still take a burst of five photos (ADR 0043), which it ranks by sharpness, exposure and
  how still the phone was.
- **Continuing after a reload** or after the browser was closed. The phone keeps every capture until you
  delete it, in a list that also opens the older ones (ADR 0104).
- **Looking at a cell's photos,** picking another one than the app did, or taking the cell again (ADR 0106).
- **A preview panorama,** 2048 pixels wide, that you can share or save as a file tagged as a photo sphere
  (ADR 0087). The build also says how much of the sphere is still open, and adds cells for what is missing
  (ADR 0086).

A Pixel 9 Pro XL has captured full spheres. An iPhone has opened the app and has not captured one. The preview
evens out the photos and lets them fade into each other (ADR 0111), and where two photos show a thing in
different places they meet half way (ADR 0113). Some rooms still go wrong: almost empty ones, and small ones,
because the phone swings around you ([how much](#how-accurate-it-is)). A thing near the phone can then show
twice where two photos meet. In rooms full of things that look alike, such as tiles and cupboard doors, a photo
can also lean. The first photo of a capture can come out too dark, since the camera has not adjusted to the room
yet. Saving the file has been tried in a desktop browser only, and sharing it only against a stand-in for a
phone's share sheet.

## What is next

1. **A real capture as a test.** The page can save one as a file ([05 §5.6](05-toolchain-and-testing.md)). The
   first one was measured by hand (ADR 0112), and shows somebody's home, so it is not here. *Done when* a native
   test builds a capture of a place that anybody may see, and the limits that were set in drawn rooms hold in it.
2. **A full-size panorama** (phase 2): larger photos, and seams that go round what two photos show in
   different places. *Done when* a real capture exports a file that Google Photos and a VR viewer open as a
   sphere, and the time a build takes is recorded for each kind of phone.
3. **Moving objects and partial rebuilds** (phase 3). *Done when* a person walking through the scene is
   pointed out, and retaking those cells clears them in about a tenth of the time of a full build.
4. **Speed** (phase 4). *Done when* a build on a mid-range phone meets a time we have set.
5. **Later** (phase 5): bracketed exposures, cube maps, a viewer in the app, capturing in one sweep, depth.

## How accurate it is

**The target is a median of 0.5 degrees.** Measured on twelve photos in a ring, rendered from a
photograph, with sensor directions three degrees out ([05 §5.5](05-toolchain-and-testing.md)). The app uses
ORB, the fastest.

| Detector | Pairs matched | One pair after another: median, worst | Solved as a ring: median, worst | Solved, focal length 5 to 10% wrong: median |
| --- | --- | --- | --- | --- |
| ORB | 11 of 11 | 0.052°, 0.085° | 0.027°, 0.056° | 0.026° to 0.032° |
| AKAZE | 11 of 11 | 0.037°, 0.085° | 0.041°, 0.062° | 0.039° to 0.043° |
| SIFT | 11 of 11 | 0.015°, 0.037° | 0.010°, 0.022° | 0.015° to 0.020° |

This is one ring in one large hall, with a perfect lens and no noise or blur. It says that the method
works, not how well a phone does. When `registration_accuracy_test.cpp` prints other figures, correct this
table: nothing fails when the two disagree.

Whole spheres of 32 photos in drawn rooms are harder (`whole_capture_test.cpp`, ORB):

| Room | Photos placed by their pixels | Median, worst |
| --- | --- | --- |
| Furnished | 32 | 0.08°, 0.12° |
| Where the same picture hangs twice | 30 | 0.26°, 4.2° |
| An almost empty office | 29 | 0.23°, 3.8° |
| The same office, tiled all over | 25 to 30 | 1.2° to 2.1°, 5° to 12° |
| Furnished, with the phone held 20 cm out | 32 | 1.5°, 2.2° |

A photo that matches no neighbour is placed beside them by the sensor, which is three degrees out here. And a
phone at the end of an arm in a small room still misses the target. The photos are then taken from different
places, and no rotation puts that right. What a person sees of it is how far the room jumps where two photos meet:
with a phone 25 cm out, nine borders in ten jump by less than 0.3 degrees in the furnished room and 2.1 in the office
([ADR 0113](adr/0113-photos-meet-half-way.md)). In the first real capture it was 0.6 degrees as a mean over the
borders, and 3.2 before ([ADR 0112](adr/0112-a-match-may-lie-where-a-near-thing-does.md)).

## What is open

In the [issue tracker](https://github.com/h3ll5ur7er/sphanorama/issues):
[#81](https://github.com/h3ll5ur7er/sphanorama/issues/81), a capture on an iPhone and the peak memory of one,
is what is left of the first phase.

Only written down here:

- **`main` is not protected.** The ruleset `mainProtect` names no branch and no check, so a red pull request can
  be merged, though it is not deployed. It is a setting of the repository: add the default branch, and
  require `rules`, `native`, `asan` and `web`.
- **What nobody has tried on a phone:** whether the screen stays on through a capture, going on after a phone
  call, a phone that is nearly full, and sharing the picture.
- **The field of view is a guess.** Browsers do not report it, so the page assumes 66 degrees across the
  long edge, and `CameraCapabilities` cannot say that it was assumed. A lens much narrower than that
  leaves gaps in the plan.
- **The white-balance lock has no field in `CameraCapabilities`.** The core asks for the lock and cannot
  know whether the camera has one, as it does for exposure and focus.
- **A sensor that reports turning but never a direction.** The session starts, nothing is ever captured, and
  nobody says why (ADR 0044). The page as it is cannot send such samples.
- **How an iPhone gets the app.** That the worker with the photos can send nothing away, that the app opens with
  no network, and that the core is downloaded once are tested in Chromium only (ADR 0100).
- **A phone turned during a capture.** Its photos build and the markers stay on their cells, but the plan is
  still laid for how it was held at the start, so the photos overlap less (ADR 0082).
- **Numbers that come from one phone, or from none:** the 150 ms a camera gets to settle after a lock
  (ADR 0032), how far a heading drifts in a capture (ADR 0109), how often a real capture leaves gaps.
- **Half a pixel.** OpenCV and our lens put the centre of a pixel in different places. Correcting it makes
  the table above worse, so it waits for sharper test pictures (ADR 0061).
