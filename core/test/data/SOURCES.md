# Where the test data comes from

## `panoramas/small_hangar_01_1k.jpg`

"[Small Hangar 01](https://polyhaven.com/a/small_hangar_01)" by HDRI Haven, now Poly Haven, under
[CC0 1.0](https://creativecommons.org/publicdomain/zero/1.0/). Equirectangular, 1024 by 512.

Copied byte for byte on 2026-09-13 from `packages/modelviewer.dev/assets/small_hangar_01_1k.jpg` in
<https://github.com/google/model-viewer> at commit `297ed2bdbea0c8f921d985ff0c71afd3a819e12e`. The file
`packages/modelviewer.dev/ATTRIBUTIONS.md` there gives the licence, and names this file:

> small_hangar_01_1k.jpg by HDRI Haven licensed under CC0 (source) Originally in HDR format

SHA-256 `46da9d9beeaad03578bb90ddfb3ba3b80e901d79a0dcea98a3f38390dc6111f1`. CC0 sets no conditions, so
what is rendered from this photograph is ours to license.

## `synthetic-ring-4/`

Four frames this repository rendered of a checkerboard it computed, under the repository's own
licence. To write them again:

    uv run --locked --group datasets tools/synth_dataset.py --out core/test/data/synthetic-ring-4 --frames 4 --width 48 --height 36

`tools/test_synth_dataset.py` fails when the renderer no longer writes these bytes.
