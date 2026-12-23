#pragma once
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "sphanorama/resource_access/frame_store_access.h"

namespace sphanorama {

// A frame store that says a frame is in the tier it is told to name, and writes down every
// `Demote`. The real store refuses `GpuTexture` (ADR 0020), so whether a caller puts a frame back
// in a tier it does not know cannot be tested against it. Pixels come from the real store
// underneath.
class RecordingFrameStoreAccess final : public IFrameStoreAccess {
 public:
  explicit RecordingFrameStoreAccess(IFrameStoreAccess& real) : real_(real) {}

  /** Report this tier for every frame, whatever the store underneath thinks. */
  void ClaimResidency(Residency tier) { claimed_ = tier; }

  const std::vector<Residency>& demotions() const { return demotions_; }

  // A store that will not let a frame go, or put it back. The real one refuses neither for a frame
  // it holds.
  void RefuseReleases(bool refuse) { refuse_releases_ = refuse; }
  void RefuseDemotions(bool refuse) { refuse_demotions_ = refuse; }
  // A store that cannot say where a frame is, which is not the same as saying it is gone.
  void RefuseResidency(bool refuse) { refuse_residency_ = refuse; }

  Result<FrameRef> Allocate(int32_t width, int32_t height, PixelFormat format) override {
    return real_.Allocate(width, height, format);
  }
  Result<std::span<uint8_t>> Pin(const FrameRef& frame) override { return real_.Pin(frame); }
  Status Release(const FrameRef& frame) override {
    if (refuse_releases_) return Fail(StatusCode::Internal, "RecordingFrameStoreAccess", "no");
    return real_.Release(frame);
  }

  Result<Residency> ResidencyOf(const FrameRef& frame) override {
    if (refuse_residency_) {
      return Err<Residency>(StatusCode::Internal, "RecordingFrameStoreAccess", "no");
    }
    if (claimed_.has_value()) return Ok(*claimed_);
    return real_.ResidencyOf(frame);
  }

  Status Demote(const FrameRef& frame, Residency target) override {
    demotions_.push_back(target);
    if (refuse_demotions_) return Fail(StatusCode::Internal, "RecordingFrameStoreAccess", "no");
    // Forwarded, so a demotion the real store would refuse is refused here too.
    return real_.Demote(frame, target);
  }

  Status Adopt(const FrameRef& frame) override { return real_.Adopt(frame); }
  Status Forget(const FrameRef& frame) override { return real_.Forget(frame); }
  Status Open(ProjectId project) override { return real_.Open(project); }
  Status Remove(ProjectId project) override { return real_.Remove(project); }
  Result<bool> HasPhotosOf(ProjectId project) override { return real_.HasPhotosOf(project); }
  Result<bool> Has(const FrameRef& frame) override { return real_.Has(frame); }

 private:
  IFrameStoreAccess& real_;
  std::optional<Residency> claimed_;
  std::vector<Residency> demotions_;
  bool refuse_releases_ = false;
  bool refuse_demotions_ = false;
  bool refuse_residency_ = false;
};

}  // namespace sphanorama
