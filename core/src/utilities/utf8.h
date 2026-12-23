#pragma once

#include <string_view>

namespace sphanorama {

// Whether these bytes are text a page can hold: UTF-8 with no overlong form, no surrogate, nothing
// past U+10FFFF and nothing cut short. A JavaScript string holds characters rather than bytes, so
// anything else that goes to the page comes back changed.
bool IsUtf8(std::string_view bytes);

}  // namespace sphanorama
