#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>

#include "engines/composition_engine/tone.h"
#include "support/scene.h"

namespace sphanorama {
namespace {

// A picture that has nothing brighter to show than white.
const ToneTable& Table() {
  static const ToneTable table(0.0);
  return table;
}

float Lit(const ToneTable& table, float level, double factor, float white = 0) {
  const auto gain = static_cast<float>(std::log(factor));
  return table.Lit({level, level, level}, {gain, gain, gain}, white)[0];
}
float Lit(float level, double factor) {
  return Lit(Table(), level, factor);
}

TEST(CompositionTone, NoGainChangesNothing) {
  for (int level = 0; level <= 255; ++level) {
    EXPECT_NEAR(Lit(static_cast<float>(level), 1.0), level, 0.01);
  }
}

// Of the light, between the rows of the table and between its levels too.
TEST(CompositionTone, AGainMultipliesTheLight) {
  for (const double factor : {0.07, 0.3, 0.83, 1.13, 2.0, 5.3}) {
    for (double level = 0.5; level < 210; level += 7.3) {
      const double wanted = test::LevelOf(test::LightOf(level) * factor);
      if (wanted > 210) break;
      EXPECT_NEAR(Lit(static_cast<float>(level), factor), wanted, 0.25)
          << level << " by " << factor;
    }
  }
}

TEST(CompositionTone, WhiteStaysWhiteAndNothingPassesIt) {
  for (const double factor : {0.01, 0.2, 0.9, 1.5, 4.0, 100.0}) {
    EXPECT_NEAR(Lit(Table(), 255, factor, 1.0F), 255, 0.01) << factor;
    float before = -1;
    for (float level = 0; level <= 255; level += 0.5F) {
      const float lit = Lit(Table(), level, factor, 1.0F);
      EXPECT_GE(lit, before) << level << " by " << factor;
      EXPECT_LE(lit, 255.0F);
      before = lit;
    }
  }
}

// A photo exposed for a window is brought up to four times its light to match the ones that show the room.
// What it holds of the view would be white, and has to stay apart. Every photo gives up the same for it, so
// that a wall which two of them show in different exposures is still one wall.
TEST(CompositionTone, WhatIsBrighterThanWhiteIsMadeRoomForInEveryPhotoAlike) {
  const ToneTable table(std::log(4.0));
  EXPECT_NEAR(Lit(table, 249, 4.2), 255, 0.5);
  EXPECT_LT(Lit(table, 200, 4.0), 248);
  EXPECT_LT(Lit(table, 120, 4.0), Lit(table, 200, 4.0) - 25);
  for (double light = 0.02; light < 0.9; light *= 1.3) {
    const auto dark = static_cast<float>(test::LevelOf(light / 4));
    const auto bright = static_cast<float>(test::LevelOf(light));
    EXPECT_NEAR(Lit(table, dark, 4.0), Lit(table, bright, 1.0), 0.3) << light;
  }
  // Up to seven tenths of white nothing changes.
  EXPECT_NEAR(Lit(table, 170, 1.0), 170, 0.01);
}

// White where nobody knows better. Where another photo knows how much light there was, that counts, and a
// wall just past white is not left beside itself as it was.
TEST(CompositionTone, ABurntOutPixelIsWhiteUnlessItsLightIsKnown) {
  EXPECT_NEAR(Lit(Table(), 255, 0.25, 1.0F), 255, 0.01);
  EXPECT_NEAR(Lit(Table(), 255, 0.25, 0.0F), test::LevelOf(0.25), 0.3);
  EXPECT_NEAR(Lit(Table(), 230, 0.25, 1.0F), test::LevelOf(test::LightOf(230) / 4), 0.3)
      << "and one that is far from burnt out is what it is";
}

// Burnt out in one colour is a strong colour, and not white.
TEST(CompositionTone, AColourIsDarkenedAsOneThing) {
  const auto gain = static_cast<float>(std::log(0.5));
  const std::array<float, 3> red = Table().Lit({255, 40, 40}, {gain, gain, gain}, 0.0F);
  EXPECT_NEAR(red[0], test::LevelOf(0.5), 0.3);
}

}  // namespace
}  // namespace sphanorama
