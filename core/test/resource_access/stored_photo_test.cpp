// What a photo is on the disk, and what is left of it when it comes back (ADR 0103).
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <random>
#include <set>
#include <utility>
#include <vector>

#include "resource_access/frame_store_access/stored_photo.h"
#include "utilities/pixel_format.h"

namespace sphanorama {
namespace {

using Bytes = std::vector<uint8_t>;
using Colour = std::array<uint8_t, 3>;

constexpr Colour kRed{255, 0, 0};
constexpr Colour kBlue{0, 0, 255};

template <typename ColourAt>
Bytes Drawn(int32_t width, int32_t height, ColourAt colourAt) {
  Bytes rgba;
  for (int32_t y = 0; y < height; ++y) {
    for (int32_t x = 0; x < width; ++x) {
      const Colour colour = colourAt(x, y);
      rgba.insert(rgba.end(), colour.begin(), colour.end());
      rgba.push_back(255);
    }
  }
  return rgba;
}

Bytes Packed(const Bytes& rgba, int32_t width, int32_t height) {
  // Of exactly the size, so that the sanitizer sees a byte written past either end.
  Bytes packed(static_cast<size_t>(PackedPhotoBytes(width, height)));
  EXPECT_TRUE(PackPhoto(rgba, width, height, packed));
  return packed;
}

Bytes Unpacked(const Bytes& packed, int32_t width, int32_t height) {
  Bytes rgba(static_cast<size_t>(FrameByteSize(width, height, PixelFormat::RGBA8)));
  UnpackPhoto(packed, width, height, rgba);
  return rgba;
}

Bytes ReadBack(const Bytes& rgba, int32_t width, int32_t height) {
  return Unpacked(Packed(rgba, width, height), width, height);
}

int FurthestApart(const Bytes& a, const Bytes& b) {
  EXPECT_EQ(a.size(), b.size());
  int furthest = 0;
  for (size_t i = 0; i < a.size(); ++i) furthest = std::max(furthest, std::abs(a[i] - b[i]));
  return furthest;
}

// The brightness the registration engine reads of a pixel.
double Luma(const uint8_t* pixel) {
  return 0.299 * pixel[0] + 0.587 * pixel[1] + 0.114 * pixel[2];
}

TEST(StoredPhoto, TakesLessThanHalfTheRoomAndNeverAsMuchAsThePhoto) {
  EXPECT_EQ(PackedPhotoBytes(1280, 960), 1'843'200);
  EXPECT_LT(PackedPhotoBytes(1280, 960) * 2, FrameByteSize(1280, 960, PixelFormat::RGBA8));
  for (int32_t width = 1; width <= 5; ++width) {
    for (int32_t height = 1; height <= 5; ++height) {
      EXPECT_LT(PackedPhotoBytes(width, height), FrameByteSize(width, height, PixelFormat::RGBA8))
          << width << " x " << height;
    }
  }
}

// Every shape up to five a side: one pixel, one row, one column, and an odd last one of either.
TEST(StoredPhoto, AGreyPhotoComesBackBitForBit) {
  for (int32_t width = 1; width <= 5; ++width) {
    for (int32_t height = 1; height <= 5; ++height) {
      for (int first = 0; first < 256; ++first) {
        const Bytes grey = Drawn(width, height, [&](int32_t x, int32_t y) {
          const auto level = static_cast<uint8_t>(first + 37 * x + 101 * y);
          return Colour{level, level, level};
        });
        ASSERT_EQ(ReadBack(grey, width, height), grey) << width << " x " << height;
      }
    }
  }
}

TEST(StoredPhoto, APlainColourComesBackWithinRounding) {
  for (int32_t width = 1; width <= 3; ++width) {
    for (int32_t height = 1; height <= 3; ++height) {
      int furthest = 0;
      for (int r = 0; r < 256; r += 15) {
        for (int g = 0; g < 256; g += 15) {
          for (int b = 0; b < 256; b += 15) {
            const Colour colour{static_cast<uint8_t>(r), static_cast<uint8_t>(g),
                                static_cast<uint8_t>(b)};
            const Bytes plain = Drawn(width, height, [&](int32_t, int32_t) { return colour; });
            furthest = std::max(furthest, FurthestApart(ReadBack(plain, width, height), plain));
          }
        }
      }
      EXPECT_LE(furthest, 2) << width << " x " << height;
    }
  }
}

// What a recording's reader goes by (docs/05): the levels of every pixel, row by row, and then blue
// and red differences for each square of four.
TEST(StoredPhoto, IsLaidOutAsNv12WithJpegsLevels) {
  const Bytes photo = Drawn(4, 2, [](int32_t x, int32_t) { return x < 2 ? kRed : kBlue; });
  EXPECT_EQ(Packed(photo, 4, 2), (Bytes{77, 77, 29, 29,  //
                                        77, 77, 29, 29,  //
                                        85, 255, 255, 107}));
}

TEST(StoredPhoto, ASquaresColourIsTakenFromAllFourOfItsPixels) {
  std::set<std::pair<uint8_t, uint8_t>> colours;
  for (int32_t red = 0; red < 4; ++red) {
    const Bytes photo = Drawn(
        2, 2, [&](int32_t x, int32_t y) { return y * 2 + x == red ? kRed : Colour{0, 0, 0}; });
    const Bytes packed = Packed(photo, 2, 2);
    colours.insert({packed[4], packed[5]});
  }
  // A quarter of the way from grey, which is 128, to what a square of red has.
  EXPECT_EQ(colours, (std::set<std::pair<uint8_t, uint8_t>>{{117, 160}}));
}

// The last column and row of an odd photo have no neighbour to share a colour with.
TEST(StoredPhoto, AnOddEdgeKeepsAColourOfItsOwn) {
  const Bytes photo =
      Drawn(5, 3, [](int32_t x, int32_t y) { return x == 4 || y == 2 ? kRed : kBlue; });
  EXPECT_LE(FurthestApart(ReadBack(photo, 5, 3), photo), 2);
}

double FurthestInBrightness(const Bytes& photo, int32_t width, int32_t height) {
  const Bytes back = ReadBack(photo, width, height);
  double furthest = 0;
  for (size_t at = 0; at < photo.size(); at += 4) {
    furthest = std::max(furthest, std::abs(Luma(&photo[at]) - Luma(&back[at])));
  }
  return furthest;
}

// Features are found in the brightness, so that is what must not change. Colours near enough to grey
// that none of them leaves the range when its square's mean colour is put on it.
TEST(StoredPhoto, KeepsTheBrightnessOfEveryPixel) {
  std::mt19937 draws(7);
  const auto level = [&] { return static_cast<uint8_t>(90 + draws() % 76); };
  const Bytes photo =
      Drawn(64, 48, [&](int32_t, int32_t) { return Colour{level(), level(), level()}; });
  EXPECT_LT(FurthestInBrightness(photo, 64, 48), 1.5);
}

// Where one does leave the range it is cut off there, and its brightness goes with it. Every square of
// black, white and the six strongest colours, which are the worst there are to within half a level.
TEST(StoredPhoto, CanBeFortySevenLevelsOutBesideAStrongColour) {
  double furthest = 0;
  for (int square = 0; square < 8 * 8 * 8 * 8; ++square) {
    const Bytes photo = Drawn(2, 2, [&](int32_t x, int32_t y) {
      const int corner = square >> (3 * (2 * y + x));
      const auto level = [&](int channel) {
        return static_cast<uint8_t>(corner >> channel & 1 ? 255 : 0);
      };
      return Colour{level(0), level(1), level(2)};
    });
    furthest = std::max(furthest, FurthestInBrightness(photo, 2, 2));
  }
  EXPECT_GT(furthest, 45) << "ADR 0103 says more than there is";
  EXPECT_LT(furthest, 47);
}

TEST(StoredPhoto, RefusesAPhotoThatIsNotOpaque) {
  for (size_t pixel = 0; pixel < 15; ++pixel) {
    Bytes photo = Drawn(5, 3, [](int32_t, int32_t) { return kRed; });
    photo[4 * pixel + 3] = 254;
    Bytes packed(static_cast<size_t>(PackedPhotoBytes(5, 3)));
    EXPECT_FALSE(PackPhoto(photo, 5, 3, packed)) << "pixel " << pixel;
  }
}

}  // namespace
}  // namespace sphanorama
