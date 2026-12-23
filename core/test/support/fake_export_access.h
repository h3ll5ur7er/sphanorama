#pragma once

#include <memory>
#include <string>
#include <vector>

#include "sphanorama/resource_access/export_access.h"

namespace sphanorama {

// Records what left the device. Export is the one place bytes escape, so a test asserting
// "nothing was exported" is as useful as one asserting the filename and payload.
class FakeExportAccess final : public IExportAccess {
 public:
  struct Artifact {
    std::string filename;
    std::string mimeType;
    std::vector<uint8_t> bytes;
    bool shared = false;
  };

  explicit FakeExportAccess(bool canShare = true) : can_share_(canShare) {}

  Status Save(std::string_view filename, std::string_view mimeType,
              std::span<const uint8_t> bytes) override;
  Result<bool> CanShare() override;
  Status Share(std::string_view filename, std::string_view mimeType,
               std::span<const uint8_t> bytes) override;

  const std::vector<Artifact>& artifacts() const { return artifacts_; }
  // Every save and share refused with `code`; `Ok` restores them.
  void RefuseExports(StatusCode code) { refusal_ = code; }
  // Asking whether it can share refused with `code`, as a device that cannot say would; `Ok`
  // restores it.
  void RefuseCanShare(StatusCode code) { can_share_refusal_ = code; }

 private:
  bool can_share_;
  std::vector<Artifact> artifacts_;
  StatusCode refusal_ = StatusCode::Ok;
  StatusCode can_share_refusal_ = StatusCode::Ok;
};

struct FakeExportAccessFactory {
  static std::unique_ptr<IExportAccess> Create(bool canShare) {
    return std::make_unique<FakeExportAccess>(canShare);
  }
  static std::vector<FakeExportAccess::Artifact> Taken(IExportAccess& exporter) {
    return static_cast<FakeExportAccess&>(exporter).artifacts();
  }
};

}  // namespace sphanorama
