#include "heap_budget.h"

#include <algorithm>

namespace sphanorama::bridge {

int64_t ChooseHeapCeiling(int64_t deviceMemoryBytes, int64_t linkedMaxBytes) {
  const int64_t fromDevice = deviceMemoryBytes > 0 ? deviceMemoryBytes / kDeviceMemoryShare
                                                   : kStatedCeilingBytes;

  // Before the clamp below: that a burst fits is a wish, and what the module can address is a fact.
  const int64_t wanted = std::max(fromDevice, kFloorCeilingBytes);

  // Zero says nothing of the linked heap, so nothing is clamped. Asked of the number itself, since
  // a share of a very small one is zero too. Divided before it is multiplied, which costs at most
  // two bytes and cannot overflow.
  const int64_t ceiling =
      linkedMaxBytes > 0
          ? std::min(wanted, linkedMaxBytes / kLinkedHeapDenominator * kLinkedHeapNumerator)
          : wanted;

  return std::max<int64_t>(ceiling, 1);
}

}  // namespace sphanorama::bridge
