#pragma once

#include <cstdint>

#include "sphanorama/utilities/clock.h"

namespace sphanorama {

class SystemClock final : public IClock {
 public:
  int64_t MonotonicNs() override;
};

}  // namespace sphanorama
