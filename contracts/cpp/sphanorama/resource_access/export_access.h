#pragma once
#include <span>
#include <string_view>
#include "sphanorama/types.h"

namespace sphanorama {

// V15 — how a result leaves the device.
//
// `Ok` from `Save` or `Share` means that the platform has a copy of the whole file and hands it on; for a
// browser that is the page. It does not mean that somebody took it: a share sheet answers when a person has
// touched it, and no call here can wait for that (ADR 0018). `InvalidArgument` for a file with no
// name, and `Unsupported` where nothing can take a file, and for a share where `CanShare` says no.
// @boundary
class IExportAccess {
 public:
  virtual ~IExportAccess() = default;

  virtual Status Save(std::string_view filename, std::string_view mimeType,
                      std::span<const uint8_t> bytes) = 0;
  virtual Result<bool> CanShare() = 0;
  virtual Status Share(std::string_view filename, std::string_view mimeType,
                       std::span<const uint8_t> bytes) = 0;
};

}  // namespace sphanorama
