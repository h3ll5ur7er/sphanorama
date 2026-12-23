#include "utilities/quaternion_average.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

#include "utilities/quaternion.h"

namespace sphanorama {
namespace {

// Far more than are used: see `DominantEigenvector`. A budget of four fails
// `AverageQuaternions.TwoRotationsAnyDistanceApartAverageToTheirNormalisedSum`.
constexpr int kJacobiSweeps = 24;

// The off-diagonal weight below which the matrix counts as diagonal, as a share of the squared
// trace: the entries scale with the weight total, which is the trace. Loosened to 1e-28 it stops
// early enough to fail the same test.
constexpr double kOffDiagonalSettled = 1e-30;

// Relative separation below which the top two eigenvalues count as equal. Not zero, because the
// sweeps' own rounding leaves a tie a few ulps wide. The tests hold it between 2e-14, which is that
// width, and 1.7e-9: within about 1e-7 degrees of a half turn.
constexpr double kEigenvalueGap = 1e-12;

struct Eigen {
  double vector[4]{};
  double separation = 1;
};

// The eigenvector of the largest eigenvalue of a 4x4 symmetric matrix, by cyclic Jacobi. It takes 4
// sweeps and rarely 6, however close the top two eigenvalues are. Power iteration slows down as
// they close: on 60 unrelated rotations, which is a sphere's size, it runs out of 200 iterations
// 45.6% of the time (ADR 0049).
Eigen DominantEigenvector(double m[4][4]) {
  // The trace is invariant under the rotations below. It is at least 1, since `AverageQuaternions`
  // divides the weights by the heaviest.
  double trace = 0;
  for (int k = 0; k < 4; ++k) trace += m[k][k];
  const double scale = trace * trace;

  double v[4][4]{};
  for (int k = 0; k < 4; ++k) v[k][k] = 1.0;

  for (int sweep = 0; sweep < kJacobiSweeps; ++sweep) {
    double offDiagonal = 0;
    for (int p = 0; p < 4; ++p) {
      for (int q = p + 1; q < 4; ++q) offDiagonal += m[p][q] * m[p][q];
    }
    if (offDiagonal <= kOffDiagonalSettled * scale) break;

    for (int p = 0; p < 4; ++p) {
      for (int q = p + 1; q < 4; ++q) {
        if (m[p][q] == 0.0) continue;
        const double theta = (m[q][q] - m[p][p]) / (2.0 * m[p][q]);
        const double sign = (theta >= 0.0) ? 1.0 : -1.0;
        const double t = sign / (std::abs(theta) + std::sqrt(theta * theta + 1.0));
        const double c = 1.0 / std::sqrt(t * t + 1.0);
        const double s = t * c;

        for (int k = 0; k < 4; ++k) {
          const double mkp = m[k][p];
          const double mkq = m[k][q];
          m[k][p] = c * mkp - s * mkq;
          m[k][q] = s * mkp + c * mkq;
        }
        for (int k = 0; k < 4; ++k) {
          const double mpk = m[p][k];
          const double mqk = m[q][k];
          m[p][k] = c * mpk - s * mqk;
          m[q][k] = s * mpk + c * mqk;
        }
        for (int k = 0; k < 4; ++k) {
          const double vkp = v[k][p];
          const double vkq = v[k][q];
          v[k][p] = c * vkp - s * vkq;
          v[k][q] = s * vkp + c * vkq;
        }
      }
    }
  }

  int largest = 0;
  for (int k = 1; k < 4; ++k) {
    if (m[k][k] > m[largest][largest]) largest = k;
  }

  // With the top two equal, which vector comes back is decided by the order of the scan above.
  int second = -1;
  for (int k = 0; k < 4; ++k) {
    if (k == largest) continue;
    if (second < 0 || m[k][k] > m[second][second]) second = k;
  }
  // At least a quarter of the trace, so positive.
  const double top = m[largest][largest];
  return Eigen{{v[0][largest], v[1][largest], v[2][largest], v[3][largest]},
               (top - m[second][second]) / top};
}

}  // namespace

QuaternionAverage AverageQuaternions(std::span<const Quat> rotations,
                                     std::span<const double> weights) {
  QuaternionAverage out;
  if (rotations.empty()) return out;
  if (!weights.empty() && weights.size() != rotations.size()) return out;

  // The whole input is checked before any of it is summed. Each norm is kept, so that the sum
  // divides by the number the check tested, and not by a second evaluation of it (`UsableNorm`).
  std::vector<double> norms;
  norms.reserve(rotations.size());
  for (const Quat& q : rotations) {
    const std::optional<double> norm = UsableNorm(q);
    if (!norm) return out;
    norms.push_back(*norm);
  }
  double heaviest = 0;
  for (const double w : weights) {
    if (!std::isfinite(w) || w < 0.0) return out;
    heaviest = std::max(heaviest, w);
  }
  if (!weights.empty() && !(heaviest > 0.0)) return out;

  // The sum of weighted squared dot products with `g` is `g^T M g`, for M the weighted
  // outer-product sum.
  //
  // Each input is normalised, or its squared norm would be a second weight that nobody asked for.
  // Each weight is divided by the heaviest, or a large total squares to an infinity in the
  // eigensolver's stopping rule, and it stops before it has turned anything. Dividing by the total
  // could overflow itself.
  double m[4][4]{};
  for (size_t i = 0; i < rotations.size(); ++i) {
    const Quat& q = rotations[i];
    const double e[4]{q.w / norms[i], q.x / norms[i], q.y / norms[i], q.z / norms[i]};
    const double weight = weights.empty() ? 1.0 : weights[i] / heaviest;
    for (int r = 0; r < 4; ++r) {
      for (int c = 0; c < 4; ++c) m[r][c] += weight * e[r] * e[c];
    }
  }

  const Eigen eigen = DominantEigenvector(m);

  // No check on the result: Jacobi's eigenvectors are orthonormal by construction.
  out.rotation =
      Normalize(Quat{eigen.vector[0], eigen.vector[1], eigen.vector[2], eigen.vector[3]});
  out.isUnique = eigen.separation > kEigenvalueGap;
  out.separation = eigen.separation;
  out.valid = true;
  return out;
}

}  // namespace sphanorama
