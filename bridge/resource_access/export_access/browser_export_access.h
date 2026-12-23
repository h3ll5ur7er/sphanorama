#pragma once

#include "sphanorama/resource_access/export_access.h"

namespace sphanorama::bridge {

// IExportAccess over the page: the worker's host posts it the file, and the page shares or downloads it.
// Only a page may do either, and a share only while a person's press is recent, so what comes of it is
// known there and not here.
class BrowserExportAccess final : public IExportAccess {
 public:
  Status Save(std::string_view filename, std::string_view mimeType,
              std::span<const uint8_t> bytes) override;
  // What the page found out about its browser when it started (ADR 0014).
  Result<bool> CanShare() override;
  Status Share(std::string_view filename, std::string_view mimeType,
               std::span<const uint8_t> bytes) override;
};

}  // namespace sphanorama::bridge
