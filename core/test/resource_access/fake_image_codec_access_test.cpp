// What the fake codec tells a test about the encode it was asked for.
#include <gtest/gtest.h>

#include <memory>

#include "support/fake_image_codec_access.h"

namespace sphanorama {
namespace {

TEST(FakeCodec, RemembersWhetherGPanoMetadataWasRequested) {
  // Without the GPano block an export is a wide photo, not a sphere — the difference between
  // the product working and not, and invisible in the pixels.
  auto store = std::make_shared<MemoryFrameStoreAccess>(1 << 22);
  FakeImageCodecAccess codec(store);
  auto frame = store->Allocate(4, 1, PixelFormat::RGBA8);
  ASSERT_TRUE(frame.ok());

  EncodeSpec spec;
  spec.attachGPanoXmp = true;
  spec.format = EncodeFormat::Avif;
  ASSERT_TRUE(codec.Encode(frame.value, spec).ok());
  EXPECT_TRUE(codec.LastEncodeCarriedGPano());
  EXPECT_EQ(codec.LastFormat(), EncodeFormat::Avif);
}

}  // namespace
}  // namespace sphanorama
