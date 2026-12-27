#include "support/scene.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <memory>
#include <numbers>
#include <random>
#include <span>
#include <utility>
#include <vector>

#include "utilities/quaternion.h"

namespace sphanorama::test {
namespace {

constexpr double kDegPerRad = 180.0 / std::numbers::pi;
// The mean light an automatic exposure aims for: a level of 118.
constexpr double kMeteredLight = 0.18;

// Uniform in [0, 1). Over the engine's raw draws: the standard's distributions differ between
// libraries, and a scene has to be the same picture everywhere.
class Draws {
 public:
  explicit Draws(uint32_t seed) : engine_(seed) {}
  double Next() { return static_cast<double>(engine_()) / 4294967296.0; }

 private:
  std::mt19937 engine_;
};

// A grey picture, its pixel centres at a half, read between them; its edge goes on for ever.
struct Picture {
  int width = 0;
  int height = 0;
  std::vector<float> luma;

  double At(double x, double y) const {
    x = std::clamp(x - 0.5, 0.0, width - 1.0);
    y = std::clamp(y - 0.5, 0.0, height - 1.0);
    const int left = static_cast<int>(x);
    const int top = static_cast<int>(y);
    const int right = std::min(left + 1, width - 1);
    const double fx = x - left;
    const double fy = y - top;
    const float* upper = luma.data() + static_cast<size_t>(top) * width;
    const float* lower = luma.data() + static_cast<size_t>(std::min(top + 1, height - 1)) * width;
    return (upper[left] * (1 - fx) + upper[right] * fx) * (1 - fy) +
           (lower[left] * (1 - fx) + lower[right] * fx) * fy;
  }
};

Picture Plain(int width, int height, double luma) {
  return {width, height,
          std::vector<float>(static_cast<size_t>(width) * height, static_cast<float>(luma))};
}

// What a cluttered picture is made of: `count` overlapping slabs and discs, from `smallest` to
// `largest` pixels across, many small ones for each large one as in a photograph.
struct Clutter {
  int count = 0;
  double smallest = 0;
  double largest = 0;
  double darkest = 20;
  double brightest = 235;
};

Picture Cluttered(int width, int height, uint32_t seed, const Clutter& clutter) {
  Picture picture = Plain(width, height, (clutter.darkest + clutter.brightest) / 2);
  Draws draws(seed);
  const double many = 1 / (clutter.smallest * clutter.smallest);
  const double few = 1 / (clutter.largest * clutter.largest);
  for (int i = 0; i < clutter.count; ++i) {
    const double size = 1 / std::sqrt(few + (many - few) * draws.Next());
    const double cx = draws.Next() * width;
    const double cy = draws.Next() * height;
    const double aspect = 0.4 + 1.6 * draws.Next();
    const auto luma =
        static_cast<float>(clutter.darkest + (clutter.brightest - clutter.darkest) * draws.Next());
    const bool disc = draws.Next() < 0.4;
    const double turn = draws.Next() * std::numbers::pi;
    const double c = std::cos(turn), s = std::sin(turn);
    const double halfWidth = size * aspect / 2, halfHeight = size / aspect / 2;
    const double reach = std::hypot(halfWidth, halfHeight) + 1;
    const int x0 = std::max(0, static_cast<int>(cx - reach));
    const int x1 = std::min(width - 1, static_cast<int>(cx + reach));
    const int y1 = std::min(height - 1, static_cast<int>(cy + reach));
    for (int y = std::max(0, static_cast<int>(cy - reach)); y <= y1; ++y) {
      float* row = picture.luma.data() + static_cast<size_t>(y) * width;
      for (int x = x0; x <= x1; ++x) {
        const double u = (c * (x - cx) + s * (y - cy)) / halfWidth;
        const double v = (c * (y - cy) - s * (x - cx)) / halfHeight;
        if (disc ? u * u + v * v < 1 : u * u < 1 && v * v < 1) row[x] = luma;
      }
    }
  }
  return picture;
}

void Hang(Picture& wall, const Picture& picture, int left, int top) {
  for (int y = std::max(0, -top); y < picture.height && y + top < wall.height; ++y) {
    for (int x = std::max(0, -left); x < picture.width && x + left < wall.width; ++x) {
      wall.luma[static_cast<size_t>(y + top) * wall.width + x + left] =
          picture.luma[static_cast<size_t>(y) * picture.width + x];
    }
  }
}

// A box, a picture to a face, each seen upright from inside.
struct Room {
  double halfWidth = 0, halfHeight = 0, halfDepth = 0;  // along x, y and z, in metres
  double texelsPerMetre = 0;
  Picture ahead{}, behind{}, left{}, right{}, floor{}, ceiling{};  // ahead is -z, right +x

  double operator()(const Vec3& from, const Vec3& along) const {
    double nearest = std::numeric_limits<double>::infinity();
    const Picture* face = &ahead;
    double u = 0, v = 0;
    const double down = halfHeight - from.y;
    if (along.z != 0) {
      nearest = ((along.z < 0 ? -halfDepth : halfDepth) - from.z) / along.z;
      face = along.z < 0 ? &ahead : &behind;
      const double x = from.x + nearest * along.x;
      u = along.z < 0 ? halfWidth + x : halfWidth - x;
      v = down - nearest * along.y;
    }
    if (along.x != 0) {
      const double t = ((along.x < 0 ? -halfWidth : halfWidth) - from.x) / along.x;
      if (t < nearest) {
        nearest = t;
        face = along.x < 0 ? &left : &right;
        const double z = from.z + t * along.z;
        u = along.x < 0 ? halfDepth - z : halfDepth + z;
        v = down - t * along.y;
      }
    }
    if (along.y != 0) {
      const double t = ((along.y < 0 ? -halfHeight : halfHeight) - from.y) / along.y;
      if (t < nearest) {
        nearest = t;
        face = along.y < 0 ? &floor : &ceiling;
        u = halfWidth + from.x + t * along.x;
        v = halfDepth + from.z + t * along.z;
      }
    }
    return face->At(u * texelsPerMetre, v * texelsPerMetre);
  }
};

Scene Inside(Room room) {
  auto shared = std::make_shared<const Room>(std::move(room));
  return [shared](const Vec3& from, const Vec3& along) { return (*shared)(from, along); };
}

// Standard Gaussian draws for the sensor's noise, by Box-Muller for the reason `Draws` gives.
const std::vector<float>& GaussianDraws() {
  static const std::vector<float> table = [] {
    Draws draws(20);
    std::vector<float> made(1 << 16);
    for (float& value : made) {
      const double radius = std::sqrt(-2 * std::log(1 - draws.Next()));
      value = static_cast<float>(radius * std::cos(2 * std::numbers::pi * draws.Next()));
    }
    return made;
  }();
  return table;
}

void Smear(std::vector<float>& luma, int32_t width, int32_t smearPx) {
  std::vector<float> row(static_cast<size_t>(width));
  for (size_t start = 0; start < luma.size(); start += row.size()) {
    for (int32_t x = 0; x < width; ++x) {
      float sum = 0;
      for (int32_t i = 0; i < smearPx; ++i) {
        sum += luma[start + static_cast<size_t>(std::clamp(x + i - smearPx / 2, 0, width - 1))];
      }
      row[static_cast<size_t>(x)] = sum / static_cast<float>(smearPx);
    }
    std::copy(row.begin(), row.end(), luma.begin() + static_cast<std::ptrdiff_t>(start));
  }
}

// The levels that a phone stores of each colour, for the scene's own.
std::array<std::vector<float>, 3> Developed(const std::vector<float>& luma, const Intrinsics& lens,
                                            const Automatic& camera) {
  if (!camera.on) return {luma, luma, luma};
  // The mean light of each part of the photo, eight by eight of them.
  constexpr int32_t kParts = 8;
  Picture parts = Plain(kParts, kParts, 0);
  const double area = static_cast<double>(luma.size()) / (kParts * kParts);
  double mean = 0;
  for (int32_t y = 0; y < lens.height; ++y) {
    for (int32_t x = 0; x < lens.width; ++x) {
      const double light = std::min(LightOf(luma[static_cast<size_t>(y) * lens.width + x]), 4.0);
      const int32_t part = y * kParts / lens.height * kParts + x * kParts / lens.width;
      parts.luma[static_cast<size_t>(part)] += static_cast<float>(light / area);
      mean += light / static_cast<double>(luma.size());
    }
  }
  const double corner = lens.cx * lens.cx + lens.cy * lens.cy;
  const double gain[] = {camera.gain.x, camera.gain.y, camera.gain.z};
  std::array<std::vector<float>, 3> stored{luma, luma, luma};
  for (int32_t y = 0; y < lens.height; ++y) {
    const double down = y + 0.5 - lens.cy;
    for (int32_t x = 0; x < lens.width; ++x) {
      const double across = x + 0.5 - lens.cx;
      const size_t at = static_cast<size_t>(y) * lens.width + x;
      const double about =
          parts.At((x + 0.5) * kParts / lens.width, (y + 0.5) * kParts / lens.height);
      const double light = LightOf(luma[at]) * kMeteredLight / mean *
                           std::pow(mean / about, camera.liftsShadows) *
                           (1 - camera.lostInCorners * (across * across + down * down) / corner);
      for (size_t c = 0; c < 3; ++c) {
        const double share = LevelOf(std::min(light * gain[c], 1.0)) / 255;
        const double turn = 2 * std::numbers::pi;
        stored[c][at] =
            static_cast<float>(255 * (share - camera.contrast * std::sin(turn * share) / turn));
      }
    }
  }
  return stored;
}

Room Office() {
  Room room{.halfWidth = 4, .halfHeight = 1.35, .halfDepth = 3, .texelsPerMetre = 170};
  const auto texels = [&](double metres) { return static_cast<int>(metres * room.texelsPerMetre); };
  room.ahead = Plain(texels(8), texels(2.7), 190);
  room.behind = Plain(texels(8), texels(2.7), 188);
  room.left = Plain(texels(6), texels(2.7), 180);
  room.right = Plain(texels(6), texels(2.7), 182);
  room.floor = Cluttered(texels(8), texels(6), 77, {30000, 2, 30, 90, 112});
  room.ceiling = Plain(texels(8), texels(6), 225);
  uint32_t seed = 100;
  const auto hang = [&](Picture& wall, double left, double top, double width, double height) {
    const Picture thing = Cluttered(texels(width), texels(height), ++seed,
                                    {static_cast<int>(width * height * 900), 3, 60});
    Hang(wall, thing, texels(left), texels(top));
  };
  for (Picture* wall : {&room.ahead, &room.behind}) {
    for (const double left : {1.0, 3.4, 5.8}) hang(*wall, left, 0.6, 1.2, 1.3);
  }
  for (Picture* wall : {&room.left, &room.right}) {
    hang(*wall, 0.8, 0.7, 0.9, 2.0);
    hang(*wall, 3.6, 0.9, 1.0, 1.8);
  }
  for (const double left : {1.6, 5.2}) {
    for (const double top : {1.4, 4.0}) hang(room.ceiling, left, top, 1.2, 0.6);
  }
  return room;
}

Room Furnished() {
  Room room{.halfWidth = 2.5, .halfHeight = 1.3, .halfDepth = 2, .texelsPerMetre = 200};
  uint32_t seed = 11;
  const auto covered = [&](double width, double height) {
    return Cluttered(static_cast<int>(width * room.texelsPerMetre),
                     static_cast<int>(height * room.texelsPerMetre), seed++,
                     {static_cast<int>(width * height * 600), 3, 250});
  };
  room.ahead = covered(5, 2.6);
  room.behind = covered(5, 2.6);
  room.left = covered(4, 2.6);
  room.right = covered(4, 2.6);
  room.floor = covered(5, 4);
  room.ceiling = covered(5, 4);
  return room;
}

// Two rows of cupboards with a strip of plain wall between them, seen from the front.
Picture Cupboards(double metres, double apart, double texelsPerMetre) {
  constexpr double kHigh = 2.6;
  Picture row = Plain(static_cast<int>(metres * texelsPerMetre),
                      static_cast<int>(kHigh * texelsPerMetre), 215);
  for (int y = 0; y < row.height; ++y) {
    const double up = kHigh - (y + 0.5) / texelsPerMetre;
    for (int x = 0; x < row.width; ++x) {
      const double in = std::fmod((x + 0.5) / texelsPerMetre, apart);
      const double fromHandlesEnd = up >= 1.4 ? up - 1.5 : 0.75 - up;
      double level = 215;
      if (in > 0.06 && in < 0.075) level = 190;
      if (std::abs(in - apart + 0.07) < 0.012 && fromHandlesEnd > 0 && fromHandlesEnd < 0.14)
        level = 40;
      if (in < 0.012 || std::abs(up - 0.9) < 0.02 || std::abs(up - 1.4) < 0.015) level = 70;
      if (up < 0.1) level = 60;
      if (up > 0.9 && up < 1.4) level = 170 + 20 * std::sin(3 * (x + 0.5) / texelsPerMetre);
      row.luma[static_cast<size_t>(y) * static_cast<size_t>(row.width) + static_cast<size_t>(x)] =
          static_cast<float>(level);
    }
  }
  return row;
}

}  // namespace

Scene SparseOffice() {
  return Inside(Office());
}

Scene TiledOffice(double apart) {
  Room room = Office();
  const double step = apart * room.texelsPerMetre;
  const double joint = 0.01 * room.texelsPerMetre;
  for (Picture* side :
       {&room.ahead, &room.behind, &room.left, &room.right, &room.floor, &room.ceiling}) {
    for (int y = 0; y < side->height; ++y) {
      for (int x = 0; x < side->width; ++x) {
        if (std::fmod(x, step) >= joint && std::fmod(y, step) >= joint) continue;
        side->luma[static_cast<size_t>(y) * static_cast<size_t>(side->width) +
                   static_cast<size_t>(x)] *= 0.6F;
      }
    }
  }
  return Inside(std::move(room));
}

Scene FurnishedRoom() {
  return Inside(Furnished());
}

Scene Kitchen(double apart) {
  Room room = Furnished();
  room.ahead = Cupboards(5, apart, room.texelsPerMetre);
  room.right = Cupboards(4, apart, room.texelsPerMetre);
  return Inside(std::move(room));
}

Scene HallWithTwoPictures(bool same) {
  // Every direction rather than every wall: `x` runs once round the horizon, `y` from zenith to
  // nadir, so nothing in it is near enough to shift.
  constexpr double kTexelsPerDeg = 10;
  const auto texels = [](double degrees) { return static_cast<int>(degrees * kTexelsPerDeg); };
  Picture hall = Cluttered(texels(360), texels(180), 21, {60000, 3, 350});
  Hang(hall, Plain(texels(88), texels(64), 185), texels(180 - 62), texels(90 - 32));
  const Clutter clutter{700, 3, 45};
  const Picture first = Cluttered(texels(12), texels(16), 3, clutter);
  const Picture second = Cluttered(texels(12), texels(16), 4, clutter);
  const auto hang = [&](const Picture& picture, double azimuth) {
    Hang(hall, picture, texels(180 + azimuth) - picture.width / 2, texels(90) - picture.height / 2);
  };
  hang(first, 0);
  hang(same ? first : second, -36);
  auto shared = std::make_shared<const Picture>(std::move(hall));
  return [shared](const Vec3&, const Vec3& along) {
    const double azimuth = std::atan2(along.x, -along.z) * kDegPerRad;
    const double elevation = std::atan2(along.y, std::hypot(along.x, along.z)) * kDegPerRad;
    return shared->At((180 + azimuth) * kTexelsPerDeg, (90 - elevation) * kTexelsPerDeg);
  };
}

Scene FineStripes() {
  return [](const Vec3&, const Vec3& along) {
    const double azimuth = std::atan2(along.x, -along.z) * kDegPerRad;
    const double stripe = azimuth / 0.16;
    return kFineStripesMean + (stripe - std::floor(stripe) < 0.5 ? 100 : -100);
  };
}

Scene Daylit(Scene room) {
  return [room = std::move(room)](const Vec3& from, const Vec3& along) {
    const double azimuth = std::atan2(along.x, -along.z) * kDegPerRad;
    const double elevation = std::atan2(along.y, std::hypot(along.x, along.z)) * kDegPerRad;
    const double aside = azimuth - 40, above = elevation - 5;
    const double off = (aside * aside + above * above) / (2 * 60 * 60);
    double light = 0.06 + 1.6 * std::exp(-off);
    if (std::abs(aside) < 16 && std::abs(above) < 12) light *= 6;
    return LevelOf(LightOf(room(from, along)) * light);
  };
}

Scene WithPosts(Scene room) {
  constexpr int kPosts = 8;
  constexpr double kAway = 1.2, kRadius = 0.06, kTop = 0.5, kDark = 35;
  return [room = std::move(room)](const Vec3& from, const Vec3& along) {
    const double level = along.x * along.x + along.z * along.z;
    for (int post = 0; post < kPosts; ++post) {
      const double azimuth = (360.0 / kPosts * post + 20) / kDegPerRad;
      const double x = from.x - kAway * std::sin(azimuth);
      const double z = from.z + kAway * std::cos(azimuth);
      // Where the way meets the post's round wall, if it does.
      const double half = x * along.x + z * along.z;
      const double inside = half * half - level * (x * x + z * z - kRadius * kRadius);
      if (inside <= 0) continue;
      const double far = (-half - std::sqrt(inside)) / level;
      if (far > 0 && from.y + far * along.y < kTop) return kDark;
    }
    return room(from, along);
  };
}

double LightOf(double level) {
  const double share = level / 255;
  return share <= 0.04045 ? share / 12.92 : std::pow((share + 0.055) / 1.055, 2.4);
}

double LevelOf(double light) {
  return 255 * (light <= 0.0031308 ? light * 12.92 : 1.055 * std::pow(light, 1 / 2.4) - 0.055);
}

Result<FrameRef> Photograph(IFrameStoreAccess& store, const Scene& scene, const Intrinsics& lens,
                            const Shot& shot) {
  const Vec3 right = Rotate(shot.orientation, Vec3{1, 0, 0});
  const Vec3 up = Rotate(shot.orientation, Vec3{0, 1, 0});
  const Vec3 back = Rotate(shot.orientation, Vec3{0, 0, 1});
  std::vector<float> luma;
  luma.reserve(static_cast<size_t>(lens.width) * static_cast<size_t>(lens.height));
  for (int32_t y = 0; y < lens.height; ++y) {
    const double rise = (lens.cy - (y + 0.5)) / lens.fy;
    for (int32_t x = 0; x < lens.width; ++x) {
      const double run = (x + 0.5 - lens.cx) / lens.fx;
      luma.push_back(
          static_cast<float>(scene(shot.position, Vec3{run * right.x + rise * up.x - back.x,
                                                       run * right.y + rise * up.y - back.y,
                                                       run * right.z + rise * up.z - back.z})));
    }
  }
  if (shot.smearPx > 1) Smear(luma, lens.width, shot.smearPx);
  const std::array<std::vector<float>, 3> stored = Developed(luma, lens, shot.camera);

  Result<FrameRef> frame = store.Allocate(lens.width, lens.height, PixelFormat::RGBA8);
  if (!frame.ok()) return frame;
  const Result<std::span<uint8_t>> pinned = store.Pin(frame.value);
  if (!pinned.ok()) return pinned.status;
  const std::vector<float>& gaussian = GaussianDraws();
  uint32_t draw = shot.seed * 2654435761u;
  for (int32_t y = 0; y < lens.height; ++y) {
    uint8_t* out = pinned.value.data() + static_cast<size_t>(y) * frame.value.stride;
    for (int32_t x = 0; x < lens.width; ++x, out += 4) {
      draw = draw * 1664525u + 1013904223u;
      const double noise = gaussian[draw >> 16] * shot.noise;
      for (size_t c = 0; c < 3; ++c) {
        const double level =
            stored[c][static_cast<size_t>(y) * lens.width + x] * shot.exposure + noise;
        out[c] = static_cast<uint8_t>(std::clamp(std::lround(level), 0L, 255L));
      }
      out[3] = 255;
    }
  }
  if (Status released = store.Release(frame.value); !released.ok()) return released;
  return frame;
}

}  // namespace sphanorama::test
