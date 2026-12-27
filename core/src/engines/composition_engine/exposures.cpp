#include "engines/composition_engine/exposures.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>

#include "engines/composition_engine/tone.h"
#include "utilities/equirect.h"

namespace sphanorama {
namespace {

// Blocks along the longer edge of a frame. One is then two degrees across on a phone: wider than what
// parallax shifts, so that two frames that disagree by a degree still see the same light in it.
constexpr int32_t kBlocks = 32;
// A pixel with a colour above this says only that there was more light.
constexpr uint8_t kBurnt = 249;
// Added to the light before its logarithm is taken, or the noise in black would weigh most of all.
constexpr double kBlack = 0.002;

// The directions in which the frames are compared, on a grid this many wide: about four degrees apart.
constexpr int32_t kAsked = 96;
// The frames compared in one direction, the squarest. No sphere the app plans has as many there.
constexpr size_t kMostCompared = 8;
// How far two frames' light may be apart, as a logarithm, before that says less of their exposures than
// of something else: parallax, a frame placed wrong, somebody who walked by.
constexpr double kPlausible = 0.15;
// How much a frame is held to the exposure it was taken with, against what an overlap of a steradian
// says. Little, so that a ring of frames closes on what they show; and enough that nothing drifts.
constexpr double kHold = 1e-3;
// How much of what the frames about a direction are multiplied by is given back there. A camera exposes
// each part of a room so that it can be seen, and one exposure for all of it burns out the side with the
// window and leaves the other black. As a mean over a quarter of the sphere it draws no border.
constexpr double kGivenBack = 0.7;

// The mean about each block, of `channels` numbers each: over a square of five, the middle counting most.
// Towards an edge over a smaller one, since a mean of one side only would be of somewhere further in.
void Soften(std::vector<float>& values, int32_t channels, int32_t columns, int32_t rows) {
  constexpr std::array<std::array<float, 5>, 3> kWeights = {
      {{0, 0, 1, 0, 0}, {0, 0.25F, 0.5F, 0.25F, 0}, {0.0625F, 0.25F, 0.375F, 0.25F, 0.0625F}}};
  std::vector<float> softened(values.size());
  const auto pass = [&](int32_t along, int32_t step, int32_t across, int32_t line) {
    for (int32_t j = 0; j < across; ++j) {
      for (int32_t i = 0; i < along; ++i) {
        const int32_t reach = std::min({i, along - 1 - i, 2});
        for (int32_t c = 0; c < channels; ++c) {
          float sum = 0;
          for (int32_t k = -reach; k <= reach; ++k) {
            sum += kWeights[static_cast<size_t>(reach)][static_cast<size_t>(k + 2)] *
                   values[static_cast<size_t>((j * line + (i + k) * step) * channels + c)];
          }
          softened[static_cast<size_t>((j * line + i * step) * channels + c)] = sum;
        }
      }
    }
    values.swap(softened);
  };
  pass(columns, 1, rows, columns);
  pass(rows, columns, columns, 1);
}

// Two frames looking the same way.
struct Compared {
  size_t a, b;
  double weight;                // in steradians, less where either says little
  std::array<double, 3> apart;  // how much more light `a` has, as a logarithm
  double outward;               // how much further out in its frame it lies in `a`
};

std::vector<Compared> CompareAll(std::span<const FrameView> views,
                                 std::span<const FrameGlance* const> glances) {
  struct Seen {
    size_t index;
    double facing;
    Pixel at;
    FrameGlance::Block block;
  };
  std::vector<Compared> all;
  std::vector<Seen> seen;
  const EquirectGrid grid{kAsked, kAsked / 2};
  // The steradians that a point of the grid stands for on the horizon, and less towards the poles.
  constexpr double kApart = 2 * std::numbers::pi / kAsked;
  constexpr double kShare = kApart * kApart;
  for (int32_t y = 0; y < kAsked / 2; ++y) {
    for (int32_t x = 0; x < kAsked; ++x) {
      const Vec3 way = grid.At(x, y);
      seen.clear();
      for (size_t i = 0; i < views.size(); ++i) {
        const double facing = views[i].Facing(way);
        if (!views[i].MightSee(facing)) continue;
        const std::optional<Pixel> at = views[i].Landing(way);
        if (!at) continue;
        const auto later = std::find_if(seen.begin(), seen.end(),
                                        [&](const Seen& other) { return other.facing < facing; });
        seen.insert(later, Seen{i, facing, *at, Glanced(*glances[i], views[i], *at)});
        if (seen.size() > kMostCompared) seen.pop_back();
      }
      const double share = kShare * std::hypot(way.x, way.z);
      for (size_t a = 0; a + 1 < seen.size(); ++a) {
        for (size_t b = a + 1; b < seen.size(); ++b) {
          Compared pair{seen[a].index, seen[b].index, share, {}, 0};
          for (const Seen* one : {&seen[a], &seen[b]}) {
            // By the fourth power, since a block of which a tenth is burnt out is mostly a window.
            const double trust = one->block.trust * one->block.trust;
            pair.weight *= trust * trust;
            // Nothing up to a level of 5, which is noise, and all of it from 40 on.
            const float darkest =
                std::min({one->block.light[0], one->block.light[1], one->block.light[2]});
            pair.weight *= std::clamp((darkest + 5.7) / 1.9, 0.0, 1.0);
          }
          if (pair.weight <= 1e-3 * share) continue;
          for (size_t c = 0; c < 3; ++c) {
            pair.apart[c] = static_cast<double>(seen[a].block.light[c]) - seen[b].block.light[c];
          }
          pair.outward = views[pair.a].Outward(seen[a].at) - views[pair.b].Outward(seen[b].at);
          all.push_back(pair);
        }
      }
    }
  }
  return all;
}

// The unknowns: three logarithms to a frame, and the falloff they share at the end.
using Unknowns = std::vector<double>;

// How far apart the two still are under `now`, a channel at a time, `known` saying whether to count what
// they are apart by themselves.
double Apart(const Compared& pair, const Unknowns& now, size_t channel, bool known) {
  return now[pair.a * 3 + channel] - now[pair.b * 3 + channel] + now.back() * pair.outward +
         (known ? pair.apart[channel] : 0.0);
}

// What pulls on each unknown, `trusted` being how much of its weight each pair still has.
void Pull(const std::vector<Compared>& pairs, const std::vector<double>& trusted,
          const Unknowns& now, bool known, Unknowns& pull) {
  for (size_t i = 0; i < now.size(); ++i) pull[i] = kHold * now[i];
  for (size_t i = 0; i < pairs.size(); ++i) {
    const Compared& pair = pairs[i];
    for (size_t c = 0; c < 3; ++c) {
      const double force = pair.weight * trusted[i] * Apart(pair, now, c, known);
      pull[pair.a * 3 + c] += force;
      pull[pair.b * 3 + c] -= force;
      pull.back() += force * pair.outward;
    }
  }
}

// The unknowns under which the pairs come out nearest to each other, by conjugate gradients from where
// they are: no matrix, whatever the number of frames, and nobody comes first.
void Settle(const std::vector<Compared>& pairs, const std::vector<double>& trusted, Unknowns& now) {
  constexpr int kMostSteps = 60;
  Unknowns pull(now.size()), along(now.size()), against(now.size());
  Pull(pairs, trusted, now, true, pull);
  double left = 0;
  for (size_t i = 0; i < now.size(); ++i) {
    along[i] = -pull[i];
    left += pull[i] * pull[i];
  }
  const double enough = 1e-14 + left * 1e-9;
  for (int step = 0; step < kMostSteps && left > enough; ++step) {
    Pull(pairs, trusted, along, false, against);
    double curve = 0;
    for (size_t i = 0; i < now.size(); ++i) curve += along[i] * against[i];
    const double far = left / curve;
    double next = 0;
    for (size_t i = 0; i < now.size(); ++i) {
      now[i] += far * along[i];
      pull[i] += far * against[i];
      next += pull[i] * pull[i];
    }
    for (size_t i = 0; i < now.size(); ++i) along[i] = -pull[i] + next / left * along[i];
    left = next;
  }
}

}  // namespace

FrameGlance GlanceAt(const PinnedFrame& pixels, const FrameRef& frame) {
  FrameGlance glance;
  glance.frame = frame.id;
  const int32_t longer = std::max(frame.width, frame.height);
  const int32_t blocks = std::min(kBlocks, longer);
  const auto along = [&](int32_t size) {
    return std::max(1, (size * blocks + longer / 2) / longer);
  };
  glance.columns = along(frame.width);
  glance.rows = along(frame.height);
  std::vector<float> means;  // three levels and the trust, to a block
  means.reserve(static_cast<size_t>(glance.columns * glance.rows * 4));
  for (int32_t row = 0; row < glance.rows; ++row) {
    const int32_t top = row * frame.height / glance.rows;
    const int32_t bottom = (row + 1) * frame.height / glance.rows;
    for (int32_t column = 0; column < glance.columns; ++column) {
      const int32_t left = column * frame.width / glance.columns;
      const int32_t right = (column + 1) * frame.width / glance.columns;
      std::array<uint32_t, 4> sums{};
      for (int32_t y = top; y < bottom; ++y) {
        const uint8_t* pixel = pixels.Row(y) + static_cast<size_t>(left) * 4;
        for (int32_t x = left; x < right; ++x, pixel += 4) {
          for (size_t c = 0; c < 3; ++c) sums[c] += pixel[c];
          sums[3] += std::max(pixel[0], std::max(pixel[1], pixel[2])) <= kBurnt ? 1U : 0U;
        }
      }
      const auto area = static_cast<float>((bottom - top) * (right - left));
      for (const uint32_t sum : sums) means.push_back(static_cast<float>(sum) / area);
    }
  }
  Soften(means, 4, glance.columns, glance.rows);
  glance.blocks.resize(means.size() / 4);
  for (size_t i = 0; i < glance.blocks.size(); ++i) {
    for (size_t c = 0; c < 3; ++c) {
      glance.blocks[i].light[c] = static_cast<float>(std::log(LightOf(means[i * 4 + c]) + kBlack));
    }
    glance.blocks[i].trust = means[i * 4 + 3];
  }
  return glance;
}

FrameGlance::Block Glanced(const FrameGlance& glance, const FrameView& view, const Pixel& at) {
  const auto between = [](double place, int32_t size, int32_t blocks) {
    return std::clamp(place / size * blocks - 0.5, 0.0, blocks - 1.0);
  };
  const double x = between(at.x, view.lens().width, glance.columns);
  const double y = between(at.y, view.lens().height, glance.rows);
  const auto left = static_cast<int32_t>(x);
  const auto top = static_cast<int32_t>(y);
  const int32_t right = std::min(left + 1, glance.columns - 1);
  const int32_t bottom = std::min(top + 1, glance.rows - 1);
  const auto along = static_cast<float>(x - left);
  const auto down = static_cast<float>(y - top);
  const auto block = [&](int32_t column, int32_t row) -> const FrameGlance::Block& {
    return glance.blocks[static_cast<size_t>(row * glance.columns + column)];
  };
  const FrameGlance::Block* corners[] = {&block(left, top), &block(right, top),
                                         &block(left, bottom), &block(right, bottom)};
  const auto mean = [&](auto value) {
    const float upper = value(*corners[0]) + (value(*corners[1]) - value(*corners[0])) * along;
    const float lower = value(*corners[2]) + (value(*corners[3]) - value(*corners[2])) * along;
    return upper + (lower - upper) * down;
  };
  FrameGlance::Block made;
  for (size_t c = 0; c < 3; ++c) {
    made.light[c] = mean([c](const FrameGlance::Block& b) { return b.light[c]; });
  }
  made.trust = mean([](const FrameGlance::Block& b) { return b.trust; });
  return made;
}

Exposures EvenedOut(std::span<const FrameView> views, std::span<const FrameGlance* const> glances) {
  const std::vector<Compared> pairs = CompareAll(views, glances);
  std::vector<double> trusted(pairs.size());
  Unknowns now(views.size() * 3 + 1, 0.0);
  // At first a pair pulls with the same force from any distance, so that whichever way most of them pull
  // wins. After that the ones that are far out let go.
  constexpr int kSamePull = 3;
  constexpr int kRounds = 8;
  for (int round = 0; round < kRounds; ++round) {
    for (size_t i = 0; i < pairs.size(); ++i) {
      double square = 0;
      for (size_t c = 0; c < 3; ++c) {
        const double apart = Apart(pairs[i], now, c, true);
        square += apart * apart / 3;
      }
      const double near = 1 / (1 + square / (kPlausible * kPlausible));
      trusted[i] = round < kSamePull ? std::sqrt(near) : near;
    }
    Settle(pairs, trusted, now);
  }
  Exposures made;
  made.falloff = now.back();
  now.pop_back();
  made.gains = std::move(now);
  return made;
}

std::array<double, 3> SharedLight::Evened(size_t index, const FrameGlance::Block& block,
                                          const Pixel& at) const {
  const double back = falloff_ * views_[index].Outward(at);
  std::array<double, 3> light;
  for (size_t c = 0; c < 3; ++c) light[c] = block.light[c] + gains_[index * 3 + c] + back;
  return light;
}

std::array<float, 3> SharedLight::GainOf(size_t index, const Vec3& way, const Pixel& at) const {
  // What a frame counts where it is burnt out, for where all of them are.
  constexpr double kBurntOut = 1e-3;
  std::array<double, 3> shared{};
  std::array<double, 3> givenBack{};
  double whole = 0;
  double about = 0;
  for (size_t i = 0; i < views_.size(); ++i) {
    const double facing = views_[i].Facing(way);
    // One where the frame looks, less than a half 60 degrees from there, and nothing behind it.
    const double near = (1 + facing) / 2;
    const double nearby = near * near * near;
    about += nearby;
    for (size_t c = 0; c < 3; ++c) givenBack[c] += nearby * gains_[i * 3 + c];
    if (!views_[i].MightSee(facing)) continue;
    const std::optional<Pixel> there = views_[i].Landing(way);
    if (!there) continue;
    const FrameGlance::Block block = Glanced(*glances_[i], views_[i], *there);
    const double weight = views_[i].Middling(*there) * (block.trust * block.trust + kBurntOut);
    const std::array<double, 3> light = Evened(i, block, *there);
    for (size_t c = 0; c < 3; ++c) shared[c] += weight * light[c];
    whole += weight;
  }
  const FrameGlance::Block own = Glanced(*glances_[index], views_[index], at);
  const std::array<double, 3> evened = Evened(index, own, at);
  std::array<float, 3> gain;
  for (size_t c = 0; c < 3; ++c) {
    const double light = whole > 0 ? shared[c] / whole : evened[c];
    gain[c] = static_cast<float>(light - own.light[c] - kGivenBack * givenBack[c] / about);
  }
  return gain;
}

}  // namespace sphanorama
