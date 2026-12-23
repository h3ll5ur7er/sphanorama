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
  // The cells of its capture's plan, and how many of them hold a photo. A total of zero is "not known",
  // never "empty": there is no capture, this build cannot read it, or it was saved before the cells were.
  int32_t nodesTotal = 0, nodesSatisfied = 0;
  bool hasBuild = false;
  // Whether this project has a capture session written down — something to come back to.
  //
  // The fact, not a promise: `ICaptureSessionManager::Resume` is still free to refuse this
  // document, and a client that treated the flag as a guarantee would have nowhere to put that
  // refusal. What it buys is that a page never has to *try* a resume to find out whether to
  // offer one — a successful attempt opens the camera and starts tracking, so probing commits to
  // a resume nobody asked for (ADR 0036).
  bool hasSession = false;
  // Whether that session's document names a spill tier other than the one this store holds, or
  // names frames on a store with no tier, so that `Resume` would refuse it (ADR 0035): zero
  // matches zero, but such a store adopts no frame. Only one tier is resident at a time, and a tab
  // beside the one holding it captures into a tier of its own (ADR 0063); this is how a page
  // offers the capture its own tier can give back rather than the newest anywhere (ADR 0083).
  //
  // False where there is no session, and for a document this build cannot read, which cannot say
  // which tier it names; that one says so below.
  bool sessionInAnotherTier = false;
  // Whether that session's document is one this build cannot read. It is offered only where no
  // readable capture in this tier is, so its refusal can say it is kept for a build that can read
  // it (ADR 0039) without hiding a capture this tier can give back (ADR 0083).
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
