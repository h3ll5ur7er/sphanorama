#pragma once

#include <cstdint>
#include <string>

#include "sphanorama/types/ids.h"
#include "sphanorama/types/panorama.h"

namespace sphanorama {

struct ProjectSummary {
  ProjectId id;
  std::string title;
  int64_t createdAtMs = 0;
  // The cells of its capture's plan, and how many of them hold a photo. A total of zero is "not
  // known", never "empty": there is no capture, this build cannot read it, or it was saved before
  // the cells were.
  int32_t nodesTotal = 0, nodesSatisfied = 0;
  bool hasBuild = false;
  // Whether a capture is written down here to come back to. The fact, not a promise: `Resume` may
  // still refuse it. A page reads this and does not try, since a resume that works opens the camera
  // (ADR 0036).
  bool hasSession = false;
  // Whether its photos are in a tier other than the one this store holds, or were in none, so that
  // `Resume` would refuse it: a second tab captures into a tier of its own (ADR 0063, ADR 0083).
  // False where there is no session, and where this build cannot read which tier it names.
  bool sessionInAnotherTier = false;
  // Whether this build cannot read it. The page offers one only where there is no other, to say
  // that it is kept for a version that can (ADR 0039).
  bool sessionUnreadable = false;
};

struct ExportSpec {
  EncodeSpec encode;
  // No `/` or `\`, no ASCII control character or DEL, and a stem before the extension of
  // `encode.format`, which for JPEG is `.jpg` or `.jpeg` in either case. What else one platform
  // reserves in a name — `:`, `*`, a C1 control, a device name — is the export port's to clean,
  // since only it knows the platform it saves on.
  std::string filename;
  bool share = false;   // share sheet if available, otherwise download
};

}  // namespace sphanorama
