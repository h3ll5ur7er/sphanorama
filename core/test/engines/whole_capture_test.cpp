// What a whole sphere taken in an ordinary room comes out as. The photograph the other accuracy
// suites use has texture everywhere, nothing hung twice and nothing near. These are the rooms that
// go wrong: drawn (`support/scene.h`), photographed from the plan the page asks for, and registered
// as a build does it.
//
// The bounds are what the engine does with a little slack, however bad.
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <numbers>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "engines/composition_engine/shared_places.h"
#include "engines/coverage_planner_engine/rings_coverage_planner_engine.h"
#include "engines/registration_engine/feature_registration_engine.h"
#include "resource_access/frame_store_access/memory_frame_store_access.h"
#include "support/bent_compass.h"
#include "support/border_steps.h"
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

// Further out than an arm's length of parallax turns a pair in these rooms, which is up to ten degrees
// where all that matches is near. So what counts is a pair matched onto the wrong thing.
constexpr double kWrongPairDeg = 11.0;

struct Capture {
  std::vector<FrameRef> frames;  // handles only: a frame is forgotten once its features are read
  std::vector<Quat> truth;
  std::vector<FramePrior> priors;
  std::vector<FeatureSet> features;
};

struct Outcome {
  GlobalSolution solution;
  size_t placed = 0;  // frames the pixels placed, rather than the sensor
  int pieces = 0;
  double medianDeg = 0;
  double maxDeg = 0;
  int wrongPairs = 0;  // accepted
  double focalScale = 0;
  std::vector<Quat> rotations;
};

void Print(const test::BorderSteps& steps) {
  std::printf("[room]   borders: nine in ten under %.2f deg, worst %.2f, over three %.1f%%\n",
              steps.mostDeg, steps.worstDeg, 100 * steps.shareOver3Deg);
}

class WholeCapture : public ::testing::Test {
 protected:
  // The planned sphere with the phone on the end of an arm `armMetres` long. The sensor is three degrees
  // out, or follows a compass that is bent by up to `compassBentDeg`, and the photographer follows it.
  Capture Take(const test::Scene& scene, double armMetres = 0,
               std::optional<double> compassBentDeg = std::nullopt, uint32_t seed = 3) {
    CapturePlanSpec spec;
    spec.horizontalFovDeg = kAcrossDeg;
    spec.verticalFovDeg = kUpDeg;
    const Result<CapturePlan> plan = RingsCoveragePlannerEngine{}.Plan(spec);
    EXPECT_TRUE(plan.ok()) << plan.status.detail;
    Capture capture;
    std::mt19937 draws(seed);
    const auto uniform = [&] { return static_cast<double>(draws()) / 4294967296.0; };
    std::vector<Quat> cells;
    for (const CoverageNode& node : plan.value.nodes) cells.push_back(node.targetOrientation);
    std::vector<test::Aimed> aimed;
    if (compassBentDeg) aimed = test::AimedWithABentCompass(cells, *compassBentDeg);
    for (size_t cell = 0; cell < cells.size(); ++cell) {
      const Quat& at = compassBentDeg ? aimed[cell].truth : cells[cell];
      // Aimed anywhere in the cell's cone and rolled a few degrees, as a hand holds it.
      const double around = uniform() * 2 * std::numbers::pi;
      const double off = spec.acceptanceConeDeg * std::sqrt(uniform()) / kDegPerRad;
      const double roll = (uniform() - 0.5) * 6 / kDegPerRad;
      test::Shot shot;
      shot.orientation = Normalize(
          Multiply(Multiply(at, FromAxisAngle(Vec3{std::cos(around), std::sin(around), 0}, off)),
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
    for (size_t i = 0; i < aimed.size(); ++i) {
      // The sensor feels the hand's few degrees as they are.
      const Quat hand = Normalize(Multiply(Conjugate(aimed[i].truth), capture.truth[i]));
      capture.priors[i].pose = aimed[i].reported;
      capture.priors[i].pose.orientation = Normalize(Multiply(aimed[i].reported.orientation, hand));
    }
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
        if (AngleBetweenDirections(Direction(first), Direction(second)) >=
            kAcrossDeg / kDegPerRad) {
          continue;
        }
        ++asked_;
        if (capture.features[a].count == 0 || capture.features[b].count == 0) continue;
        Result<PairwiseResult> pair = engine_.EstimatePairwise(
            capture.features[a], capture.features[b], first, second, lens_);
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
    outcome.focalScale = solved.value.focalScale;
    outcome.rotations = solved.value.rotations;
    outcome.solution = solved.value;
    std::printf(
        "[room] %s: placed %zu of %zu in %d pieces, median %.3f max %.3f deg, "
        "pairs %d of %d, %d wrong, focal length x%.4f\n",
        room.c_str(), outcome.placed, capture.frames.size(), outcome.pieces, outcome.medianDeg,
        outcome.maxDeg, accepted, asked_, outcome.wrongPairs, outcome.focalScale);
    return outcome;
  }

  // How the painter shifts the photos of a solve.
  std::function<Vec3(size_t, const Vec3&)> ShiftsOf(const Outcome& room) const {
    auto views = std::make_shared<std::vector<FrameView>>();
    for (const Quat& rotation : room.solution.rotations) {
      views->emplace_back(rotation, room.solution.intrinsics);
    }
    auto places = std::make_shared<SharedPlaces>(room.solution, *views);
    return [views, places](size_t photo, const Vec3& way) { return places->ShiftOf(photo, way); };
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

// Bare walls with something hung here and there. Corners spread over each frame reach the carpet and
// the edges of the walls as well as the things hung on them, which is what joins most frames up.
TEST_F(WholeCapture, ASparseOffice) {
  const Capture capture = Take(test::SparseOffice());
  const Outcome office = Solve("sparse office", capture, Pairs(capture));
  EXPECT_GE(office.placed, 28u);
  EXPECT_LE(office.pieces, 5);
  EXPECT_LT(office.medianDeg, 0.3);
  EXPECT_LT(office.maxDeg, 4.5);  // what the sensor gives, for a frame no pair reached
  EXPECT_EQ(office.wrongPairs, 0);
}

// Every tile looks like the next. Pairs that are a tile out get through, and now and then one of them leans a
// photo by up to twelve degrees. The room as a whole holds together better than by the few pairs that are
// beyond doubt: with those alone a third of its borders jump. With a fifth of the matches enough for a pair,
// photos were 18 degrees out here.
TEST_F(WholeCapture, ATiledRoomMostlyHoldsTogether) {
  double jumping = 0;
  int captures = 0;
  for (const auto& [apart, seed] :
       {std::pair{0.1, 3U}, std::pair{0.1, 5U}, std::pair{0.2, 4U}, std::pair{0.2, 6U}}) {
    const Capture capture = Take(test::TiledOffice(apart), 0.0, std::nullopt, seed);
    const Outcome office = Solve("tiled office", capture, Pairs(capture));
    const test::BorderSteps steps =
        test::StepsAtTheBorders({capture.truth, office.rotations, office.focalScale, 0.0,
                                 Vec3{8, 2.7, 6}, ShiftsOf(office)});
    Print(steps);
    jumping += steps.shareOver3Deg;
    ++captures;
    EXPECT_LT(office.maxDeg, 13.0) << apart << ", " << seed;
  }
  EXPECT_LT(jumping / captures, 0.29);
}

// Cupboard doors are matched to the wrong ones by most of what is on them, so such pairs are accepted. They must
// not be bent onto each other as well.
TEST_F(WholeCapture, AKitchenOfEqualDoorsIsNotTorn) {
  for (const double arm : {0.0, 0.25}) {
    const Capture capture = Take(test::Kitchen(0.6), arm);
    const Outcome kitchen = Solve("kitchen", capture, Pairs(capture));
    test::Placing placing{capture.truth, kitchen.rotations, kitchen.focalScale,
                          arm,           Vec3{5, 2.6, 4},   {}};
    const test::BorderSteps turned = test::StepsAtTheBorders(placing);
    placing.shifted = ShiftsOf(kitchen);
    const test::BorderSteps evened = test::StepsAtTheBorders(placing);
    Print(turned);
    Print(evened);
    EXPECT_LT(evened.worstDeg, turned.worstDeg + 0.5) << arm;
    EXPECT_LE(evened.shareOver3Deg, turned.shareOver3Deg) << arm;
  }
}

TEST_F(WholeCapture, AFurnishedRoomAndThenOneWrongPairInIt) {
  const Capture capture = Take(test::FurnishedRoom());
  std::vector<PairwiseResult> pairs = Pairs(capture);
  ASSERT_FALSE(pairs.empty());

  const Outcome room = Solve("furnished room", capture, pairs);
  EXPECT_EQ(room.placed, 32u);
  EXPECT_EQ(room.pieces, 1);
  EXPECT_LT(room.medianDeg, 0.09);
  EXPECT_LT(room.maxDeg, 0.18);
  EXPECT_EQ(room.wrongPairs, 0);
  EXPECT_NEAR(room.focalScale, 1.0, 0.002);

  // The pair with most behind it, twelve degrees out: near enough to its prior that no gate tight
  // enough to refuse it would let a sensor's own drift by. The pairs beside it contradict it.
  PairwiseResult& strongest = *std::max_element(
      pairs.begin(), pairs.end(),
      [](const PairwiseResult& a, const PairwiseResult& b) { return a.inliers < b.inliers; });
  strongest = Rolled(strongest, 12);
  const Outcome misled = Solve("furnished room, one pair wrong", capture, pairs);
  EXPECT_EQ(misled.wrongPairs, 1);
  EXPECT_LT(misled.medianDeg, 0.09);
  EXPECT_LT(misled.maxDeg, 0.18);
}

// The phone swings round the person holding it, so near things shift between two frames and the
// solve reads the shift as a longer lens. That scale is worth taking, because it absorbs some of
// what the shift does to every pair. It is not the camera's, whose focal length is exactly the one
// given.
TEST_F(WholeCapture, AFurnishedRoomAtArmsLength) {
  const Capture capture = Take(test::FurnishedRoom(), 0.2);
  const Outcome room = Solve("furnished room, 20 cm arm", capture, Pairs(capture));
  EXPECT_EQ(room.placed, 32u);
  EXPECT_EQ(room.pieces, 1);
  EXPECT_LT(room.medianDeg, 2.0);
  EXPECT_LT(room.maxDeg, 2.7);
  EXPECT_EQ(room.wrongPairs, 0);
  EXPECT_GT(room.focalScale, 1.09);
  EXPECT_LT(room.focalScale, 1.15);
}

// The two copies hang one planned cell apart, 36 degrees, so a frame of one laid on a frame of the
// other is further from its sensor than a pair may be. The two frames nothing else joins on are left
// to the sensor, three degrees out against neighbours that it has three degrees out as well.
TEST_F(WholeCapture, TheSamePictureTwice) {
  const Capture capture = Take(test::HallWithTwoPictures(true));
  const Outcome hall = Solve("the same picture twice", capture, Pairs(capture));
  EXPECT_GE(hall.placed, 30u);
  EXPECT_LE(hall.pieces, 3);
  EXPECT_LT(hall.medianDeg, 0.3);
  EXPECT_LT(hall.maxDeg, 4.5);
  EXPECT_EQ(hall.wrongPairs, 0);

  // Where every other heading is ten degrees out as well, 28 degrees would let one of them in.
  Capture turned = capture;
  for (size_t i = 1; i < turned.priors.size(); i += 2) {
    Quat& prior = turned.priors[i].pose.orientation;
    prior = Normalize(Multiply(FromAxisAngle(Vec3{0, 1, 0}, 10 / kDegPerRad), prior));
  }
  const Outcome out = Solve("the same, every other heading out", turned, Pairs(turned));
  EXPECT_LT(out.medianDeg, 0.3);
  EXPECT_EQ(out.wrongPairs, 0);
}

// A compass that is bent differently in each direction, so that the photos are not where the plan has
// them, and an arm, so that no two of them fit exactly. One gap in the middle ring has no pair. Were the
// two that close the rings beside it left out, everything that does not add up would meet there, and the
// room would jump by eighteen degrees.
TEST_F(WholeCapture, ABentCompassAtArmsLengthOpensNoRing) {
  for (const double bentDeg : {0.0, 5.0, 10.0, 20.0, 30.0}) {
    const Capture capture = Take(test::FurnishedRoom(), 0.25, bentDeg);
    const Outcome room = Solve("furnished room, 25 cm arm, bent compass", capture, Pairs(capture));
    test::Placing placing{capture.truth, room.rotations,  room.focalScale,
                          0.25,          Vec3{5, 2.6, 4}, {}};
    const test::BorderSteps steps = test::StepsAtTheBorders(placing);
    Print(steps);
    EXPECT_LT(steps.mostDeg, 2.2) << bentDeg;
    EXPECT_LT(steps.worstDeg, 3.3) << bentDeg;
    EXPECT_LT(steps.shareOver3Deg, 0.02) << bentDeg;

    // What no turning of the photos takes back the painter does.
    placing.shifted = ShiftsOf(room);
    const test::BorderSteps evened = test::StepsAtTheBorders(placing);
    Print(evened);
    EXPECT_LT(evened.mostDeg, 0.9) << bentDeg;
    EXPECT_LT(evened.worstDeg, 2.4) << bentDeg;
    EXPECT_EQ(room.wrongPairs, 0) << bentDeg;
  }
}

// Two pairs in three find nothing to match, and what the rest say of the lens is wrong by the arm. The
// sensor joins the frames up and says how wide the lens is. By the pairs alone, 42% of the borders jump by
// more than three degrees, at worst by twelve.
TEST_F(WholeCapture, ABareRoomAtArmsLengthIsHeldTogetherByTheSensor) {
  const Capture capture = Take(test::SparseOffice(), 0.25, 0.0);
  const Outcome office = Solve("sparse office, 25 cm arm", capture, Pairs(capture));
  const test::BorderSteps steps =
      test::StepsAtTheBorders({capture.truth, office.rotations, office.focalScale, 0.25,
                               Vec3{8, 2.7, 6}, ShiftsOf(office)});
  Print(steps);
  EXPECT_LT(steps.mostDeg, 2.6);
  EXPECT_LT(steps.worstDeg, 4.3);
  EXPECT_LT(steps.shareOver3Deg, 0.08);
}

}  // namespace
}  // namespace sphanorama
