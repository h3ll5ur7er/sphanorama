#pragma once

#include <memory>
#include <vector>

#include "sphanorama/resource_access/camera_access.h"
#include "sphanorama/resource_access/frame_store_access.h"
#include "resource_access/frame_store_access/memory_frame_store_access.h"

namespace sphanorama {

// A camera that hands out synthetic frames through a real frame store, so that a capture-session
// test exercises the same allocate/pin/spill path the phone will.
//
// Every frame is filled with a distinct value, which is what lets a selection test assert that
// the frame it picked is the frame that reaches the build. Since ADR 0018 a burst is just
// several peeks, so the fill lives in PeekPreviewFrame and one counter covers both.
class FakeCameraAccess final : public ICameraAccess {
 public:
  explicit FakeCameraAccess(std::shared_ptr<IFrameStoreAccess> store = nullptr);

  Result<CameraCapabilities> Open(const CameraOpenSpec& spec) override;
  Status StartPreview() override;
  Status StopPreview() override;
  Result<FrameRef> PeekPreviewFrame() override;
  Status SetLocks(bool exposure, bool whiteBalance, bool focus) override;
  Status Close() override;

  std::shared_ptr<IFrameStoreAccess> store() const { return store_; }

  // Test affordances.
  int FramesTaken() const { return frames_taken_; }
  bool IsOpen() const { return open_; }
  /**
   * How many times the camera has been asked for, which is not the same question as whether it
   * is open now: opening is what lights the indicator and raises the permission prompt, and a
   * path that opens and then closes on its way to failing has already done both.
   */
  int Opens() const { return opens_; }
  struct Locks {
    bool exposure = false;
    bool whiteBalance = false;
    bool focus = false;
    bool operator==(const Locks&) const = default;
  };
  Locks Held() const { return held_; }
  bool ExposureLocked() const { return held_.exposure; }
  Result<CameraCapabilities> Capabilities() override {
    if (!open_) {
      return Err<CameraCapabilities>(StatusCode::FailedPrecondition, "FakeCameraAccess",
                                     "no camera open");
    }
    // Refusable apart from `Open`: a camera can be held and still not describe itself.
    if (fail_capabilities_) {
      return Err<CameraCapabilities>(StatusCode::Internal, "FakeCameraAccess",
                                     "the camera would not answer");
    }
    return Ok(WhatItIsDoing());
  }
  void SetCapabilities(const CameraCapabilities& caps) { capabilities_ = caps; }
  // What was last set, open or not, for a test that changes one field.
  CameraCapabilities Configured() const { return capabilities_; }
  /**
   * Where this camera's fills start. Every instance counts from 1 otherwise, so two captures write
   * identical bytes, and a test about one's frames landing on another's needs them different.
   */
  void FillFrom(uint8_t value) { next_fill_ = value; }
  /** Makes opening fail. The ask is still counted, since a refused open has raised the prompt. */
  void FailOpen(bool fail) { fail_open_ = fail; }
  void FailPreview(bool fail) { fail_preview_ = fail; }
  void FailCapabilities(bool fail) { fail_capabilities_ = fail; }
  /** The frame rate while the exposure is held, as pinning it long costs a real camera. */
  void SlowToOnLock(double fps) { fps_on_lock_ = fps; }
  /** The locks this camera will not take. A burst that asks for one is refused, and takes none. */
  void RefuseLocks(const Locks& refused) { refused_ = refused; }
  /**
   * Makes releasing the locks fail, which leaves them as they were. The browser's port answers so only
   * for a camera that is gone: a release there is asked for and not waited for.
   */
  void FailUnlock(bool fail) { fail_unlock_ = fail; }
  /** Makes the next `peeks` find no frame grabbed yet, as a page that has fallen behind does. */
  void BeLateFor(int peeks) { late_ = peeks; }
  /** The camera goes without being closed, as when a phone call takes it. */
  void EndStream() {
    open_ = false;
    previewing_ = false;
    held_ = Locks{};
  }
  /** Makes closing fail, which leaves the camera open and as locked as it was. */
  void FailClose(bool fail) { fail_close_ = fail; }

 private:
  // Worked out at every read, so there is no second copy of the rate to keep in step.
  CameraCapabilities WhatItIsDoing() const {
    CameraCapabilities now = capabilities_;
    if (fps_on_lock_ > 0.0 && held_.exposure) now.maxBurstFps = fps_on_lock_;
    return now;
  }

  std::shared_ptr<IFrameStoreAccess> store_;
  CameraCapabilities capabilities_;
  bool open_ = false;
  bool previewing_ = false;
  Locks held_;
  Locks refused_;
  bool fail_open_ = false;
  bool fail_preview_ = false;
  bool fail_capabilities_ = false;
  double fps_on_lock_ = 0.0;
  bool fail_unlock_ = false;
  bool fail_close_ = false;
  int late_ = 0;
  int frames_taken_ = 0;
  int opens_ = 0;
  uint8_t next_fill_ = 1;
};

// What the contract suite asks of any camera, answered for this one.
struct FakeCameraAccessFactory {
  static std::unique_ptr<ICameraAccess> Create() { return std::make_unique<FakeCameraAccess>(); }
  static IFrameStoreAccess& Frames(ICameraAccess& camera) { return *Fake(camera).store(); }
  static void HoldsOnly(ICameraAccess& camera, bool exposure, bool whiteBalance, bool focus) {
    Fake(camera).RefuseLocks({!exposure, !whiteBalance, !focus});
  }
  static void HasNoPicture(ICameraAccess& camera) { Fake(camera).BeLateFor(1); }
  static void EndStream(ICameraAccess& camera) { Fake(camera).EndStream(); }
  static bool IsOn(ICameraAccess& camera) { return Fake(camera).IsOpen(); }
  static bool IsLocked(ICameraAccess& camera) {
    return Fake(camera).Held() != FakeCameraAccess::Locks{};
  }

 private:
  static FakeCameraAccess& Fake(ICameraAccess& camera) {
    return static_cast<FakeCameraAccess&>(camera);
  }
};

}  // namespace sphanorama
