#include "support/fake_image_codec_access.h"

#include <iterator>
#include <utility>

namespace sphanorama {
namespace {
constexpr const char* kComponent = "FakeImageCodecAccess";
// A four-byte header, then the pixels, so a test can tell an encoding from the frame it was made of.
constexpr uint8_t kMagic[4] = {'S', 'P', 'H', '0'};
}  // namespace

FakeImageCodecAccess::FakeImageCodecAccess(std::shared_ptr<IFrameStoreAccess> store)
    : store_(store ? std::move(store) : std::make_shared<MemoryFrameStoreAccess>(1 << 22)) {}

Result<std::vector<uint8_t>> FakeImageCodecAccess::Encode(const FrameRef& frame,
                                                          const EncodeSpec& spec) {
  ++encode_calls_;
  if (refusal_ != StatusCode::Ok) {
    return Err<std::vector<uint8_t>>(refusal_, kComponent, "this codec refuses every encode");
  }
  auto pinned = store_->Pin(frame);
  if (!pinned.ok()) return pinned.status;

  std::vector<uint8_t> out(std::begin(kMagic), std::end(kMagic));
  out.insert(out.end(), pinned.value.begin(), pinned.value.end());
  if (auto released = store_->Release(frame); !released.ok()) return released;

  last_spec_ = spec;
  return Ok(std::move(out));
}

}  // namespace sphanorama
