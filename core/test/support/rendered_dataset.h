#pragma once
#include <gtest/gtest.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "support/photograph.h"

namespace sphanorama::test {

namespace fs = std::filesystem;

/** Where the generator lives, relative to the committed data directory this build already knows. */
inline std::string RepoRoot() {
  return fs::path(SPHANORAMA_TEST_DATA_DIR).parent_path().parent_path().parent_path().string();
}

/** One argument, safe to hand to `/bin/sh`: a checkout under `/home/o'brien` ends a plain quote. */
inline std::string Quoted(const std::string& raw) {
  std::string out = "'";
  for (const char letter : raw) {
    if (letter == '\'') {
      out += "'\\''";
    } else {
      out += letter;
    }
  }
  return out + "'";
}

/**
 * What a dataset is rendered from. Accuracy is measured in the photograph (ADR 0059): on a
 * checkerboard a match onto the wrong square agrees with as many neighbours as one onto the right
 * square. The checkerboard stays because it is the only world here where a pair is answered and
 * still not accepted (ADR 0056).
 */
enum class World { Photograph, Checkerboard };

/**
 * A ring rendered by `tools/synth_dataset.py`, or the reason there is none.
 *
 * Python rather than C++, since a dataset rendered through the code under test cancels any error
 * the two share (ADR 0050). `--locked`, so that a stale lock file is a refusal and not a test run
 * that rewrites it and measures against dependencies nobody chose (ADR 0048).
 */
class Rendered {
 public:
  /** `referenceWidth`, when given, also writes the panorama as a preview that wide should draw
   * it, for `LoadSyntheticReference` (ADR 0068). */
  Rendered(int frames, int edgeWidth, int edgeHeight, World world,
           std::optional<int> referenceWidth = std::nullopt) {
    if (world == World::Photograph && !fs::exists(fs::path(RepoRoot()) / kPhotograph)) {
      missingInput_ = true;
      why_ = std::string(kPhotograph) + " is not in the tree, so there is no world to measure in";
      return;
    }
    // `mkdtemp` rather than a name of our own: the temporary directory is anybody's to write in.
    std::string pattern = (fs::temp_directory_path() / "sphanorama-accuracy-XXXXXX").string();
    if (::mkdtemp(pattern.data()) == nullptr) {
      why_ = "could not create a temporary directory under " + fs::temp_directory_path().string();
      return;
    }
    // The generator replaces its output directory, so the log sits beside it and not inside.
    private_ = fs::path(pattern);
    path_ = private_ / "dataset";
    const fs::path log = private_ / "renderer.log";
    const std::string command =
        "cd " + Quoted(RepoRoot()) +
        " && uv run --locked --group datasets tools/synth_dataset.py --out " +
        Quoted(path_.string()) + " --frames " + std::to_string(frames) + " --width " +
        std::to_string(edgeWidth) + " --height " + std::to_string(edgeHeight) +
        (world == World::Photograph ? " --panorama " + Quoted(kPhotograph) : "") +
        (referenceWidth ? " --reference-width " + std::to_string(*referenceWidth) : "") + " >" +
        Quoted(log.string()) + " 2>&1";
    const int status = std::system(command.c_str());
    ok_ = status == 0 && fs::exists(path_ / "truth.json");
    if (!ok_) {
      const std::string code = WIFEXITED(status) ? std::to_string(WEXITSTATUS(status))
                                                 : "a signal, raw status " + std::to_string(status);
      why_ = "the renderer exited " + code + ": " + Tail(log);
    }
    std::error_code ignored;
    fs::remove(log, ignored);
  }
  ~Rendered() {
    if (private_.empty()) return;
    std::error_code ignored;
    fs::remove_all(private_, ignored);
  }
  Rendered(const Rendered&) = delete;
  Rendered& operator=(const Rendered&) = delete;

  bool ok() const { return ok_; }
  /** Whether the photograph itself is not in the tree. */
  bool inputMissing() const { return missingInput_; }
  std::string path() const { return path_.string(); }
  /** Why it did not render. Empty when it did. */
  const std::string& why() const { return why_; }

 private:
  /** The last lines the renderer printed, which is where its complaint is. */
  static std::string Tail(const fs::path& log) {
    std::ifstream stream(log);
    constexpr size_t kLines = 5;
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(stream, line)) {
      if (lines.size() == kLines) lines.erase(lines.begin());
      lines.push_back(line);
    }
    if (lines.empty()) return "(it said nothing)";
    std::string tail;
    for (const std::string& kept : lines) tail += kept + "\n";
    return tail;
  }

  fs::path private_;
  fs::path path_;
  std::string why_;
  bool ok_ = false;
  bool missingInput_ = false;
};

/**
 * Whether there is anything to measure; where there is not, the calling test is over and only has
 * to return.
 *
 * A machine without `uv`, or without a network for its first run, skips. A missing photograph
 * fails everywhere, since it is the measurement's own input. And everything fails under
 * `SPHANORAMA_REQUIRE_ACCURACY=1`, which CI sets: `ctest` counts a skip as a pass.
 */
inline bool CanMeasure(const Rendered& rendered) {
  if (rendered.ok()) return true;
  const char* required = std::getenv("SPHANORAMA_REQUIRE_ACCURACY");
  const bool mustRun = required != nullptr && std::string_view(required) == "1";
  [&] {
    if (mustRun || rendered.inputMissing()) FAIL() << rendered.why();
    GTEST_SKIP() << "nothing was measured: " << rendered.why();
  }();
  return false;
}

}  // namespace sphanorama::test
