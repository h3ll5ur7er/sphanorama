#include "utilities/utf8.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace sphanorama {

bool IsUtf8(std::string_view bytes) {
  // The least character each length may spell, by how many bytes follow the first.
  constexpr std::array<uint32_t, 4> kLeast = {0, 0x80, 0x800, 0x10000};
  size_t at = 0;
  while (at < bytes.size()) {
    const auto lead = static_cast<uint8_t>(bytes[at++]);
    if (lead < 0x80) continue;
    if (lead < 0xC0 || lead > 0xF7) return false;
    const size_t following = lead >= 0xF0 ? 3 : lead >= 0xE0 ? 2 : 1;
    if (bytes.size() - at < following) return false;
    uint32_t character = lead & (0x3Fu >> following);
    for (size_t i = 0; i < following; ++i) {
      const auto next = static_cast<uint8_t>(bytes[at++]);
      if ((next & 0xC0) != 0x80) return false;
      character = (character << 6) | (next & 0x3Fu);
    }
    const bool surrogate = character >= 0xD800 && character <= 0xDFFF;
    if (character < kLeast[following] || character > 0x10FFFF || surrogate) return false;
  }
  return true;
}

}  // namespace sphanorama
