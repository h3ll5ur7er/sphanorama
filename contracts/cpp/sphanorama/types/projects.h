#pragma once

#include <cstdint>
#include <string>

#include "sphanorama/types/ids.h"
#include "sphanorama/types/panorama.h"

namespace sphanorama {

struct ProjectSummary {
  ProjectId id;
  std::string title;
  // The cells of its capture's plan, and how many of them hold a photo. One that the device had no room
  // for is not counted, since it goes with the tab that has it in memory. A total of zero is "not
  // known", never "empty": there is no capture, this build cannot read it, or it was saved before
  // the cells were.
  int32_t nodesTotal = 0, nodesSatisfied = 0;
  // Whether a capture is written down here to come back to. The fact, not a promise: `Resume` may
  // still refuse it. A page reads this and does not try, since a resume that works opens the camera
  // (ADR 0036).
  bool hasSession = false;
  // Whether it names photos and this device has none of them, so that `Resume` would refuse it: they
  // were deleted, or taken where the browser stores no files (ADR 0083, ADR 0097). False where there is
  // no session, where this build cannot read it, and where the device cannot say.
  bool photosMissing = false;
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
