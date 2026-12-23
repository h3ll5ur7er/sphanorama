#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "sphanorama/types.h"

namespace sphanorama {

// What a tab leaves behind: a flat text document, which can be read in a debugger. Not the
// generated codec, which belongs to the boundary and changes with it (ADR 0013).
//
// `CaptureSessionManager` writes it, and all three managers read the whole of it: that one to
// resume, `PanoramaBuildManager` to build from, and `ProjectManager` to say which captures can be
// resumed.
//
// Versioned by its first line, and refused rather than guessed at where this build does not know
// the version. Version 1 did not say which tier its frames are in, so it is not read (ADR 0035).
// Version 2 had no cells, and is: its plan can be laid again from its spec (ADR 0077).
inline constexpr const char* kSessionDocumentKey = "session";

struct SessionDocument {
  uint64_t session = 0;
  uint64_t nextCandidate = 1;
  CapturePlanSpec spec;
  // The plan the candidates below were captured against. Taken as it stands, since a cell's
  // identity means nothing in the plan a later build would lay (ADR 0077). Empty only in a
  // version-2 document.
  std::vector<CoverageNode> nodes;
  // Each cell's candidates best first. A build takes the first whose pose was measured, where
  // nobody picked one (ADR 0070).
  std::vector<Candidate> candidates;
  // The frames of these that the disk had not taken when this was written. They are named all the same,
  // so that a build in this tab has them, and a tab that comes later does not find them.
  std::set<uint64_t> unsaved;
};

// Two bounds, a gap apart, because a counter stepped past the last identity one admits must not
// issue past the other (ADR 0070).
//
// What a reader accepts: not zero, which is "none", and below 2^53, since an identity crosses to
// the page — and to the spill sink — as a double, and one past that arrives as its neighbour's.
inline bool IssuableIdentity(uint64_t id) { return id != 0 && id < (uint64_t{1} << 53); }
// What a counter may be stepped past — a document's identities on `Resume`, a recorded pick — and
// so what `Resume` takes back: below 2^52, half the range short of what a reader accepts, which no
// capture comes near issuing. No bound alone keeps a counter clear of it, since a counter stepped
// past the last identity a bound admits issues the first it refuses; what does is that the one door
// the page writes through, `SetSelection`, names only a candidate a capture has already issued.
inline bool IdentityWithHeadroom(uint64_t id) { return id != 0 && id < (uint64_t{1} << 52); }

std::string EncodeSessionDocument(const SessionDocument& stored);

// The most cells a plan holds: more than this is over an hour at a two-second dwell (ADR 0076).
// Laid by the planner as its limit, and asked of cells a fill appends (ADR 0086).
inline constexpr size_t kMostCellsAPlanHolds = 2000;

// What makes cells no plan a resume could take, or nothing: there are some and no more than
// `kMostCellsAPlanHolds`, each under an identity of its own that a counter issues, on a ring, aimed
// by a unit rotation, with a cone inside the capture's and under a right angle.
//
// Asked of a document's cells as they are read, and of any plan before it is written down, so that
// what is written is what can be read back whichever planner laid it (ADR 0077, ADR 0085, ADR
// 0086).
std::optional<std::string> PlanDefect(const std::vector<CoverageNode>& nodes,
                                      const CapturePlanSpec& spec);

// What makes a spec one no plan could be laid from, or nothing: a field of view short of 180
// degrees, where a lens stops existing, an overlap below one, and a cone narrower than half the
// frame, past which a frame aimed at the cone's edge misses its own cell.
std::optional<std::string> SpecDefect(const CapturePlanSpec& spec);

// Whether every candidate is filed under one of these cells. The decoder does not check it, and a
// candidate under a cell the plan lacks is one coverage counts and nothing can aim at (ADR 0077).
bool FilesEveryCandidate(const std::vector<CoverageNode>& nodes,
                         const std::vector<Candidate>& candidates);

// All or nothing: a line it does not understand fails the whole read, since a capture that came
// back without the cells of the lines that were damaged would not say so.
bool DecodeSessionDocument(const std::string& text, SessionDocument& out);

// Where `ProjectManager` records a cell's manual pick: a document each, so that setting one does
// not rewrite the others.
std::string SelectionDocumentKey(NodeId node);

// The candidate a selection document names, or nothing where it names none a counter could issue:
// the store outlives the process, and anything with the origin's storage can edit it.
std::optional<CandidateId> ParseSelectionDocument(const std::string& text);

}  // namespace sphanorama
