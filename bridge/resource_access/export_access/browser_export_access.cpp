#include "resource_access/export_access/browser_export_access.h"

#include <emscripten/emscripten.h>

namespace sphanorama::bridge {
namespace {

constexpr const char* kComponent = "BrowserExportAccess";

// clang-format off: JavaScript, in which `===` would come out as `== =`
EM_JS(int32_t, host_can_share, (), {
  return Module.sphHost && Module.sphHost.canShare && Module.sphHost.canShare() ? 1 : 0;
});

// 1 once the page has been sent a copy, 0 with no host that takes one, -1 where it could not be sent.
// Caught here, because an error that got out of a host function would end the core (ADR 0091), and a
// browser short of memory throws at the copy.
EM_JS(int32_t, host_take_file, (const char* name, int32_t nameSize, const char* type, int32_t typeSize,
                                const uint8_t* bytes, int32_t size, int32_t share), {
  if (!Module.sphHost || !Module.sphHost.takeFile) return 0;
  const text = (at, length) => new TextDecoder().decode(HEAPU8.slice(at, at + length));
  try {
    Module.sphHost.takeFile({
      name: text(name, nameSize), type: text(type, typeSize), share: !!share,
      bytes: HEAPU8.slice(bytes, bytes + size),
    });
    return 1;
  } catch (cause) {
    console.error('sphanorama: a file could not be handed to the page', cause);
    return -1;
  }
});
// clang-format on

Status HandOver(std::string_view filename, std::string_view mimeType,
                std::span<const uint8_t> bytes, bool share) {
  if (filename.empty()) return Fail(StatusCode::InvalidArgument, kComponent, "filename is empty");
  const int32_t taken = host_take_file(filename.data(), static_cast<int32_t>(filename.size()),
                                       mimeType.data(), static_cast<int32_t>(mimeType.size()),
                                       bytes.data(), static_cast<int32_t>(bytes.size()), share);
  if (taken == 0) return Fail(StatusCode::Unsupported, kComponent, "no page here takes a file");
  if (taken < 0) {
    return Fail(StatusCode::Internal, kComponent, "the file could not be handed to the page");
  }
  return Status::Ok();
}

}  // namespace

Status BrowserExportAccess::Save(std::string_view filename, std::string_view mimeType,
                                 std::span<const uint8_t> bytes) {
  return HandOver(filename, mimeType, bytes, false);
}

Result<bool> BrowserExportAccess::CanShare() {
  return Ok(host_can_share() != 0);
}

Status BrowserExportAccess::Share(std::string_view filename, std::string_view mimeType,
                                  std::span<const uint8_t> bytes) {
  if (host_can_share() == 0) {
    return Fail(StatusCode::Unsupported, kComponent, "this browser does not share files");
  }
  return HandOver(filename, mimeType, bytes, true);
}

}  // namespace sphanorama::bridge
