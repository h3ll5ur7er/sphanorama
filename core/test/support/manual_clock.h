#pragma once

#include <cstdint>
#include <limits>

#include "sphanorama/utilities/clock.h"

namespace sphanorama {

// A clock that stands still until a test moves it, so a dwell or a burst takes no real time.
class ManualClock final : public IClock {
 public:
  int64_t MonotonicNs() override { return elapsed_ns_; }

  // A step that is negative, or that would carry the clock past what an int64 of nanoseconds
  // holds, is ignored: the overflow is undefined, so it cannot be checked for afterwards.
  void AdvanceMs(int64_t ms) {
    if (ms <= 0 || ms > (std::numeric_limits<int64_t>::max() - elapsed_ns_) / kNsPerMs) return;
    elapsed_ns_ += ms * kNsPerMs;
  }

 private:
  static constexpr int64_t kNsPerMs = 1'000'000;
  int64_t elapsed_ns_ = 0;
};

}  // namespace sphanorama
