#include "utilities/session_document.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <concepts>
#include <cstdlib>
#include <iomanip>
#include <set>
#include <sstream>
#include <system_error>

#include "utilities/quaternion.h"

namespace sphanorama {
namespace {
constexpr int kSessionVersion = 3;
// Still read, and replanned on resume: it predates the cell lines, and refusing it would strand
// every capture in flight when the build that writes them arrives (ADR 0077).
constexpr int kPlanlessVersion = 2;

// 17 significant digits is what a double needs to come back bit for bit, and a pose that drifted in
// the last place on every reload would slowly lose the direction its cell was shot in.
std::string Digits(double value) {
  std::ostringstream out;
  out << std::setprecision(17) << value;
  return out.str();
}

// A photo is ranked by its measurements, and a NaN among them leaves the ranking with no order. So one
// that is not a number is written as zero, which is "not measured", and is damage where it is read.
std::string Measurement(double value) { return Digits(std::isfinite(value) ? value : 0.0); }

// Whatever `Digits` writes, a NaN and an infinity too, which `>>` would refuse.
bool ReadDouble(std::istringstream& in, double& out) {
  std::string token;
  if (!(in >> token)) return false;
  char* end = nullptr;
  out = std::strtod(token.c_str(), &end);
  return end == token.c_str() + token.size();
}

template <std::same_as<double>... Doubles>
bool ReadDoubles(std::istringstream& in, Doubles&... out) {
  return (ReadDouble(in, out) && ...);
}

template <std::same_as<double>... Doubles>
bool ReadMeasurements(std::istringstream& in, Doubles&... out) {
  return ((ReadDouble(in, out) && std::isfinite(out)) && ...);
}

bool Skip(std::istringstream& in, int fields) {
  std::string unread;
  for (int i = 0; i < fields; ++i) {
    if (!(in >> unread)) return false;
  }
  return true;
}

template <typename Enum>
bool ReadEnum(std::istringstream& in, int limit, Enum& out) {
  int raw = -1;
  if (!(in >> raw) || raw < 0 || raw >= limit) return false;
  out = static_cast<Enum>(raw);
  return true;
}

}  // namespace

std::string EncodeSessionDocument(const SessionDocument& stored) {
  std::ostringstream out;
  out << "sphanorama-session " << kSessionVersion << '\n';
  out << "session " << stored.session << ' ' << stored.nextCandidate << '\n';
  // A line of its own rather than a field on the session line: it is a statement about the tier
  // the frames are in, not about the session's counters, and the two are written from different
  // places.
  out << "tier " << stored.generation << '\n';
  out << "lens " << stored.lens.width << ' ' << stored.lens.height << '\n';
  out << "spec " << static_cast<int>(stored.spec.strategy)
      << ' ' << Digits(stored.spec.horizontalFovDeg)
      << ' ' << Digits(stored.spec.verticalFovDeg)
      << ' ' << Digits(stored.spec.overlapTarget)
      << ' ' << Digits(stored.spec.acceptanceConeDeg)
      << ' ' << (stored.spec.coverPoles ? 1 : 0)
      << ' ' << static_cast<int>(stored.spec.motion) << '\n';

  for (const CoverageNode& node : stored.nodes) {
    out << "cell " << node.id.value << ' ' << node.ringIndex
        << ' ' << Digits(node.targetOrientation.w) << ' ' << Digits(node.targetOrientation.x)
        << ' ' << Digits(node.targetOrientation.y) << ' ' << Digits(node.targetOrientation.z)
        << ' ' << Digits(node.acceptanceConeDeg) << '\n';
  }

  // Four places hold a zero that nothing reads: a flag and three scores no reader wanted. Kept, so that
  // this build and the one before it can open each other's captures. The brightness has the place after
  // the sharpness, which every earlier build wrote as zero: the blur it was for was never measured.
  for (const Candidate& candidate : stored.candidates) {
    const FrameRef& frame = candidate.frame;
    const PoseSample& pose = candidate.pose;
    const QualityScore& quality = candidate.quality;
    out << "candidate " << candidate.id.value << ' ' << candidate.node.value
        << ' ' << frame.id.value << ' ' << frame.buffer.value
        << ' ' << static_cast<int>(frame.format)
        << ' ' << frame.width << ' ' << frame.height << ' ' << frame.stride
        << ' ' << frame.timestampNs << ' ' << frame.contentHash
        << ' ' << pose.timestampNs
        << ' ' << Digits(pose.orientation.w) << ' ' << Digits(pose.orientation.x)
        << ' ' << Digits(pose.orientation.y) << ' ' << Digits(pose.orientation.z)
        << ' ' << Measurement(pose.angularVelocity.x) << ' ' << Measurement(pose.angularVelocity.y)
        << ' ' << Measurement(pose.angularVelocity.z) << ' ' << Digits(pose.confidence) << " 0"
        << ' ' << Measurement(quality.sharpness) << ' ' << Measurement(quality.meanLuma)
        << ' ' << Measurement(quality.exposureAgreement) << " 0 0 0\n";
  }
  return out.str();
}

bool DecodeSessionDocument(const std::string& text, SessionDocument& out) {
  // From nothing, whatever the caller handed in: a cell or candidate left over from an earlier read
  // would be read as this document's, and would make one that lost its cells look whole.
  out = SessionDocument{};
  std::istringstream lines(text);
  std::string line;

  if (!std::getline(lines, line)) return false;
  int version = 0;
  {
    std::istringstream header(line);
    std::string tag;
    if (!(header >> tag >> version) || tag != "sphanorama-session"
        || (version != kSessionVersion && version != kPlanlessVersion)) {
      return false;
    }
  }

  // Nothing may be left over on a line once this build has read what it knows about. A trailing
  // field is a document from a shape this one does not have, and the version gate is the only
  // sanctioned way to read one of those — taking the prefix that fits is how a session comes back
  // missing whatever the extra field was there to say.
  const auto exhausted = [](std::istringstream& in) {
    std::string extra;
    return !(in >> extra);
  };

  bool sawSession = false, sawLens = false, sawSpec = false, sawTier = false;
  std::set<uint64_t> candidates, frames;
  while (std::getline(lines, line)) {
    if (line.empty()) continue;
    std::istringstream in(line);
    std::string tag;
    in >> tag;
    if (tag == "session") {
      if (!(in >> out.session >> out.nextCandidate)) return false;
      // Zero is not an identity: `Id::valid()` is `value != 0` and every counter in this codebase
      // starts at 1. A document carrying one is one this build cannot honour, and restoring it
      // would seat the session under a name nothing can legitimately hold.
      // The session's own identity is bounded like a candidate's, by what crosses to the page as a
      // double exactly. How near that `Resume` will step a counter is its own, tighter rule.
      if (!IssuableIdentity(out.session) || out.nextCandidate == 0) return false;
      if (!exhausted(in)) return false;
      sawSession = true;
    } else if (tag == "tier") {
      // Zero is legal here, unlike the identities above: it is what a host with no spill tier
      // reports, and a document written against one has to be able to say so.
      if (!(in >> out.generation)) return false;
      if (!exhausted(in)) return false;
      sawTier = true;
    } else if (tag == "lens") {
      if (!(in >> out.lens.width >> out.lens.height)) return false;
      if (!exhausted(in)) return false;
      sawLens = true;
    } else if (tag == "spec") {
      int coverPoles = 0;
      if (!ReadEnum(in, 3, out.spec.strategy)) return false;
      if (!(in >> out.spec.horizontalFovDeg >> out.spec.verticalFovDeg >> out.spec.overlapTarget
               >> out.spec.acceptanceConeDeg >> coverPoles)) {
        return false;
      }
      if (!ReadEnum(in, 4, out.spec.motion)) return false;
      out.spec.coverPoles = coverPoles != 0;
      if (!exhausted(in)) return false;
      sawSpec = true;
    } else if (tag == "cell" && version == kSessionVersion) {
      // Read here and judged with the rest of the plan below, by the rule a writer is held to too.
      CoverageNode node;
      if (!(in >> node.id.value >> node.ringIndex >> node.targetOrientation.w
               >> node.targetOrientation.x >> node.targetOrientation.y
               >> node.targetOrientation.z >> node.acceptanceConeDeg)) {
        return false;
      }
      if (!exhausted(in)) return false;
      out.nodes.push_back(node);
    } else if (tag == "candidate") {
      Candidate candidate;
      if (!(in >> candidate.id.value >> candidate.node.value
               >> candidate.frame.id.value >> candidate.frame.buffer.value)) {
        return false;
      }
      if (!ReadEnum(in, 7, candidate.frame.format)) return false;
      if (!(in >> candidate.frame.width >> candidate.frame.height >> candidate.frame.stride
               >> candidate.frame.timestampNs >> candidate.frame.contentHash
               >> candidate.pose.timestampNs)) {
        return false;
      }
      Quat& orientation = candidate.pose.orientation;
      Vec3& rate = candidate.pose.angularVelocity;
      QualityScore& quality = candidate.quality;
      if (!ReadDoubles(in, orientation.w, orientation.x, orientation.y, orientation.z)
          || !ReadMeasurements(in, rate.x, rate.y, rate.z)
          || !ReadDoubles(in, candidate.pose.confidence) || !Skip(in, 1)
          || !ReadMeasurements(in, quality.sharpness, quality.meanLuma, quality.exposureAgreement)
          || !Skip(in, 3)) {
        return false;
      }
      // Same rule as the session line above, and it matters more here: a candidate or frame under
      // an invalid identity is one the store would be asked to adopt, and the first thing to go
      // wrong with it would go wrong a long way from this document.
      // A frame's too, which crosses to the spill sink as a double.
      if (!IssuableIdentity(candidate.id.value) || !candidate.node.valid()
          || !IssuableIdentity(candidate.frame.id.value)
          || !candidate.frame.buffer.valid()) {
        return false;
      }
      // Two candidates under one identity are one to a ranking, which drops the other and leaves its
      // frame in the store for good. One frame under two is let go by either, from under the other.
      if (!candidates.insert(candidate.id.value).second
          || !frames.insert(candidate.frame.id.value).second) {
        return false;
      }
      // A pose `Refine` would refuse keeps its frame and loses its claim, since one such pose would
      // fail every build of the capture, and refusing the document would lose the sphere (ADR 0065).
      if (PoseSampleDefect(candidate.pose)) candidate.pose.confidence = 0.0;
      if (!exhausted(in)) return false;
      out.candidates.push_back(candidate);
    } else {
      // An unknown tag is a document from a shape this build does not have, which the version
      // line should already have caught. Refusing rather than skipping keeps that the only way a
      // newer document can be read, instead of half-read.
      return false;
    }
  }
  // The tier line is required, not defaulted. A document that does not say which capture it
  // belongs to is exactly the document this build must not act on, and a missing line reading as
  // zero would make it look like one written on a host with no tier at all.
  if (!(sawSession && sawLens && sawSpec && sawTier)) return false;
  // A version-3 document's cells are acted on with no planner to vouch for them, so they have to be
  // a plan a resume could take; one with none lost them.
  if (version == kSessionVersion && PlanDefect(out.nodes, out.spec)) return false;

  // The candidates win where the two disagree, for the same reason the spill index's slots beat
  // its high-water mark (ADR 0030): only the candidates are acted on. A counter that has fallen
  // behind them — a write torn between the candidate lines and the session line — would have the
  // next burst issue ids naming frames the cell is already holding, and a cell with two
  // candidates under one id has two frames as far as everything downstream can tell. Raised
  // rather than refused, because nothing is lost by raising it and a capture is lost by refusing.
  for (const Candidate& candidate : out.candidates) {
    out.nextCandidate = std::max(out.nextCandidate, candidate.id.value + 1);
  }
  return true;
}

std::optional<std::string> SpecDefect(const CapturePlanSpec& spec) {
  if (!(spec.horizontalFovDeg > 0.0 && spec.horizontalFovDeg < 180.0
        && spec.verticalFovDeg > 0.0 && spec.verticalFovDeg < 180.0)) {
    return "a field of view that is not a lens";
  }
  if (!(spec.overlapTarget >= 0.0 && spec.overlapTarget < 1.0)) {
    return "an overlap outside [0, 1)";
  }
  if (!(spec.acceptanceConeDeg > 0.0
        && spec.acceptanceConeDeg < std::min(spec.horizontalFovDeg, spec.verticalFovDeg) / 2.0)) {
    return "an acceptance cone no frame could be taken in";
  }
  return std::nullopt;
}

bool FilesEveryCandidate(const std::vector<CoverageNode>& nodes,
                         const std::vector<Candidate>& candidates) {
  return std::all_of(candidates.begin(), candidates.end(), [&](const Candidate& candidate) {
    return std::any_of(nodes.begin(), nodes.end(), [&](const CoverageNode& cell) {
      return cell.id.value == candidate.node.value;
    });
  });
}

std::optional<std::string> PlanDefect(const std::vector<CoverageNode>& nodes,
                                      const CapturePlanSpec& spec) {
  if (nodes.empty()) return "no cells";
  if (nodes.size() > kMostCellsAPlanHolds) return "more cells than a plan may hold";
  std::set<uint64_t> ids;
  for (const CoverageNode& node : nodes) {
    if (!IssuableIdentity(node.id.value)) return "a cell under an identity no counter issues";
    if (node.ringIndex < 0) return "a cell on a ring below zero";
    // A unit quaternion, as the planners write one: the page draws a cell from its target without
    // normalising it, so a scaled one is drawn tens of degrees from where the core aims.
    if (!IsUsableRotation(node.targetOrientation)
        || std::abs(Norm(node.targetOrientation) - 1.0) > 1e-9) {
      return "a cell whose target is not a unit rotation";
    }
    // No wider than the capture asked for: a wider cone arms a burst on a cell the camera is
    // nowhere near. And under a right angle whatever the spec says, so that this is true of a cell
    // by itself: nothing here holds the spec to a rule, and a cone as wide as a spec of 1e300
    // accepts a camera aimed anywhere. The manager holds the spec to a tighter bound on every path
    // into its plan; this is for a caller that asks nothing else. Written to refuse a NaN, though
    // no standard library reads one.
    if (!(node.acceptanceConeDeg > 0.0 && node.acceptanceConeDeg < 90.0
          && node.acceptanceConeDeg <= spec.acceptanceConeDeg)) {
      return "a cell whose cone is not inside the capture's";
    }
    if (!ids.insert(node.id.value).second) return "two cells under one identity";
  }
  return std::nullopt;
}

std::string SelectionDocumentKey(NodeId node) {
  return "selection/" + std::to_string(node.value);
}

std::optional<CandidateId> ParseSelectionDocument(const std::string& text) {
  uint64_t chosen = 0;
  const auto* const end = text.data() + text.size();
  const auto parsed = std::from_chars(text.data(), end, chosen);

  // Three clauses answering three questions — did it parse, was all of it a number, is the number
  // a legal identity — and no input makes the first of them the deciding one: `from_chars` leaves
  // `chosen` untouched when it fails, and `chosen` starts at zero, so the third catches whatever
  // the first would have. That overlap is deliberate rather than dead. The third is a rule about
  // *content* and would still be needed if the parse could not fail; the first is what makes the
  // zero initialiser not load-bearing, and dropping it would leave the refusal of an overflowing
  // document resting on a standard guarantee about a variable nobody assigned.
  if (parsed.ec != std::errc{} || parsed.ptr != end || !IdentityWithHeadroom(chosen)) {
    return std::nullopt;
  }
  return CandidateId{chosen};
}

}  // namespace sphanorama
