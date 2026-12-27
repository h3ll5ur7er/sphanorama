#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>

#include "engines/composition_engine/tone.h"
#include "support/scene.h"

namespace sphanorama {
namespace {

const ToneTable& Table() {
  static const ToneTable table;
  return table;
}

float Lit(float level, double factor) {
  const auto gain = static_cast<float>(std::log(factor));
  return Table().Lit({level, level, level}, {gain, gain, gain})[0];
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
    EXPECT_NEAR(Lit(255, factor), 255, 0.01) << factor;
    float before = -1;
    for (float level = 0; level <= 255; level += 0.5F) {
      const float lit = Lit(level, factor);
      EXPECT_GE(lit, before) << level << " by " << factor;
      EXPECT_LE(lit, 255.0F);
      before = lit;
    }
  }
}

// A photo exposed for a window has the window's detail, and is lifted to match the ones that show the room.
TEST(CompositionTone, WhatIsLiftedPastWhiteKeepsSomeOfItsDetail) {
  for (float level = 180; level <= 240; level += 20) {
    ASSERT_GT(test::LightOf(level) * 4, 1.0) << "the premise: all of it is past white";
    EXPECT_GT(Lit(level + 15, 4.0) - Lit(level, 4.0), 0.5) << level;
  }
}

// Burnt out in one colour is a strong colour, and not white.
TEST(CompositionTone, AColourIsDarkenedAsOneThing) {
  const auto gain = static_cast<float>(std::log(0.5));
  const std::array<float, 3> red = Table().Lit({255, 40, 40}, {gain, gain, gain});
  EXPECT_NEAR(red[0], test::LevelOf(0.5), 0.3);
}

}  // namespace
}  // namespace sphanorama
