// The export contract. It is the one place where bytes leave the device, so what is checked is what
// whoever takes them is given.
#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <vector>

#include "sphanorama/resource_access/export_access.h"
#include "support/fake_export_access.h"
#if defined(PLATFORM_PORTS)
#include PLATFORM_PORTS
#endif

namespace sphanorama {
namespace {

// A `Factory` makes a port on a device that can share, or one that cannot, and tells what has been
// taken from it so far.
template <typename Factory>
class ExportAccessContract : public ::testing::Test {
 protected:
  std::unique_ptr<IExportAccess> exporter = Factory::Create(/*canShare=*/true);
  const std::vector<uint8_t> bytes{0xff, 0xd8, 0, 1, 2, 0xff, 0xd9};
};

#if defined(PLATFORM_PORTS)
using Implementations = ::testing::Types<FakeExportAccessFactory, platform::ExportAccessFactory>;
#else
using Implementations = ::testing::Types<FakeExportAccessFactory>;
#endif
TYPED_TEST_SUITE(ExportAccessContract, Implementations);

TYPED_TEST(ExportAccessContract, HandsOnTheWholeFileUnderItsNameAndType) {
  // A name is text, and a zero in the bytes does not end them.
  ASSERT_TRUE(this->exporter->Save("sph\u00e4re.jpg", "image/jpeg", this->bytes).ok());
  const auto taken = TypeParam::Taken(*this->exporter);
  ASSERT_EQ(taken.size(), 1u);
  EXPECT_EQ(taken[0].filename, "sph\u00e4re.jpg");
  EXPECT_EQ(taken[0].mimeType, "image/jpeg");
  EXPECT_EQ(taken[0].bytes, this->bytes);
}

TYPED_TEST(ExportAccessContract, WhatItHandsOnIsACopy) {
  // The core lets its own go as soon as this returns.
  std::vector<uint8_t> mine = this->bytes;
  ASSERT_TRUE(this->exporter->Save("sphere.jpg", "image/jpeg", mine).ok());
  std::fill(mine.begin(), mine.end(), uint8_t{0x55});
  EXPECT_EQ(TypeParam::Taken(*this->exporter).at(0).bytes, this->bytes);
}

TYPED_TEST(ExportAccessContract, TellsAShareFromASave) {
  ASSERT_TRUE(this->exporter->CanShare().ok());
  ASSERT_TRUE(this->exporter->CanShare().value);
  ASSERT_TRUE(this->exporter->Share("sphere.jpg", "image/jpeg", this->bytes).ok());
  ASSERT_TRUE(this->exporter->Save("sphere.jpg", "image/jpeg", this->bytes).ok());
  const auto taken = TypeParam::Taken(*this->exporter);
  ASSERT_EQ(taken.size(), 2u);
  EXPECT_TRUE(taken[0].shared);
  EXPECT_FALSE(taken[1].shared);
}

TYPED_TEST(ExportAccessContract, ADeviceThatCannotShareSaysSoAndStillSaves) {
  // Not a failure to show anybody: the manager saves instead.
  this->exporter = TypeParam::Create(/*canShare=*/false);
  ASSERT_TRUE(this->exporter->CanShare().ok());
  EXPECT_FALSE(this->exporter->CanShare().value);
  EXPECT_EQ(this->exporter->Share("sphere.jpg", "image/jpeg", this->bytes).code,
            StatusCode::Unsupported);
  EXPECT_TRUE(TypeParam::Taken(*this->exporter).empty());
  EXPECT_TRUE(this->exporter->Save("sphere.jpg", "image/jpeg", this->bytes).ok());
}

TYPED_TEST(ExportAccessContract, AFileWithoutANameIsRefused) {
  EXPECT_EQ(this->exporter->Save("", "image/jpeg", this->bytes).code, StatusCode::InvalidArgument);
  EXPECT_EQ(this->exporter->Share("", "image/jpeg", this->bytes).code, StatusCode::InvalidArgument);
  EXPECT_TRUE(TypeParam::Taken(*this->exporter).empty());
}

}  // namespace
}  // namespace sphanorama
