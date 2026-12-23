/**
 * **What does a whole sphere taken in an ordinary room come out as?** The other accuracy suites
 * measure in one photographed hangar, which has texture everywhere, nothing hung twice and nothing
 * near. These are the rooms that go wrong: drawn (`support/scene.h`), photographed from the plan the
 * page asks for, and put through features, pairs and `Refine` as a build does it.
 *
 * The bounds are what the engine does today with a little slack, however bad, so that a change to
 * what it makes of these rooms is seen. Each says how much better it should get.
 */
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <numbers>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "engines/coverage_planner_engine/rings_coverage_planner_engine.h"
#include "engines/registration_engine/feature_registration_engine.h"
#include "resource_access/frame_store_access/memory_frame_store_access.h"
#include "support/rotation_scoring.h"
#include "support/scene.h"
#include "support/wrong_priors.h"
#include "utilities/camera_model.h"
#include "utilities/quaternion.h"

namespace sphanorama {
namespace {

constexpr double kDegPerRad = 180.0 / std::numbers::pi;

// The page's lens held upright, at three eighths of a phone's frame each way, which is what keeps
// four spheres to a few seconds each.
constexpr double kAcrossDeg = 51.9455;
constexpr double kUpDeg = 66.0;
constexpr int32_t kWidth = 360;
constexpr int32_t kHeight = 480;

// Further out than an arm's length of parallax turns a pair in these rooms, so what counts is a
// pair matched onto the wrong thing.
constexpr double kWrongPairDeg = 10.0;

struct Capture {
  std::vector<FrameRef> frames;   // handles only: a frame is forgotten once its features are read
  std::vector<Quat> truth;
  std::vector<FramePrior> priors;
  std::vector<FeatureSet> features;
};

struct Outcome {
  size_t placed = 0;       // frames the pixels placed, rather than the sensor
  int pieces = 0;
  double medianDeg = 0;
  double maxDeg = 0;
  int wrongPairs = 0;      // accepted
  double focalScale = 0;
};

class WholeCapture : public ::testing::Test {
 protected:
  // The planned sphere with the phone on the end of an arm `armMetres` long.
  Capture Take(const test::Scene& scene, double armMetres = 0) {
    CapturePlanSpec spec;
    spec.horizontalFovDeg = kAcrossDeg;
    spec.verticalFovDeg = kUpDeg;
    const Result<CapturePlan> plan = RingsCoveragePlannerEngine{}.Plan(spec, Intrinsics{});
    EXPECT_TRUE(plan.ok()) << plan.status.detail;
    Capture capture;
    std::mt19937 draws(3);
    const auto uniform = [&] { return static_cast<double>(draws()) / 4294967296.0; };
    for (const CoverageNode& node : plan.value.nodes) {
      // Aimed anywhere in the cell's cone and rolled a few degrees, as a hand holds it.
      const double around = uniform() * 2 * std::numbers::pi;
      const double off = spec.acceptanceConeDeg * std::sqrt(uniform()) / kDegPerRad;
      const double roll = (uniform() - 0.5) * 6 / kDegPerRad;
      test::Shot shot;
      shot.orientation = Normalize(Multiply(
          Multiply(node.targetOrientation,
                   FromAxisAngle(Vec3{std::cos(around), std::sin(around), 0}, off)),
          FromAxisAngle(Vec3{0, 0, 1}, roll)));
      const Vec3 out = Direction(shot.orientation);
      shot.position = Vec3{out.x * armMetres, out.y * armMetres, out.z * armMetres};
      shot.seed = static_cast<uint32_t>(capture.frames.size() + 1);
      const Result<FrameRef> frame = test::Photograph(store_, scene, lens_, shot);
      EXPECT_TRUE(frame.ok()) << frame.status.detail;
      Result<FeatureSet> features = engine_.ExtractFeatures(frame.value);
      EXPECT_TRUE(features.ok()) << features.status.detail;
      EXPECT_TRUE(store_.Forget(frame.value).ok());
      capture.frames.push_back(frame.value);
      capture.truth.push_back(shot.orientation);
      capture.features.push_back(std::move(features.value));
    }
    capture.priors = test::FramePriorsThreeDegreesOut(capture.frames, capture.truth);
    return capture;
  }

  // The pairs a build asks for: every two frames looking within the narrower field of view of each
  // other, each against the turn their poses report.
  std::vector<PairwiseResult> Pairs(const Capture& capture) {
    std::vector<PairwiseResult> pairs;
    for (size_t a = 0; a < capture.frames.size(); ++a) {
      for (size_t b = a + 1; b < capture.frames.size(); ++b) {
        const Quat& first = capture.priors[a].pose.orientation;
        const Quat& second = capture.priors[b].pose.orientation;
        if (AngleBetweenDirections(Direction(first), Direction(second)) >= kAcrossDeg / kDegPerRad) {
          continue;
        }
        ++asked_;
        if (capture.features[a].count == 0 || capture.features[b].count == 0) continue;
        Result<PairwiseResult> pair =
            engine_.EstimatePairwise(capture.features[a], capture.features[b],
                                     Normalize(Multiply(Conjugate(second), first)), lens_);
        if (pair.ok()) pairs.push_back(std::move(pair.value));
      }
    }
    return pairs;
  }

  Outcome Solve(const std::string& room, const Capture& capture,
                const std::vector<PairwiseResult>& pairs) {
    Outcome outcome;
    std::map<uint64_t, Quat> truth;
    for (size_t i = 0; i < capture.frames.size(); ++i) {
      truth[capture.frames[i].id.value] = capture.truth[i];
    }
    int accepted = 0;
    for (const PairwiseResult& pair : pairs) {
      if (!pair.accepted) continue;
      ++accepted;
      const Quat turn = Normalize(Multiply(Conjugate(truth[pair.b.value]), truth[pair.a.value]));
      if (AngleBetween(pair.relativeRotation, turn) * kDegPerRad > kWrongPairDeg) {
        ++outcome.wrongPairs;
      }
    }
    const Result<GlobalSolution> solved = engine_.Refine(pairs, capture.priors, lens_);
    EXPECT_TRUE(solved.ok()) << solved.status.detail;
    if (!solved.ok()) return outcome;
    std::vector<Quat> expected;
    for (const FrameId id : solved.value.frames) expected.push_back(truth[id.value]);
    const test::RotationScore score = test::ScoreRotations(solved.value.rotations, expected);
    EXPECT_TRUE(score.valid);
    outcome.placed = solved.value.frames.size() - solved.value.priorOnlyFrames.size();
    outcome.pieces = solved.value.pieces;
    outcome.medianDeg = score.medianDeg;
    outcome.maxDeg = score.maxDeg;
    outcome.focalScale = solved.value.intrinsics.fx / lens_.fx;
    std::printf("[room] %s: placed %zu of %zu in %d pieces, median %.3f max %.3f deg, "
                "pairs %d of %d, %d wrong, focal length x%.4f\n",
                room.c_str(), outcome.placed, capture.frames.size(), outcome.pieces,
                outcome.medianDeg, outcome.maxDeg, accepted, asked_, outcome.wrongPairs,
                outcome.focalScale);
    return outcome;
  }

  // The pair as it would be had its second frame been rolled that far about its own axis. Its
  // matches are turned with it, so nothing about the pair alone says that it is wrong.
  PairwiseResult Rolled(PairwiseResult pair, double degrees) const {
    const Quat roll = FromAxisAngle(Vec3{0, 0, 1}, degrees / kDegPerRad);
    pair.relativeRotation = Normalize(Multiply(roll, pair.relativeRotation));
    std::vector<PixelMatch> kept;
    for (PixelMatch match : pair.inlierMatches) {
      // The picture's y is down and the camera's is up.
      const Vec3 turned = Rotate(roll, Vec3{match.bx - lens_.cx, lens_.cy - match.by, 0});
      match.bx = static_cast<float>(turned.x + lens_.cx);
      match.by = static_cast<float>(lens_.cy - turned.y);
      if (match.bx >= 0 && match.bx <= kWidth && match.by >= 0 && match.by <= kHeight) {
        kept.push_back(match);
      }
    }
    pair.inliers = static_cast<int32_t>(kept.size());
    pair.inlierMatches = std::move(kept);
    return pair;
  }

  const Intrinsics lens_ = LensFromFieldOfView(kAcrossDeg, kUpDeg, kWidth, kHeight);
  MemoryFrameStoreAccess store_{1 << 28};
  FeatureRegistrationEngine engine_{store_, FeatureDetector::Orb};
  int asked_ = 0;
};

// Every corner the detector keeps is the strongest in the frame, and in this room those are all on
// one or two things. The same 500 spread over the frame, down to weaker contrast, should place 29 of
// the 32 frames in 5 pieces with a median of 0.26 degrees.
TEST_F(WholeCapture, ASparseOffice) {
  const Capture capture = Take(test::SparseOffice());
  const Outcome office = Solve("sparse office", capture, Pairs(capture));
  EXPECT_GE(office.placed, 10u);
  EXPECT_LE(office.pieces, 27);
  EXPECT_LT(office.medianDeg, 3.2);   // what the sensor alone gives, for a frame no pair reached
  EXPECT_LT(office.maxDeg, 3.5);
  EXPECT_EQ(office.wrongPairs, 0);
}

TEST_F(WholeCapture, AFurnishedRoomAndThenOneWrongPairInIt) {
  const Capture capture = Take(test::FurnishedRoom());
  std::vector<PairwiseResult> pairs = Pairs(capture);
  ASSERT_FALSE(pairs.empty());

  // Nothing is wrong with this room, so these are to be kept. Spread features should give 0.08.
  const Outcome room = Solve("furnished room", capture, pairs);
  EXPECT_EQ(room.placed, 32u);
  EXPECT_EQ(room.pieces, 1);
  EXPECT_LT(room.medianDeg, 0.16);
  EXPECT_LT(room.maxDeg, 0.4);
  EXPECT_EQ(room.wrongPairs, 0);
  EXPECT_NEAR(room.focalScale, 1.0, 0.002);

  // The pair with most behind it, twelve degrees out: near enough to its prior that no gate tight
  // enough to refuse it would let a sensor's own drift by. The solve shares the error round the
  // sphere. Leaving out the pair that fits worst and solving again should give the figures above.
  PairwiseResult& strongest = *std::max_element(
      pairs.begin(), pairs.end(),
      [](const PairwiseResult& a, const PairwiseResult& b) { return a.inliers < b.inliers; });
  strongest = Rolled(strongest, 12);
  const Outcome misled = Solve("furnished room, one pair wrong", capture, pairs);
  EXPECT_EQ(misled.wrongPairs, 1);
  EXPECT_LT(misled.medianDeg, 0.8);
  EXPECT_LT(misled.maxDeg, 6.0);
}

// The phone swings round the person holding it, not round its lens, so near things shift between two
// frames and the solve reads the shift as a longer lens. Taking that lens is worth having: it absorbs
// what the shift does to every pair. It is not the camera's, whose focal length here is exactly the
// one given. Spread features should give 1.7 degrees; what is left is the room's to give.
TEST_F(WholeCapture, AFurnishedRoomAtArmsLength) {
  const Capture capture = Take(test::FurnishedRoom(), 0.2);
  const Outcome room = Solve("furnished room, 20 cm arm", capture, Pairs(capture));
  EXPECT_EQ(room.placed, 32u);
  EXPECT_EQ(room.pieces, 1);
  EXPECT_LT(room.medianDeg, 2.4);
  EXPECT_LT(room.maxDeg, 3.3);
  EXPECT_EQ(room.wrongPairs, 0);
  EXPECT_GT(room.focalScale, 1.05);
  EXPECT_LT(room.focalScale, 1.15);
}

// The two copies hang one planned cell apart, 36 degrees, and a pair may come back 45 from what the
// sensor said, so the frame of one is laid on the frame of the other. A gate of about 15 should
// leave no wrong pair, with 30 frames placed and nothing further out than the sensor's three degrees.
TEST_F(WholeCapture, TheSamePictureTwice) {
  const Capture capture = Take(test::HallWithTwoPictures(true));
  const Outcome hall = Solve("the same picture twice", capture, Pairs(capture));
  EXPECT_GE(hall.placed, 30u);
  EXPECT_LE(hall.pieces, 3);
  EXPECT_LT(hall.medianDeg, 0.3);
  EXPECT_LT(hall.maxDeg, 20.0);
  EXPECT_LE(hall.wrongPairs, 1);
}

}  // namespace
}  // namespace sphanorama
