#include "engines/composition_engine/exposures.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <numbers>
#include <numeric>
#include <optional>
#include <utility>
#include <vector>

#include "engines/composition_engine/tone.h"
#include "utilities/equirect.h"

namespace sphanorama {
namespace {

// Blocks along the longer edge of a frame. One is then two degrees across on a phone: wider than what
// parallax shifts, so that two frames that disagree by a degree still see the same light in it.
constexpr int32_t kBlocks = 32;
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
// says. Little, so that a ring of frames closes on what they show, and enough that an overlap which says
// next to nothing moves nothing.
constexpr double kHold = 1e-3;
// And how much its three colours are held to one gain. Of something red its blue is black and says nothing,
// and must not be left behind.
constexpr double kHoldTint = 3e-2;
// And how much the falloff is held to none. Near things shift outwards in both of two frames as the phone
// swings, which looks like a lens that loses light: it takes a ring of frames to tell the two apart.
constexpr double kHoldFalloff = 0.05;

// How far apart two frames may show one place, 1 being from black to white, and still be taken to show the
// same thing. From there on they count for each other less, and from the second on not at all: the light of
// something near, which only one of them has there, is no light of the wall behind it. As it is seen and not
// as a logarithm, since a phone lifts the shadows of one photo to twice those of the next, which is little
// to see and would be a border.
constexpr double kOneThing = 0.12;
constexpr double kTwoThings = 0.25;

// How much of the gains is given back. A camera exposes each part of a room so that it can be seen, and
// one exposure for all of it burns out the side with the window and leaves the other black. As a mean over
// a quarter of the sphere it draws no border.
constexpr double kGivenBack = 0.7;
// Of the frames that look nearly the same way, the middle one says how a part of the room was exposed. One
// that was dark by itself is then brought up to the others, and they are not brought down to it.
constexpr size_t kAlike = 5;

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

// How far the light of a block says anything, a colour at a time: nothing up to a level of 5, which is
// noise, and all of it from 40 on.
double Says(double light) {
  return std::clamp((light + 5.7) / 1.9, 0.0, 1.0);
}

// As what a logarithm of light is seen, from 0 at black to 1 at white.
double SeenAs(double light) {
  return std::max(1.055 * std::exp(light / 2.4) - 0.055, 0.0);
}

float LogLightOf(double level) {
  return static_cast<float>(std::log(LightOf(level) + kBlack));
}

// Two frames looking the same way.
struct Compared {
  size_t a, b;
  std::array<double, 3> weight;  // of each colour, in steradians, less where either says little
  std::array<double, 3> apart;   // how much more light `a` has, as a logarithm
  double outward;                // how much further out in its frame it lies in `a`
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
          const FrameGlance::Block& one = seen[a].block;
          const FrameGlance::Block& other = seen[b].block;
          // By the fourth power, since a block of which a tenth is burnt out is mostly a window.
          const double trust = std::pow(static_cast<double>(one.trust) * other.trust, 4);
          Compared pair{seen[a].index, seen[b].index, {}, {}, 0};
          double most = 0;
          for (size_t c = 0; c < 3; ++c) {
            pair.weight[c] = share * trust * Says(one.light[c]) * Says(other.light[c]);
            pair.apart[c] = static_cast<double>(one.light[c]) - other.light[c];
            most = std::max(most, pair.weight[c]);
          }
          if (most <= 1e-3 * share) continue;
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
  for (size_t i = 0; i + 3 < now.size(); i += 3) {
    const double grey = (now[i] + now[i + 1] + now[i + 2]) / 3;
    for (size_t c = 0; c < 3; ++c) pull[i + c] = kHold * grey + kHoldTint * (now[i + c] - grey);
  }
  pull.back() = kHoldFalloff * now.back();
  for (size_t i = 0; i < pairs.size(); ++i) {
    const Compared& pair = pairs[i];
    for (size_t c = 0; c < 3; ++c) {
      const double force = pair.weight[c] * trusted[i] * Apart(pair, now, c, known);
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

double MiddleOf(std::vector<double>& values) {
  std::ranges::sort(values);
  const size_t half = values.size() / 2;
  return values.size() % 2 == 1 ? values[half] : (values[half - 1] + values[half]) / 2;
}

// The middle gain of the frames that look most nearly the way each frame does, itself among them.
std::vector<double> MiddleAbout(std::span<const FrameView> views,
                                const std::vector<double>& gains) {
  std::vector<double> made(gains.size());
  std::vector<size_t> nearest(views.size());
  std::vector<double> alike;
  for (size_t i = 0; i < views.size(); ++i) {
    std::iota(nearest.begin(), nearest.end(), size_t{0});
    const size_t count = std::min(kAlike, nearest.size());
    std::ranges::partial_sort(nearest, nearest.begin() + static_cast<std::ptrdiff_t>(count),
                              std::greater{},
                              [&](size_t j) { return views[i].Facing(views[j].Ahead()); });
    for (size_t c = 0; c < 3; ++c) {
      alike.clear();
      for (size_t k = 0; k < count; ++k) alike.push_back(gains[nearest[k] * 3 + c]);
      made[i * 3 + c] = MiddleOf(alike);
    }
  }
  return made;
}

// The most light that any frame holds without being burnt out, at the exposure that it is painted with. A
// five hundredth of the sphere may have more, or one lamp would dim all of the rest. And the rim of what is
// burnt out hardly counts, since it is always just short of white and there is nothing to see in it.
double Brightest(std::span<const FrameView> views, std::span<const FrameGlance* const> glances,
                 const FrameExposures& exposures) {
  constexpr double kMayHaveMore = 0.001;
  // What is just short of white cannot be told from it.
  constexpr double kRoomToSee = 1.15;
  const SharedLight shared(views, glances, exposures);
  const EquirectGrid grid{kAsked, kAsked / 2};
  std::vector<std::pair<double, double>> lights;  // and how much of the sphere has each
  double sphere = 0;
  for (int32_t y = 0; y < kAsked / 2; ++y) {
    for (int32_t x = 0; x < kAsked; ++x) {
      const Vec3 way = grid.At(x, y);
      const double area = std::hypot(way.x, way.z);
      sphere += area;
      const std::array<double, 3> givenBack = shared.GivenBack(way);
      // Of all the frames that see it the one that has most, or a lamp would count for each of them.
      std::pair<double, double> most{0.0, 0.0};
      for (size_t i = 0; i < views.size(); ++i) {
        if (!views[i].MightSee(views[i].Facing(way))) continue;
        const std::optional<Pixel> at = views[i].Landing(way);
        if (!at) continue;
        FrameGlance::Block block = Glanced(*glances[i], views[i], *at);
        std::ranges::copy(block.brightest, block.light);
        const std::array<double, 3> light = shared.Evened(i, block, *at);
        const double counts = area * std::pow(block.trust, 4);
        for (size_t c = 0; c < 3; ++c) most = std::max(most, {light[c] - givenBack[c], counts});
      }
      lights.push_back(most);
    }
  }
  std::ranges::sort(lights, std::greater{});
  double more = 0;
  for (const auto& [light, area] : lights) {
    more += area;
    if (more > kMayHaveMore * sphere) return kRoomToSee * std::max(light, 0.0);
  }
  return 0.0;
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
    // Of a block of a phone's photo half the rows say as much as all of them.
    const int32_t step = bottom - top < 8 ? 1 : 2;
    for (int32_t column = 0; column < glance.columns; ++column) {
      const int32_t left = column * frame.width / glance.columns;
      const int32_t right = (column + 1) * frame.width / glance.columns;
      std::array<uint32_t, 4> sums{};
      uint32_t brightest = 0;  // how bright, and then its three colours
      uint32_t read = 0;
      for (int32_t y = top; y < bottom; y += step) {
        const uint8_t* pixel = pixels.Row(y) + static_cast<size_t>(left) * 4;
        for (int32_t x = left; x < right; ++x, pixel += 4) {
          for (size_t c = 0; c < 3; ++c) sums[c] += pixel[c];
          const uint32_t most = std::max(pixel[0], std::max(pixel[1], pixel[2]));
          // Without a branch, which would cost more than the rest of this.
          const uint32_t held = most < kBurntOut ? 1U : 0U;
          sums[3] += held;
          const uint32_t colours = static_cast<uint32_t>(pixel[0]) << 16 |
                                   static_cast<uint32_t>(pixel[1]) << 8 | pixel[2];
          brightest = std::max(brightest, (most << 24 | colours) * held);
        }
        read += static_cast<uint32_t>(right - left);
      }
      for (const uint32_t sum : sums) {
        means.push_back(static_cast<float>(sum) / static_cast<float>(read));
      }
      FrameGlance::Block& block = glance.blocks.emplace_back();
      for (size_t c = 0; c < 3; ++c) {
        block.brightest[c] = LogLightOf(brightest >> (16 - 8 * c) & 0xFFU);
      }
    }
  }
  Soften(means, 4, glance.columns, glance.rows);
  for (size_t i = 0; i < glance.blocks.size(); ++i) {
    for (size_t c = 0; c < 3; ++c) {
      glance.blocks[i].light[c] = LogLightOf(means[i * 4 + c]);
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
  // Not a mean, which would be less than what is there: that of the block it lies in.
  const FrameGlance::Block& nearest = *corners[(along < 0.5F ? 0 : 1) + (down < 0.5F ? 0 : 2)];
  std::ranges::copy(nearest.brightest, made.brightest);
  return made;
}

FrameExposures EvenedOut(std::span<const FrameView> views,
                         std::span<const FrameGlance* const> glances) {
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
      double said = 0;
      for (size_t c = 0; c < 3; ++c) {
        const double apart = Apart(pairs[i], now, c, true);
        square += pairs[i].weight[c] * apart * apart;
        said += pairs[i].weight[c];
      }
      square /= said;
      const double near = 1 / (1 + square / (kPlausible * kPlausible));
      trusted[i] = round < kSamePull ? std::sqrt(near) : near;
    }
    Settle(pairs, trusted, now);
  }
  FrameExposures made;
  made.falloff = now.back();
  now.pop_back();
  made.gains = std::move(now);
  // The pairs say only how the frames differ. As most of them were exposed is how the picture is.
  std::vector<double> all;
  for (size_t c = 0; c < 3 && !views.empty(); ++c) {
    all.clear();
    for (size_t i = c; i < made.gains.size(); i += 3) all.push_back(made.gains[i]);
    const double middle = MiddleOf(all);
    for (size_t i = c; i < made.gains.size(); i += 3) made.gains[i] -= middle;
  }
  made.givenBack = MiddleAbout(views, made.gains);
  for (double& gain : made.givenBack) gain *= kGivenBack;
  made.brightest = Brightest(views, glances, made);
  return made;
}

std::array<double, 3> SharedLight::Evened(size_t index, const FrameGlance::Block& block,
                                          const Pixel& at) const {
  const double back = exposures_.falloff * views_[index].Outward(at);
  std::array<double, 3> light;
  for (size_t c = 0; c < 3; ++c) {
    light[c] = block.light[c] + exposures_.gains[index * 3 + c] + back;
  }
  return light;
}

std::array<double, 3> SharedLight::GivenBack(const Vec3& way) const {
  std::array<double, 3> sum{};
  double whole = 0;
  for (size_t i = 0; i < views_.size(); ++i) {
    // One where the frame looks, less than a half 60 degrees from there, and nothing behind it.
    const double near = (1 + views_[i].Facing(way)) / 2;
    const double nearby = near * near * near;
    whole += nearby;
    for (size_t c = 0; c < 3; ++c) sum[c] += nearby * exposures_.givenBack[i * 3 + c];
  }
  if (whole > 0) {
    for (double& light : sum) light /= whole;
  }
  return sum;
}

SharedLight::Gain SharedLight::GainOf(size_t index, const Vec3& way, const Pixel& at) const {
  const FrameGlance::Block own = Glanced(*glances_[index], views_[index], at);
  const std::array<double, 3> evened = Evened(index, own, at);
  const std::array<double, 3> givenBack = GivenBack(way);
  std::array<double, 3> seen;
  for (size_t c = 0; c < 3; ++c) seen[c] = SeenAs(evened[c] - givenBack[c]);
  std::array<double, 3> shared{};
  double whole = 0;
  // How far no other frame knows better how much light there is, by being less burnt out there. From a
  // twentieth of a frame's own middle on its word is as good as any.
  constexpr double kGoodEnough = 0.05;
  double unknown = 1.0;
  for (size_t i = 0; i < views_.size(); ++i) {
    if (!views_[i].MightSee(views_[i].Facing(way))) continue;
    const std::optional<Pixel> there = views_[i].Landing(way);
    if (!there) continue;
    const FrameGlance::Block block = Glanced(*glances_[i], views_[i], *there);
    const std::array<double, 3> light = Evened(i, block, *there);
    double square = 0;
    double said = 0;
    for (size_t c = 0; c < 3; ++c) {
      double apart = SeenAs(light[c] - givenBack[c]) - seen[c];
      // Where this frame is burnt out it has less than there is, and that is no other thing.
      if (apart > 0) apart *= own.trust;
      // A colour that is black in both says nothing, and one that is black in one of them does.
      const double says = std::max(Says(own.light[c]), Says(block.light[c]));
      square += says * apart * apart;
      said += says;
    }
    if (said > 0) square /= said;
    const double alike =
        std::clamp((kTwoThings - std::sqrt(square)) / (kTwoThings - kOneThing), 0.0, 1.0);
    const double says = views_[i].Middling(*there) * alike;
    const double weight = says * block.trust * block.trust;
    const double better =
        std::max(block.trust - own.trust, 0.0F) / std::max(1.0F - own.trust, 1e-3F);
    unknown *= 1.0 - std::min(says / kGoodEnough, 1.0) * better;
    for (size_t c = 0; c < 3; ++c) shared[c] += weight * light[c];
    whole += weight;
  }
  Gain gain;
  gain.white = static_cast<float>(unknown * std::min(2.0 * (1.0 - own.trust), 1.0));
  for (size_t c = 0; c < 3; ++c) {
    const double light = whole > 0 ? shared[c] / whole : evened[c];
    gain.light[c] = static_cast<float>(light - own.light[c] - givenBack[c]);
  }
  return gain;
}

}  // namespace sphanorama
