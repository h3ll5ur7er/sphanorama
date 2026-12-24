#pragma once

#include <vector>

#include "sphanorama/types.h"

namespace sphanorama::test {

// How wrong a set of estimated frame rotations is, against rotations we know.
//
// A reconstruction turned as a whole is the same reconstruction, so the common rotation (the gauge)
// is removed first and what is left is measured. `Quat` is device to world, so the gauge acts on
// the left. Two consequences:
//
// - One frame always scores zero, since the gauge absorbs all of its error.
// - One bad frame drags the alignment, and every good frame inherits the same error, so it moves the
//   median too, by roughly 1/N. One frame turned by 120 degrees, the rest exact: 6.59 degrees at 9
//   frames, 1.68 at 31, 0.83 at 61. The median is steadier than the mean, not immune, and a single
//   bad frame shows in `maxDeg`.

struct RotationScore {
  std::vector<double> perFrameDeg;  // one per input pair, in the order given
  double medianDeg = 0;             // the number the roadmap's target is about
  double meanDeg = 0;
  double maxDeg = 0;
  Quat alignment;  // the gauge that was removed, for a caller that wants to see it

  // False when more than one rotation aligns equally well, so the one returned is arbitrary, and so
  // is how the error is shared among the frames. Two frames 180 degrees apart are the reachable
  // case: either input order puts all of it on one frame.
  bool alignmentIsUnique = true;

  bool valid = false;
};

// The rotation that best carries `estimated` onto `truth`: the one that maximises the summed
// squared quaternion dot products, which is Markley's average of the residuals. `valid` is false
// for empty input, for lists of two lengths, and where a quaternion is not a rotation
// (`IsUsableRotation`).
struct GaugeAlignment {
  Quat rotation;
  bool isUnique = true;  // as `RotationScore::alignmentIsUnique`
  bool valid = false;
};
GaugeAlignment BestGaugeAlignment(const std::vector<Quat>& estimated,
                                  const std::vector<Quat>& truth);

// Per-frame angular error with the gauge removed. `medianDeg` of an even count is the mean of the
// two middle values.
RotationScore ScoreRotations(const std::vector<Quat>& estimated, const std::vector<Quat>& truth);

}  // namespace sphanorama::test
