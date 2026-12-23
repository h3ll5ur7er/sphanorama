// Our camera model against OpenCV's. `camera_model.h` says that a calibration's `k1 k2 p1 p2 k3`
// can be used unchanged. `Project.TheDistortionTermsAreOpenCVsInOpenCVsOrder` checks that against
// constants worked out by hand, and this against OpenCV itself.
//
// `cv::projectPoints` is a closed form, so any difference is one of the model.
// `cv::undistortPoints` runs five passes of a fixed-point iteration and does not converge on every
// lens, so `Unproject` is asked to invert OpenCV's forward map and not to agree with its inverse.
//
// The two tests of ADR 0061's shift are here for OpenCV's SVD.
#include <gtest/gtest.h>

#include <opencv2/calib3d.hpp>
#include <opencv2/core.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <string>
#include <vector>

#include "utilities/camera_model.h"
#include "utilities/quaternion.h"

namespace sphanorama {
namespace {

constexpr double kDegPerRad = 180.0 / std::numbers::pi;

Intrinsics Phone() { return LensFromFieldOfView(66.0, 50.0, 960, 1280); }

Intrinsics Distorted() {
  Intrinsics lens = Phone();
  lens.k1 = -0.28;
  lens.k2 = 0.12;
  lens.k3 = -0.02;
  lens.p1 = 0.001;
  lens.p2 = -0.0015;
  return lens;
}

cv::Mat CameraMatrix(const Intrinsics& lens) {
  return (cv::Mat_<double>(3, 3) << lens.fx, 0, lens.cx, 0, lens.fy, lens.cy, 0, 0, 1);
}

// In OpenCV's order.
cv::Mat DistCoeffs(const Intrinsics& lens) {
  return (cv::Mat_<double>(1, 5) << lens.k1, lens.k2, lens.p1, lens.p2, lens.k3);
}

// Camera space here is -Z forward and +Y up, and OpenCV's is +Z forward and +Y down.
cv::Point3d ToOpenCV(const Vec3& d) { return cv::Point3d(d.x, -d.y, -d.z); }

std::vector<cv::Point2d> ProjectWithOpenCV(const Intrinsics& lens,
                                           const std::vector<cv::Point3d>& points) {
  std::vector<cv::Point2d> pixels;
  const cv::Mat zero = cv::Mat::zeros(3, 1, CV_64F);
  cv::projectPoints(points, zero, zero, CameraMatrix(lens), DistCoeffs(lens), pixels);
  return pixels;
}

TEST(CameraModelAgainstOpenCV, ProjectAgreesWithProjectPoints) {
  for (const Intrinsics& lens : {Phone(), Distorted()}) {
    std::vector<cv::Point3d> points;
    std::vector<Vec3> directions;
    for (int hi = 0; hi <= 16; ++hi) {
      const double h = -32.0 + 4.0 * static_cast<double>(hi);
      for (int vi = 0; vi <= 12; ++vi) {
        const double v = -24.0 + 4.0 * static_cast<double>(vi);
        const Vec3 d{std::tan(h / kDegPerRad), std::tan(v / kDegPerRad), -1.0};
        directions.push_back(d);
        points.push_back(ToOpenCV(d));
      }
    }
    const std::vector<cv::Point2d> theirs = ProjectWithOpenCV(lens, points);
    ASSERT_EQ(theirs.size(), directions.size());

    for (size_t i = 0; i < directions.size(); ++i) {
      const ProjectedPixel ours = Project(lens, directions[i]);
      ASSERT_TRUE(ours.valid) << i;
      // Both evaluate the same polynomial in double precision, so only the order of the arithmetic
      // differs. The least that a misplaced coefficient moves a pixel by is 4.4 px.
      EXPECT_NEAR(ours.pixel.x, theirs[i].x, 1e-4) << i;
      EXPECT_NEAR(ours.pixel.y, theirs[i].y, 1e-4) << i;
    }
  }
}

TEST(CameraModelAgainstOpenCV, UnprojectInvertsOpenCVsForwardMap) {
  for (const Intrinsics& lens : {Phone(), Distorted()}) {
    std::vector<cv::Point3d> points;
    std::vector<Vec3> directions;
    for (int hi = 0; hi <= 12; ++hi) {
      const double h = -30.0 + 5.0 * static_cast<double>(hi);
      for (int vi = 0; vi <= 8; ++vi) {
        const double v = -22.0 + 5.5 * static_cast<double>(vi);
        const Vec3 d = Normalize(Vec3{std::tan(h / kDegPerRad), std::tan(v / kDegPerRad), -1.0});
        directions.push_back(d);
        points.push_back(ToOpenCV(d));
      }
    }
    const std::vector<cv::Point2d> theirs = ProjectWithOpenCV(lens, points);

    for (size_t i = 0; i < directions.size(); ++i) {
      const UnprojectedDirection back = Unproject(lens, Pixel{theirs[i].x, theirs[i].y});
      ASSERT_TRUE(back.valid) << i;
      EXPECT_LT(AngleBetweenDirections(back.direction, directions[i]) * kDegPerRad, 1e-6) << i;
    }
  }
}

TEST(CameraModelAgainstOpenCV, TheWideLensOpenCVsOwnInverseCannotSolveIsSolvedHere) {
  // 115 degrees, k1 = -0.3, k2 = 0.1: it folds nowhere, and the five passes of OpenCV's inverse are
  // not enough for it.
  Intrinsics lens = LensFromFieldOfView(115.0, 90.0, 960, 1280);
  lens.k1 = -0.3;
  lens.k2 = 0.1;
  ASSERT_TRUE(IsUsableLens(lens));

  const Vec3 edge = Normalize(Vec3{-1.669160308753443, 0.0, -1.0});
  const std::vector<cv::Point2d> theirs = ProjectWithOpenCV(lens, {ToOpenCV(edge)});
  ASSERT_EQ(theirs.size(), 1u);
  // OpenCV puts this direction on the frame's left edge.
  EXPECT_NEAR(theirs[0].x, 0.0, 1e-6);

  const UnprojectedDirection back = Unproject(lens, Pixel{theirs[0].x, theirs[0].y});
  ASSERT_TRUE(back.valid);
  EXPECT_LT(AngleBetweenDirections(back.direction, edge) * kDegPerRad, 1e-6);
}


// The rotation that best carries `from` onto `to`, both unit directions, by Kabsch. With no guard
// against a degenerate set or a reflection, because a frame's worth of correspondences is neither.
//
// The same arithmetic as the engine's `KabschRotation`, so it does not say that one is right. The
// `+0.50` row checks it: its correspondences are exact.
cv::Matx33d BestRotation(const std::vector<cv::Vec3d>& from, const std::vector<cv::Vec3d>& to) {
  cv::Matx33d covariance = cv::Matx33d::zeros();
  for (size_t at = 0; at < from.size(); ++at) {
    covariance += cv::Matx33d(to[at][0] * from[at][0], to[at][0] * from[at][1], to[at][0] * from[at][2],
                              to[at][1] * from[at][0], to[at][1] * from[at][1], to[at][1] * from[at][2],
                              to[at][2] * from[at][0], to[at][2] * from[at][1], to[at][2] * from[at][2]);
  }
  cv::Matx33d u, vt;
  cv::Matx31d w;
  cv::SVD::compute(covariance, w, u, vt);
  return u * vt;
}

double AngleBetweenDeg(const cv::Matx33d& a, const cv::Matx33d& b) {
  const cv::Matx33d between = a.t() * b;
  const double trace = between(0, 0) + between(1, 1) + between(2, 2);
  return std::acos(std::clamp((trace - 1.0) / 2.0, -1.0, 1.0)) * kDegPerRad;
}

cv::Matx33d TurnAboutY(double degrees) {
  const double t = degrees / kDegPerRad;
  return cv::Matx33d(std::cos(t), 0, std::sin(t), 0, 1, 0, -std::sin(t), 0, std::cos(t));
}

// Rodrigues, for a turn about any axis.
cv::Matx33d TurnAbout(const cv::Vec3d& axis, double degrees) {
  const cv::Vec3d n = cv::normalize(axis);
  const double t = degrees / kDegPerRad;
  const double c = std::cos(t), s = std::sin(t), k = 1.0 - c;
  return cv::Matx33d(c + n[0] * n[0] * k,        n[0] * n[1] * k - n[2] * s, n[0] * n[2] * k + n[1] * s,
                     n[1] * n[0] * k + n[2] * s, c + n[1] * n[1] * k,        n[1] * n[2] * k - n[0] * s,
                     n[2] * n[0] * k - n[1] * s, n[2] * n[1] * k + n[0] * s, c + n[2] * n[2] * k);
}

cv::Vec3d ToCv(const Vec3& v) { return cv::Vec3d(v.x, v.y, v.z); }

// The correspondences in the model's own corner convention: every pixel centre of `lens` whose
// image after `about` lands inside the frame. Built once for each turn, so every row of a table is
// fitted to the same set.
void Correspond(const Intrinsics& lens, const cv::Matx33d& about, std::vector<Pixel>* a,
                std::vector<Pixel>* b) {
  for (int32_t y = 0; y < lens.height; ++y) {
    for (int32_t x = 0; x < lens.width; ++x) {
      const Pixel centre{static_cast<double>(x) + 0.5, static_cast<double>(y) + 0.5};
      const UnprojectedDirection ray = Unproject(lens, centre);
      if (!ray.valid) continue;
      // Where the second camera sees what the first saw at `centre`.
      const cv::Vec3d turned = about.t() * ToCv(ray.direction);
      const ProjectedPixel image = Project(lens, Vec3{turned[0], turned[1], turned[2]});
      if (!image.valid) continue;
      if (image.pixel.x < 0 || image.pixel.x > lens.width) continue;
      if (image.pixel.y < 0 || image.pixel.y > lens.height) continue;
      a->push_back(centre);
      b->push_back(image.pixel);
    }
  }
}

// How far from `about` a Kabsch fit lands when both sides are read through the engine's convention
// shifted by `shift`. Negative when a shifted pixel has no ray.
double FitErrorDeg(const Intrinsics& lens, const std::vector<Pixel>& a, const std::vector<Pixel>& b,
                   const cv::Matx33d& about, double shift) {
  std::vector<cv::Vec3d> from, to;
  from.reserve(a.size());
  to.reserve(b.size());
  for (size_t at = 0; at < a.size(); ++at) {
    const UnprojectedDirection ra =
        Unproject(lens, Pixel{a[at].x - 0.5 + shift, a[at].y - 0.5 + shift});
    const UnprojectedDirection rb =
        Unproject(lens, Pixel{b[at].x - 0.5 + shift, b[at].y - 0.5 + shift});
    if (!ra.valid || !rb.valid) return -1.0;
    from.push_back(ToCv(ra.direction));
    to.push_back(ToCv(rb.direction));
  }
  return AngleBetweenDeg(BestRotation(to, from), about);
}

// ADR 0061's shift table. `ReadBearings` hands OpenCV's keypoint coordinates to `Unproject`
// unchanged, so a feature at the centre of pixel `i` arrives as `i` where the model wants `i +
// 0.5`: the engine is at a shift of 0 and exact at +0.5.
//
// On the accuracy dataset's own lens, which is not square. A square one puts the `+0.00` row at
// 0.010395 and not 0.010498, which is wrong and looks plausible. A failure here means that ADR 0061
// is to be superseded, and not edited.
TEST(CameraModelAgainstOpenCV, TheHalfPixelShiftCostsTheAngleADR0061Publishes) {
  const Intrinsics lens = LensFromFieldOfView(66.0, 50.0, 640, 480);
  // So that a change to either angle fails here, and not as another table.
  ASSERT_NEAR(lens.fx, 492.756788, 1e-6);
  ASSERT_NEAR(lens.fy, 514.681661, 1e-6);

  const cv::Matx33d turn = TurnAboutY(30.0);

  std::vector<Pixel> inA, inB;
  Correspond(lens, turn, &inA, &inB);
  // The turn is about `+Y`, so the overlap is the whole height of the frame and this count does not
  // move with `fy`. That is why `fy` is checked above.
  ASSERT_EQ(inA.size(), 160000u) << "the overlap is not the one the ADR's figures were measured on";

  struct Row { double shift; double expectedDeg; };
  // ADR 0061's figures. What a wrong lens or a reversed turn moves grows with the distance from
  // `+0.50`, so the upper rows are the sensitive ones.
  const Row rows[] = {{-0.50, 0.021008}, {-0.25, 0.015752}, {0.00, 0.010498},
                      {0.25, 0.005248},  {0.50, 0.000000}};

  for (const Row& row : rows) {
    // `b` holds `turn.t() * a`, so the rotation that carries b onto a is `turn` itself. The other
    // way round the fit is out by the turn twice.
    const double error = FitErrorDeg(lens, inA, inB, turn, row.shift);
    ASSERT_GE(error, 0.0) << "a shifted pixel of a pinhole lens has no ray";
    EXPECT_NEAR(error, row.expectedDeg, 1e-5)
        << "shift " << row.shift << " fits the turn " << error << " degrees out";
  }

  // **A turn about `+Y` cannot see a flipped y.** The correspondences go through the model both
  // ways, so a mirror applied to `Project` and `Unproject` together moves them only where it does
  // not commute with the turn, and a y flip commutes with this one. A tilted axis commutes with
  // none of the three: under a y flip the second figure below is 0.022093.
  // `Unproject.ImageYRunsDownAndCameraYRunsUp` asserts the handedness itself.
  const cv::Matx33d tilted = TurnAbout(cv::Vec3d(1.0, 2.0, 3.0), 20.0);
  std::vector<Pixel> tiltedA, tiltedB;
  Correspond(lens, tilted, &tiltedA, &tiltedB);
  ASSERT_EQ(tiltedA.size(), 223602u) << "the tilted overlap is not the one these figures come from";

  // Exact at the correction whatever the axis, and a particular figure without it. Three unequal
  // components, so no sign flip commutes with the turn.
  EXPECT_NEAR(FitErrorDeg(lens, tiltedA, tiltedB, tilted, 0.5), 0.0, 1e-5)
      << "the correction is not exact about a tilted axis";
  EXPECT_NEAR(FitErrorDeg(lens, tiltedA, tiltedB, tilted, 0.0), 0.021664, 1e-5)
      << "the uncorrected shift costs a different angle about a tilted axis than it did";
}

// ADR 0061's second lens, the committed `synthetic-ring-4`'s. At 1e-6, the sixth place the ADR
// publishes to.
TEST(CameraModelAgainstOpenCV, TheHalfPixelShiftCostsTheCommittedLensTheAngleADR0061Publishes) {
  // Read from the dataset, so this is about the lens that is committed. The ADR's description of it
  // is then checked against it.
  cv::FileStorage truth(std::string(SPHANORAMA_TEST_DATA_DIR) + "/synthetic-ring-4/truth.json",
                        cv::FileStorage::READ | cv::FileStorage::FORMAT_JSON);
  ASSERT_TRUE(truth.isOpened());
  const cv::FileNode stored = truth["intrinsics"];
  // A missing key reads as zero, which for a distortion term is the expected value.
  for (const char* key :
       {"fx", "fy", "cx", "cy", "width", "height", "k1", "k2", "k3", "p1", "p2"}) {
    ASSERT_FALSE(stored[key].empty()) << "truth.json has no intrinsics." << key;
  }
  Intrinsics lens;
  lens.fx = static_cast<double>(stored["fx"]);
  lens.fy = static_cast<double>(stored["fy"]);
  lens.cx = static_cast<double>(stored["cx"]);
  lens.cy = static_cast<double>(stored["cy"]);
  lens.width = static_cast<int32_t>(static_cast<int>(stored["width"]));
  lens.height = static_cast<int32_t>(static_cast<int>(stored["height"]));
  for (const char* term : {"k1", "k2", "k3", "p1", "p2"}) {
    ASSERT_EQ(static_cast<double>(stored[term]), 0.0) << term << ": the ADR's lens is undistorted";
  }
  const Intrinsics described = LensFromFieldOfView(66.0, 50.0, 48, 36);
  ASSERT_EQ(lens.width, described.width);
  ASSERT_EQ(lens.height, described.height);
  ASSERT_NEAR(lens.fx, described.fx, 1e-9);
  ASSERT_NEAR(lens.fy, described.fy, 1e-9);
  ASSERT_EQ(lens.cx, described.cx);
  ASSERT_EQ(lens.cy, described.cy);
  ASSERT_NEAR(lens.fx, 36.956759, 1e-6);
  ASSERT_NEAR(lens.fy, 38.601125, 1e-6);

  // About `+Y`, as the ADR says: the axis decides the figures.
  const cv::Matx33d turn = TurnAboutY(7.0);
  std::vector<Pixel> inA, inB;
  Correspond(lens, turn, &inA, &inB);
  ASSERT_EQ(inA.size(), 1488u) << "the overlap is not the one the ADR's figures were measured on";

  struct Row { double shift; double expectedDeg; };
  // `-0.5` is 2.0037 times `+0.0` and not twice it, because the tangent of a growing offset is not
  // quite linear in it. `+0.5` is exact by construction, so it checks the fit and not the lens.
  const Row rows[] = {{-0.50, 0.108482}, {0.00, 0.054141}, {0.50, 0.000000}};
  for (const Row& row : rows) {
    const double error = FitErrorDeg(lens, inA, inB, turn, row.shift);
    ASSERT_GE(error, 0.0) << "a shifted pixel of a pinhole lens has no ray";
    EXPECT_NEAR(error, row.expectedDeg, 1e-6)
        << "shift " << row.shift << " fits the turn " << error << " degrees out";
  }

  // About `+X` the same lens and angle cost about half as much, because the frame is wider than it
  // is tall. So the ADR names the axis.
  const cv::Matx33d aboutX = TurnAbout(cv::Vec3d(1.0, 0.0, 0.0), 7.0);
  std::vector<Pixel> xA, xB;
  Correspond(lens, aboutX, &xA, &xB);
  ASSERT_EQ(xA.size(), 1470u) << "the overlap about x is not the one the ADR quotes";
  EXPECT_NEAR(FitErrorDeg(lens, xA, xB, aboutX, 0.0), 0.027560, 1e-6);
}

}  // namespace
}  // namespace sphanorama
