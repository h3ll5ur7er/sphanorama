// One shared answer, so that frame stores, codecs and blend kernels cannot disagree by a stride.
#include <gtest/gtest.h>

#include "utilities/pixel_format.h"

namespace sphanorama {
namespace {

TEST(BytesPerPixel, KnowsTheInterleavedFormats) {
  EXPECT_EQ(BytesPerPixel(PixelFormat::RGBA8), 4);
  EXPECT_EQ(BytesPerPixel(PixelFormat::BGRA8), 4);
  EXPECT_EQ(BytesPerPixel(PixelFormat::Gray8), 1);
}

TEST(BytesPerPixel, ReportsZeroForFormatsWithNoFixedPixelSize) {
  // Planar and encoded formats have no single size for a pixel, so callers use `FrameByteSize`.
  EXPECT_EQ(BytesPerPixel(PixelFormat::NV12), 0);
  EXPECT_EQ(BytesPerPixel(PixelFormat::I420), 0);
  EXPECT_EQ(BytesPerPixel(PixelFormat::EncodedJpeg), 0);
  EXPECT_EQ(BytesPerPixel(PixelFormat::Unknown), 0);
}

TEST(FrameByteSize, MultipliesOutInterleavedFormats) {
  EXPECT_EQ(FrameByteSize(4, 3, PixelFormat::RGBA8), 48);
  EXPECT_EQ(FrameByteSize(4, 3, PixelFormat::Gray8), 12);
}

TEST(FrameByteSize, HandlesPlanarFormatsAtTheirRealSize) {
  // NV12 is 12 bits a pixel: a luma plane, and a chroma plane of half the resolution. Sized as
  // width*height, every frame would be truncated.
  EXPECT_EQ(FrameByteSize(4, 4, PixelFormat::NV12), 24);
  EXPECT_EQ(FrameByteSize(4, 4, PixelFormat::I420), 24);
}

TEST(FrameByteSize, RoundsEachChromaDimensionUpIndependently) {
  // NV12 stores one chroma sample for each 2x2 block of luma, so a 3x3 image has a 2x2 chroma
  // plane. At 1.5 bytes a pixel it would get 13 bytes where it needs 17, and the last chroma row
  // would be written past the end.
  EXPECT_EQ(FrameByteSize(3, 3, PixelFormat::NV12), 9 + 2 * 2 * 2);
  EXPECT_EQ(FrameByteSize(3, 3, PixelFormat::I420), 9 + 2 * 2 * 2);
  EXPECT_EQ(FrameByteSize(1, 1, PixelFormat::NV12), 1 + 1 * 1 * 2);
  // An odd width with an even height rounds only the dimension that needs it.
  EXPECT_EQ(FrameByteSize(5, 4, PixelFormat::NV12), 20 + 3 * 2 * 2);
}

TEST(FrameByteSize, RefusesASizeThatCannotBeRepresented) {
  // width*height fits in int64, and four times it does not. A wrapped product would be a buffer far
  // shorter than the frame written into it.
  constexpr int32_t kHuge = 2147483647;
  EXPECT_EQ(FrameByteSize(kHuge, kHuge, PixelFormat::RGBA8), 0);
  // At twelve bits a pixel these dimensions still fit, so the planar path is not refused.
  EXPECT_GT(FrameByteSize(kHuge, kHuge, PixelFormat::NV12), 0);
  EXPECT_GT(FrameByteSize(kHuge, 1, PixelFormat::RGBA8), 0);
  EXPECT_EQ(FrameByteSize(kHuge, kHuge, PixelFormat::Gray8), int64_t{kHuge} * kHuge);
}

TEST(FrameByteSize, RejectsNonsenseDimensions) {
  EXPECT_EQ(FrameByteSize(0, 8, PixelFormat::RGBA8), 0);
  EXPECT_EQ(FrameByteSize(-4, 8, PixelFormat::RGBA8), 0);
}

TEST(FrameByteSize, HasNoAnswerForEncodedData) {
  // An encoded frame's size is not a property of its dimensions.
  EXPECT_EQ(FrameByteSize(1920, 1080, PixelFormat::EncodedJpeg), 0);
}

}  // namespace
}  // namespace sphanorama
