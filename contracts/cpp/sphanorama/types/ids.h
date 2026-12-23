#pragma once

#include <cstdint>

namespace sphanorama {

// Strong typedefs; a NodeId must never be passable where a FrameId is expected.
template <typename Tag>
struct Id {
  uint64_t value = 0;
  friend bool operator==(Id a, Id b) { return a.value == b.value; }
  friend bool operator<(Id a, Id b) { return a.value < b.value; }
  bool valid() const { return value != 0; }
};
struct SessionTag {};
struct ProjectTag {};
struct NodeTag {};
struct FrameTag {};
struct CandidateTag {};
struct BuildTag {};
struct BufferTag {};

using SessionId   = Id<SessionTag>;
using ProjectId   = Id<ProjectTag>;
using NodeId      = Id<NodeTag>;
using FrameId     = Id<FrameTag>;
using CandidateId = Id<CandidateTag>;
using BuildId     = Id<BuildTag>;
using BufferId    = Id<BufferTag>;

}  // namespace sphanorama
