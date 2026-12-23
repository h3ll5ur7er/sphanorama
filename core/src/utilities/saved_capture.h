#pragma once

#include <cstdint>
#include <string>

#include "sphanorama/types.h"
#include "utilities/session_document.h"

namespace sphanorama {

// What the stored documents say about a project and its capture, answered once for every manager
// (ADR 0094). Each function is handed what a store answered, because a utility calls no store; and
// `component` names the manager asking, since that is who the refusal comes from.

inline constexpr const char* kTitleKey = "title";

// Whether a project is there, from the read of its title. The title makes it one: `Create` writes
// it first and nothing else does, so a capture under an id without one belongs to a project that
// was deleted or never made. `NotFound` for that, and the store's own status where it could not
// say.
Status ProjectExists(ProjectId project, const Result<std::string>& title, const char* component);

// The capture in a project, from the read of its session document. `NotFound` where there is none,
// `Unsupported` for one this build cannot read, and the store's own status where it could not say.
Result<SessionDocument> ReadCapture(ProjectId project, const Result<std::string>& document,
                                    const char* component);

// Whether the tier the store holds is the one this capture's frames went into. To be asked before
// any frame is looked up: identities start again at 1 with every page, so a frame found by its
// identity in another tier is another capture's photo (ADR 0035). A store with no tier, which
// answers zero, holds the frames of no document.
bool TierHolds(uint64_t tier, const SessionDocument& capture);

}  // namespace sphanorama
