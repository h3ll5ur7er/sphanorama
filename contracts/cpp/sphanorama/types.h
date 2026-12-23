// Every shared value type, in one include. The declarations are in types/, by topic.
//
// tools/contract_gen.py parses those headers into the TypeScript mirror and both halves of the
// wire codec — a generated binary format, not FlatBuffers and not JSON (ADR 0009, ADR 0013).
// Editing any of those outputs by hand is a drift check away from a red build.
// Pure data: no behaviour, no ownership of pixels, safe to cross the WASM boundary. Data has no
// layer, which is why a value two engine contracts share lives here rather than in either's header.
#pragma once

#include "sphanorama/types/ids.h"
#include "sphanorama/types/status.h"
#include "sphanorama/types/geometry.h"
#include "sphanorama/types/motion.h"
#include "sphanorama/types/frames.h"
#include "sphanorama/types/plan.h"
#include "sphanorama/types/candidates.h"
#include "sphanorama/types/guidance.h"
#include "sphanorama/types/build.h"
#include "sphanorama/types/panorama.h"
#include "sphanorama/types/pose.h"
#include "sphanorama/types/selection.h"
#include "sphanorama/types/registration.h"
#include "sphanorama/types/compositing.h"
#include "sphanorama/types/devices.h"
#include "sphanorama/types/projects.h"
