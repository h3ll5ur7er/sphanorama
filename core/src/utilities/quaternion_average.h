#pragma once

#include <span>

#include "sphanorama/types.h"

namespace sphanorama {

// The one rotation that best represents many, with an optional weight on each. It maximises the sum
// of weighted squared dot products with the inputs, which is Markley's average (ADR 0049). It
// agrees with the least sum of squared angles to second order, so the two part only where the
// inputs are far apart.
//
// Which sign a quaternion is written with does not matter. In an arithmetic mean it does.

struct QuaternionAverage {
  Quat rotation;

  // False when the top two eigenvalues are equal, so that the answer is an arbitrary one of many
  // that are as good. Two rotations exactly a half turn apart are the reachable case.
  bool isUnique = true;

  // How far the answer is from a tie: the gap between the top two eigenvalues over the top one,
  // from one for a single rotation down to zero for a half turn. For a caller that judges a tie by
  // its own measure. A refusal leaves it at one, since zero is an answer.
  double separation = 1;

  bool valid = false;
};

// `weights` is either empty, meaning every rotation counts the same, or parallel to `rotations`.
// Only their ratios matter, so inlier counts will do. A weight of zero takes its rotation out of
// the average.
//
// Not `valid` for no rotations, weights of another length, an input that is not a rotation
// (`IsUsableRotation`), a weight that is negative or not finite, or every weight zero.
QuaternionAverage AverageQuaternions(std::span<const Quat> rotations,
                                     std::span<const double> weights);

}  // namespace sphanorama
