#include "support/synthetic_dataset.h"

#include <opencv2/core.hpp>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace sphanorama {
namespace {

namespace fs = std::filesystem;

constexpr const char* kComponent = "SyntheticDataset";
constexpr const char* kRotationConvention =
    "device -> world, unit quaternion, matching sphanorama::Quat";

template <typename T>
Result<T> Refuse(std::string why) {
  return Err<T>(StatusCode::InvalidArgument, kComponent, std::move(why));
}

// One frame file, `width` x `height`, read as strictly as the generator writes it: a stale or cut
// short file is still a picture, and a measurement against one is a number.
Result<FrameRef> ReadFrame(IFrameStoreAccess& store, const fs::path& path, int32_t width,
                           int32_t height) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return Err<FrameRef>(StatusCode::NotFound, kComponent, "cannot open " + path.string());
  const std::string name = path.filename().string();
  std::string magic;
  int64_t across = 0, down = 0, brightest = 0;
  in >> magic >> across >> down >> brightest;
  in.get();   // the one byte of white space the pixels start after
  if (!in || magic != "P6" || brightest != 255) return Refuse<FrameRef>(name + " is not 8-bit P6");
  if (across != width || down != height) {
    return Refuse<FrameRef>(name + " is " + std::to_string(across) + "x" + std::to_string(down) +
                            " and should be " + std::to_string(width) + "x" +
                            std::to_string(height));
  }
  std::vector<uint8_t> rgb(static_cast<size_t>(width) * static_cast<size_t>(height) * 3);
  in.read(reinterpret_cast<char*>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
  if (in.gcount() != static_cast<std::streamsize>(rgb.size()) ||
      in.peek() != std::ifstream::traits_type::eof()) {
    return Refuse<FrameRef>(name + " does not hold the pixels its header promises");
  }

  Result<FrameRef> frame = store.Allocate(width, height, PixelFormat::RGBA8);
  if (!frame.ok()) return frame;
  const Result<std::span<uint8_t>> pinned = store.Pin(frame.value);
  if (!pinned.ok()) return pinned.status;
  const uint8_t* from = rgb.data();
  for (int32_t y = 0; y < height; ++y) {
    uint8_t* to = pinned.value.data() + static_cast<size_t>(y) * frame.value.stride;
    for (int32_t x = 0; x < width; ++x, from += 3, to += 4) {
      to[0] = from[0];
      to[1] = from[1];
      to[2] = from[2];
      to[3] = 255;
    }
  }
  if (Status released = store.Release(frame.value); !released.ok()) return released;
  return frame;
}

// `node[name]`, or NaN with the name noted in `missing`. Asked for by name each time because OpenCV
// answers 0 for a field that is not there, and a lens or a rotation of zeros is one that scores.
double Number(const cv::FileNode& node, const char* name, std::string* missing) {
  const cv::FileNode field = node.isMap() ? node[name] : cv::FileNode();
  const double value = field.isReal() || field.isInt() ? static_cast<double>(field)
                                                       : std::numeric_limits<double>::quiet_NaN();
  if (!std::isfinite(value) && missing->empty()) *missing = name;
  return value;
}

Result<SyntheticDataset> Load(IFrameStoreAccess& store, const fs::path& directory) {
  const cv::FileStorage file((directory / "truth.json").string(),
                             cv::FileStorage::READ | cv::FileStorage::FORMAT_JSON);

  // The one mistake nothing downstream could notice: read the other way round, every rotation
  // scores as wrong by its own inverse.
  const cv::FileNode convention = file["convention"];
  const cv::FileNode spelled = convention.isMap() ? convention["rotation"] : cv::FileNode();
  if (!spelled.isString() || static_cast<std::string>(spelled) != kRotationConvention) {
    return Refuse<SyntheticDataset>(std::string("convention.rotation is not \"") +
                                    kRotationConvention + "\"");
  }

  SyntheticDataset dataset;
  Intrinsics& lens = dataset.lens;
  const cv::FileNode intrinsics = file["intrinsics"];
  std::string missing;
  lens.fx = Number(intrinsics, "fx", &missing);
  lens.fy = Number(intrinsics, "fy", &missing);
  lens.cx = Number(intrinsics, "cx", &missing);
  lens.cy = Number(intrinsics, "cy", &missing);
  lens.k1 = Number(intrinsics, "k1", &missing);
  lens.k2 = Number(intrinsics, "k2", &missing);
  lens.k3 = Number(intrinsics, "k3", &missing);
  lens.p1 = Number(intrinsics, "p1", &missing);
  lens.p2 = Number(intrinsics, "p2", &missing);
  const double width = Number(intrinsics, "width", &missing);
  const double height = Number(intrinsics, "height", &missing);
  if (!missing.empty()) return Refuse<SyntheticDataset>("no number for intrinsics." + missing);
  if (!(width >= 1 && height >= 1)) return Refuse<SyntheticDataset>("a lens with no pixels");
  lens.width = static_cast<int32_t>(width);
  lens.height = static_cast<int32_t>(height);

  const cv::FileNode frames = file["frames"];
  if (!frames.isSeq() || frames.size() == 0) return Refuse<SyntheticDataset>("no frames");
  for (const cv::FileNode& entry : frames) {
    const cv::FileNode name = entry.isMap() ? entry["file"] : cv::FileNode();
    if (!name.isString()) return Refuse<SyntheticDataset>("a frame with no file");
    const std::string named = static_cast<std::string>(name);
    const cv::FileNode rotation = entry["rotation"];
    SyntheticFrame frame;
    Quat& turn = frame.trueRotation;
    turn.w = Number(rotation, "w", &missing);
    turn.x = Number(rotation, "x", &missing);
    turn.y = Number(rotation, "y", &missing);
    turn.z = Number(rotation, "z", &missing);
    if (!missing.empty()) return Refuse<SyntheticDataset>(named + ": no number for " + missing);
    const double norm = std::sqrt(turn.w * turn.w + turn.x * turn.x + turn.y * turn.y +
                                  turn.z * turn.z);
    if (std::abs(norm - 1.0) > 1e-6) {
      return Refuse<SyntheticDataset>(named + ": a rotation of norm " + std::to_string(norm));
    }
    const Result<FrameRef> read = ReadFrame(store, directory / named, lens.width, lens.height);
    if (!read.ok()) return read.status;
    frame.frame = read.value;
    dataset.frames.push_back(frame);
  }
  return Ok(std::move(dataset));
}

}  // namespace

Result<SyntheticDataset> LoadSyntheticDataset(IFrameStoreAccess& store,
                                              const std::string& directory) {
  if (!std::ifstream(fs::path(directory) / "truth.json")) {
    return Err<SyntheticDataset>(StatusCode::NotFound, kComponent, "no truth.json in " + directory);
  }
  // OpenCV reports a file it cannot parse by throwing (ADR 0052).
  try {
    return Load(store, directory);
  } catch (const cv::Exception& thrown) {
    return Refuse<SyntheticDataset>(std::string("truth.json is not readable: ") + thrown.what());
  }
}

Result<FrameRef> LoadSyntheticReference(IFrameStoreAccess& store, const std::string& directory,
                                        int32_t width, int32_t height) {
  return ReadFrame(store, fs::path(directory) / "reference.ppm", width, height);
}

}  // namespace sphanorama
