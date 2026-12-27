// How two frames are matched, on correspondences made here. In a photograph nobody knows how many
// of the matches are right or where they lie, and these tests are about what the search does with a
// given share of right ones.
#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <numbers>
#include <random>
#include <utility>
#include <vector>

#include "engines/registration_engine/feature_registration_engine.h"
#include "resource_access/frame_store_access/memory_frame_store_access.h"
#include "utilities/camera_model.h"
#include "utilities/quaternion.h"

namespace sphanorama {
namespace {

constexpr double kDegPerRad = 180.0 / std::numbers::pi;
constexpr int32_t kDescriptorBytes = 32;  // ORB's

Quat Turn(const Vec3& axis, double degrees) {
  return FromAxisAngle(axis, degrees / kDegPerRad);
}

double DegreesApart(const Quat& a, const Quat& b) {
  return AngleBetween(a, b) * kDegPerRad;
}

class Matching : public ::testing::Test {
 protected:
  // `count` things frame `a` and frame `b` both hold, each up to `offDeg` from where `turn` puts it.
  void Agree(const Quat& turn, int count, const Intrinsics& lens, double offDeg = 0) {
    for (int made = 0; made < count;) {
      const Pixel at{Uniform() * lens.width, Uniform() * lens.height};
      const Vec3 exact = Rotate(turn, Unproject(lens, at).direction);
      // About an axis across the direction, so all of the turn shows.
      const double around = 2 * std::numbers::pi * Uniform();
      const Vec3 aside{std::cos(around), std::sin(around), 0};
      const Vec3 across{aside.y * exact.z, -aside.x * exact.z,
                        aside.x * exact.y - aside.y * exact.x};
      const ProjectedPixel landed = Project(lens, Rotate(Turn(across, offDeg * Uniform()), exact));
      if (!landed.valid || landed.pixel.x < 0 || landed.pixel.x > lens.width ||
          landed.pixel.y < 0 || landed.pixel.y > lens.height) {
        continue;
      }
      a_.push_back(at);
      b_.push_back(landed.pixel);
      ++made;
    }
  }

  // `count` things matched to something else altogether.
  void Mismatch(int count, const Intrinsics& lens) {
    for (int made = 0; made < count; ++made) {
      a_.push_back(Pixel{Uniform() * lens.width, Uniform() * lens.height});
      b_.push_back(Pixel{Uniform() * lens.width, Uniform() * lens.height});
    }
  }

  // Of a first frame that the sensor has turned by `sensor` from a level second one.
  Result<PairwiseResult> Estimate(const Quat& sensor, const Intrinsics& lens) {
    return EstimateBetween(sensor, Quat{}, lens);
  }

  // In an order of its own, because the search draws the same rows of every pair.
  Result<PairwiseResult> EstimateBetween(const Quat& first, const Quat& second,
                                         const Intrinsics& lens) {
    for (size_t row = a_.size(); row > 1; --row) {
      const size_t other = draws_() % row;
      std::swap(a_[row - 1], a_[other]);
      std::swap(b_[row - 1], b_[other]);
    }
    return engine_.EstimatePairwise(Set(a_, 1, lens), Set(b_, 2, lens), first, second, lens);
  }

  double Uniform() { return static_cast<double>(draws_()) / 4294967296.0; }

  std::mt19937 draws_{7};

  std::vector<Pixel> a_, b_;

 private:
  // Row `n` of either set has the same descriptor, and no two rows of one set are alike, so the
  // matcher pairs them off as they were made.
  FeatureSet Set(const std::vector<Pixel>& at, uint64_t frame, const Intrinsics& lens) {
    FeatureSet set;
    set.frame = FrameId{frame};
    set.width = lens.width;
    set.height = lens.height;
    set.count = static_cast<int32_t>(at.size());
    set.extractor = static_cast<int32_t>(FeatureDetector::Orb) + 1;
    std::mt19937 bytes(99);
    set.descriptors = Fill(kDescriptorBytes, set.count, [&](int32_t, uint8_t* row) {
      for (int32_t i = 0; i < kDescriptorBytes; ++i) row[i] = static_cast<uint8_t>(bytes());
    });
    set.keypoints = Fill(8, set.count, [&](int32_t n, uint8_t* row) {
      const Pixel& pixel = at[static_cast<size_t>(n)];
      const float xy[2] = {static_cast<float>(pixel.x), static_cast<float>(pixel.y)};
      std::memcpy(row, xy, sizeof(xy));
    });
    return set;
  }

  template <typename Write>
  FrameRef Fill(int32_t width, int32_t rows, Write write) {
    const Result<FrameRef> frame = store_.Allocate(width, rows, PixelFormat::Gray8);
    EXPECT_TRUE(frame.ok()) << frame.status.detail;
    const Result<std::span<uint8_t>> bytes = store_.Pin(frame.value);
    EXPECT_TRUE(bytes.ok()) << bytes.status.detail;
    for (int32_t n = 0; n < rows; ++n) {
      write(n, bytes.value.data() + static_cast<size_t>(n) * static_cast<size_t>(width));
    }
    EXPECT_TRUE(store_.Release(frame.value).ok());
    return frame.value;
  }

  MemoryFrameStoreAccess store_{1 << 24};
  FeatureRegistrationEngine engine_{store_, FeatureDetector::Orb};
};

const Intrinsics kPhone = LensFromFieldOfView(51.9455, 66.0, 960, 1280);

// One planned cell of a ring of ten, which is how far apart its neighbours look.
const Quat kStep = Turn(Vec3{0, 1, 0}, 36);

// The same poster hung a cell further along: twice as many matches agree on the wrong turn as on
// the right one, all of them exactly. Only the sensor can tell the two apart.
TEST_F(Matching, ALookalikeACellAwayLosesToTheTurnTheSensorIsNear) {
  Agree(Quat{}, 40, kPhone);
  Agree(kStep, 20, kPhone);
  const Quat sensor = Normalize(Multiply(kStep, Turn(Vec3{1, 0, 0}, 5)));
  const Result<PairwiseResult> pair = Estimate(sensor, kPhone);
  ASSERT_TRUE(pair.ok()) << pair.status.detail;
  EXPECT_LT(DegreesApart(pair.value.relativeRotation, kStep), 0.1);
  EXPECT_TRUE(pair.value.accepted);
}

// A sensor as far out as one gets between two neighbouring cells still leaves the pixels to decide.
TEST_F(Matching, ASensorTwelveDegreesOutLosesToThePixels) {
  Agree(kStep, 20, kPhone);
  Mismatch(40, kPhone);
  const Quat sensor = Normalize(Multiply(kStep, Turn(Vec3{0, 1, 0}, 12)));
  const Result<PairwiseResult> pair = Estimate(sensor, kPhone);
  ASSERT_TRUE(pair.ok()) << pair.status.detail;
  EXPECT_LT(DegreesApart(pair.value.relativeRotation, kStep), 0.1);
  EXPECT_TRUE(pair.value.accepted);
}

// How far the pixels may turn a pair from the sensor, with nothing at all against them. Further about the
// world's up, where steel bends a compass, than about any other axis, which gravity vouches for. Both are
// under the cell that a lookalike is away. The second frame is level, so its axes are the world's.
TEST_F(Matching, ThePixelsMayTurnAPairFurtherInHeadingThanInTilt) {
  const struct {
    Vec3 axis;
    double within, past;
  } cases[] = {{{0, 1, 0}, 21, 23}, {{1, 0, 0}, 14, 16}, {{0, 0, 1}, 14, 16}};
  for (const auto& [axis, within, past] : cases) {
    for (const double way : {1.0, -1.0}) {
      a_.clear();
      b_.clear();
      Agree(kStep, 40, kPhone);
      const auto sensorOut = [&](double degrees) {
        return Normalize(Multiply(Turn(axis, way * degrees), kStep));
      };
      const Result<PairwiseResult> taken = Estimate(sensorOut(within), kPhone);
      ASSERT_TRUE(taken.ok()) << taken.status.detail;
      EXPECT_TRUE(taken.value.accepted);
      EXPECT_LT(DegreesApart(taken.value.relativeRotation, kStep), 0.1);
      const Result<PairwiseResult> refused = Estimate(sensorOut(past), kPhone);
      EXPECT_EQ(refused.status.code, StatusCode::RegistrationFailed) << axis.y;
    }
  }
}

// The up is the world's as the second frame has it, however that one is held.
TEST_F(Matching, WhichWayIsUpIsReadOffTheSecondFrame) {
  // Looking steeply up, where the world's up is mostly the camera's own axis.
  const Quat second = Turn(Vec3{1, 0, 0}, 60);
  const Quat first = Normalize(Multiply(Turn(Vec3{0, 1, 0}, 20), second));
  Agree(Normalize(Multiply(Conjugate(second), first)), 40, kPhone);
  for (const auto& [axis, degrees, taken] :
       {std::tuple{Vec3{0, 1, 0}, 20.0, true}, std::tuple{Vec3{1, 0, 0}, 20.0, false}}) {
    const Quat reported = Normalize(Multiply(Turn(axis, degrees), first));
    EXPECT_EQ(EstimateBetween(reported, second, kPhone).ok(), taken) << degrees;
  }
}

// A pair the pixels put just past the bound is refused. Two noisy matches can put it just inside, a
// degree and more from where all of them do.
TEST_F(Matching, APairJustPastTheBoundIsRefusedAndNotBentToIt) {
  for (uint32_t seed = 1; seed <= 40; ++seed) {
    const double around = 2 * std::numbers::pi * seed / 40;
    const Vec3 axis{std::cos(around), 0, std::sin(around)};
    for (const double degrees : {14.9, 15.1, 15.5}) {
      draws_.seed(seed);
      a_.clear();
      b_.clear();
      Agree(kStep, 80, kPhone, 0.1);
      Mismatch(20, kPhone);
      const Result<PairwiseResult> pair =
          Estimate(Normalize(Multiply(Turn(axis, degrees), kStep)), kPhone);
      if (degrees > 15) {
        EXPECT_EQ(pair.status.code, StatusCode::RegistrationFailed) << seed << " at " << degrees;
        continue;
      }
      ASSERT_TRUE(pair.ok()) << pair.status.detail;
      EXPECT_TRUE(pair.value.accepted);
      EXPECT_LT(DegreesApart(pair.value.relativeRotation, kStep), 0.1) << seed;
    }
  }
}

// The answer is the least-squares fit to the matches it says agree, and not what the search happened on:
// what each of them would still turn it by comes to nothing in all.
TEST_F(Matching, TheAnswerIsTheFitToEveryMatchThatAgrees) {
  const Quat sensor = Normalize(Multiply(kStep, Turn(Vec3{1, 0, 0}, 5)));
  for (uint32_t seed = 1; seed <= 40; ++seed) {
    draws_.seed(seed);
    a_.clear();
    b_.clear();
    Agree(kStep, 60, kPhone, 0.2);
    Mismatch(60, kPhone);
    const Result<PairwiseResult> pair = Estimate(sensor, kPhone);
    ASSERT_TRUE(pair.ok()) << pair.status.detail;
    Vec3 left{0, 0, 0};
    for (const PixelMatch& match : pair.value.inlierMatches) {
      const Vec3 at = Rotate(pair.value.relativeRotation,
                             Unproject(kPhone, Pixel{match.ax, match.ay}).direction);
      const Vec3 seen = Unproject(kPhone, Pixel{match.bx, match.by}).direction;
      left.x += at.y * seen.z - at.z * seen.y;
      left.y += at.z * seen.x - at.x * seen.z;
      left.z += at.x * seen.y - at.y * seen.x;
    }
    EXPECT_LT(std::hypot(left.x, left.y, left.z) / pair.value.inliers * kDegPerRad, 1e-4) << seed;
  }
}

// How far a match may be off is an angle, so the frame's size does not decide which of them count.
TEST_F(Matching, AMatchIsAsFarOffAtAnyFrameSize) {
  for (const int32_t across : {480, 960, 1920}) {
    a_.clear();
    b_.clear();
    const Intrinsics lens = LensFromFieldOfView(51.9455, 66.0, across, across * 4 / 3);
    Agree(kStep, 40, lens, 0.3);
    Mismatch(20, lens);
    const Result<PairwiseResult> pair = Estimate(kStep, lens);
    ASSERT_TRUE(pair.ok()) << pair.status.detail;
    EXPECT_NEAR(pair.value.inliers, 40, 2) << across;
  }
}

// A share of right matches at the gate is found 99 times in 100, whatever order they come in.
TEST_F(Matching, APairAtTheGateIsFoundAsOftenAsTheBudgetPromises) {
  const Quat sensor = Normalize(Multiply(kStep, Turn(Vec3{1, 0, 0}, 5)));
  int found = 0;
  for (uint32_t seed = 1; seed <= 300; ++seed) {
    draws_.seed(seed);
    a_.clear();
    b_.clear();
    Agree(kStep, 20, kPhone);
    Mismatch(80, kPhone);
    const Result<PairwiseResult> pair = Estimate(sensor, kPhone);
    if (pair.ok() && pair.value.accepted) ++found;
  }
  EXPECT_GE(found, 292);
}

// A share under the gate is not a refusal: what most of the matches disagree with is still the best
// the pixels offer, and it is answered with and marked as not to be used (ADR 0056).
TEST_F(Matching, AMinorityIsAnsweredWithAndNotAccepted) {
  Agree(kStep, 30, kPhone);
  Mismatch(170, kPhone);
  const Result<PairwiseResult> pair = Estimate(kStep, kPhone);
  ASSERT_TRUE(pair.ok()) << pair.status.detail;
  EXPECT_FALSE(pair.value.accepted);
  EXPECT_NEAR(pair.value.inliers, 30, 2);
  EXPECT_NEAR(pair.value.correspondences, 200, 2);
  EXPECT_LT(DegreesApart(pair.value.relativeRotation, kStep), 0.1);
}

}  // namespace
}  // namespace sphanorama
