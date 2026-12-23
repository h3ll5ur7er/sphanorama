// The camera contract. Ordering is the most of it: a capture session drives open -> preview -> burst
// -> close, and every implementation has to refuse the same out-of-order calls rather than
// returning something plausible. The rest is what a camera does by itself: it holds back a lock, has
// no picture yet, or goes.
#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <set>
#include <vector>

#include "sphanorama/resource_access/camera_access.h"
#include "support/fake_camera_access.h"
#include "resource_access/camera_access/null_camera_access.h"
#if defined(PLATFORM_PORTS)
#include PLATFORM_PORTS
#endif

namespace sphanorama {
namespace {

// A `Factory` makes a camera that has a picture and takes every lock, and can change its mind:
// `HoldsOnly`, `HasNoPicture` and `EndStream` are what the device does while a session runs. `IsOn` and
// `IsLocked` ask the device rather than the port, which could say `Ok` and leave it as it was.
template <typename Factory>
class CameraAccessContract : public ::testing::Test {
 protected:
  std::unique_ptr<ICameraAccess> camera = Factory::Create();

  void Open() { ASSERT_TRUE(camera->Open(CameraOpenSpec{}).ok()); }
  void Preview() {
    Open();
    ASSERT_TRUE(camera->StartPreview().ok());
  }
};

// A build for one platform adds that platform's port (`bridge/test/browser_ports.h`), which compiles
// nowhere else. `NullCameraAccess` has a test of its own below, since refusing what needs a camera is
// its whole job.
#if defined(PLATFORM_PORTS)
using Implementations =
    ::testing::Types<FakeCameraAccessFactory, platform::CameraAccessFactory>;
#else
using Implementations = ::testing::Types<FakeCameraAccessFactory>;
#endif
TYPED_TEST_SUITE(CameraAccessContract, Implementations);

TYPED_TEST(CameraAccessContract, OpenReportsWhatTheLensCanDo) {
  auto caps = this->camera->Open(CameraOpenSpec{});
  ASSERT_TRUE(caps.ok());
  EXPECT_GT(caps.value.maxWidth, 0);
  EXPECT_GT(caps.value.maxHeight, 0);
}

TYPED_TEST(CameraAccessContract, PreviewBeforeOpenIsRefused) {
  EXPECT_EQ(this->camera->StartPreview().code, StatusCode::FailedPrecondition);
}

TYPED_TEST(CameraAccessContract, CapabilitiesBeforeOpenIsRefused) {
  EXPECT_EQ(this->camera->Capabilities().status.code, StatusCode::FailedPrecondition);
}

TYPED_TEST(CameraAccessContract, CapabilitiesAgreesWithWhatOpenReported) {
  // Two readings of one device that nothing has changed (ADR 0045).
  auto opened = this->camera->Open(CameraOpenSpec{});
  ASSERT_TRUE(opened.ok());
  auto asked = this->camera->Capabilities();
  ASSERT_TRUE(asked.ok()) << asked.status.detail;
  // A real answer too, so that two empty ones do not pass for agreement.
  EXPECT_GT(asked.value.maxWidth, 0);
  EXPECT_GT(asked.value.maxHeight, 0);
  EXPECT_EQ(asked.value.maxWidth, opened.value.maxWidth);
  EXPECT_EQ(asked.value.maxHeight, opened.value.maxHeight);
  EXPECT_DOUBLE_EQ(asked.value.maxBurstFps, opened.value.maxBurstFps);
  EXPECT_EQ(asked.value.supportsExposureLock, opened.value.supportsExposureLock);
}

TYPED_TEST(CameraAccessContract, CapabilitiesAfterCloseIsRefusedAgain) {
  // One that kept answering would report a camera nobody is holding.
  this->Open();
  ASSERT_TRUE(this->camera->Close().ok());
  EXPECT_EQ(this->camera->Capabilities().status.code, StatusCode::FailedPrecondition);
}

TYPED_TEST(CameraAccessContract, PeekBeforeOpenIsRefused) {
  EXPECT_EQ(this->camera->PeekPreviewFrame().status.code, StatusCode::FailedPrecondition);
}

TYPED_TEST(CameraAccessContract, PeekBeforePreviewIsRefused) {
  this->Open();
  EXPECT_EQ(this->camera->PeekPreviewFrame().status.code, StatusCode::FailedPrecondition);
}

TYPED_TEST(CameraAccessContract, PeekPutsThePictureInTheStoreOncePreviewIsRunning) {
  this->Preview();
  auto frame = this->camera->PeekPreviewFrame();
  ASSERT_TRUE(frame.ok());
  EXPECT_TRUE(frame.value.id.valid());

  IFrameStoreAccess& frames = TypeParam::Frames(*this->camera);
  auto pixels = frames.Pin(frame.value);
  ASSERT_TRUE(pixels.ok()) << pixels.status.detail;
  EXPECT_EQ(pixels.value.size(), static_cast<size_t>(frame.value.width * frame.value.height * 4));
  EXPECT_TRUE(std::all_of(pixels.value.begin(), pixels.value.end(),
                          [&](uint8_t byte) { return byte != 0; }))
      << "the frame was handed over before the picture was in it";
  EXPECT_TRUE(frames.Release(frame.value).ok());
}

TYPED_TEST(CameraAccessContract, RepeatedPeeksReturnDistinctFrames) {
  // A burst is several peeks (ADR 0018), and its frames are forgotten one by one, so two of them
  // must not be one frame.
  this->Preview();
  std::set<uint64_t> ids;
  for (int i = 0; i < 4; ++i) {
    auto frame = this->camera->PeekPreviewFrame();
    ASSERT_TRUE(frame.ok()) << frame.status.detail;
    ids.insert(frame.value.id.value);
  }
  EXPECT_EQ(ids.size(), 4u);
}

TYPED_TEST(CameraAccessContract, APictureThatIsNotThereYetIsNotACallOutOfOrder) {
  this->Preview();
  TypeParam::HasNoPicture(*this->camera);
  EXPECT_EQ(this->camera->PeekPreviewFrame().status.code, StatusCode::CameraUnavailable);
}

TYPED_TEST(CameraAccessContract, LockingBeforeOpenIsRefused) {
  EXPECT_EQ(this->camera->SetLocks(true, true, true).code, StatusCode::FailedPrecondition);
}

TYPED_TEST(CameraAccessContract, ALockTheCameraDoesNotHoldIsRefused) {
  // Each by itself, since a burst that believes in the wrong one compares its frames on it.
  this->Open();
  for (int held = 0; held < 3; ++held) {
    TypeParam::HoldsOnly(*this->camera, held == 0, held == 1, held == 2);
    for (int wanted = 0; wanted < 3; ++wanted) {
      const Status locked = this->camera->SetLocks(wanted == 0, wanted == 1, wanted == 2);
      EXPECT_EQ(locked.code, wanted == held ? StatusCode::Ok : StatusCode::FailedPrecondition)
          << "lock " << wanted << " where the camera holds " << held;
    }
    EXPECT_EQ(this->camera->SetLocks(true, true, true).code, StatusCode::FailedPrecondition);
  }
}

TYPED_TEST(CameraAccessContract, LocksAreGivenBackHoweverManyAreHeld) {
  this->Open();
  ASSERT_TRUE(this->camera->SetLocks(true, true, true).ok());
  ASSERT_TRUE(TypeParam::IsLocked(*this->camera));
  EXPECT_TRUE(this->camera->SetLocks(false, false, false).ok());
  EXPECT_FALSE(TypeParam::IsLocked(*this->camera));
  EXPECT_TRUE(this->camera->SetLocks(false, false, false).ok());
}

TYPED_TEST(CameraAccessContract, ACameraThatWentAnswersLikeOneThatIsNotOpen) {
  this->Preview();
  TypeParam::EndStream(*this->camera);
  EXPECT_EQ(this->camera->PeekPreviewFrame().status.code, StatusCode::FailedPrecondition);
  EXPECT_EQ(this->camera->Capabilities().status.code, StatusCode::FailedPrecondition);
  EXPECT_EQ(this->camera->StartPreview().code, StatusCode::FailedPrecondition);
  EXPECT_EQ(this->camera->SetLocks(true, true, true).code, StatusCode::FailedPrecondition);
  EXPECT_EQ(this->camera->SetLocks(false, false, false).code, StatusCode::FailedPrecondition);
  // What a session does on its way out, which must not fail for want of a camera.
  EXPECT_TRUE(this->camera->StopPreview().ok());
  EXPECT_TRUE(this->camera->Close().ok());
}

TYPED_TEST(CameraAccessContract, ClosingReturnsTheCameraToItsInitialState) {
  this->Preview();
  ASSERT_TRUE(TypeParam::IsOn(*this->camera));
  ASSERT_TRUE(this->camera->Close().ok());
  EXPECT_FALSE(TypeParam::IsOn(*this->camera)) << "the camera's light stays on";
  EXPECT_EQ(this->camera->PeekPreviewFrame().status.code, StatusCode::FailedPrecondition);
  EXPECT_EQ(this->camera->StartPreview().code, StatusCode::FailedPrecondition);
  EXPECT_EQ(this->camera->SetLocks(true, true, true).code, StatusCode::FailedPrecondition);
}

// Nothing above the port reaches these refusals: a runtime with no camera has no motion sensor
// either, and a session is refused for that first (ADR 0044).
TEST(NullCamera, RefusesEveryCallThatNeedsACameraWithAReasonRatherThanAnEmptyAnswer) {
  NullCameraAccess camera;

  auto opened = camera.Open(CameraOpenSpec{});
  EXPECT_FALSE(opened.ok());
  EXPECT_EQ(opened.status.code, StatusCode::CameraUnavailable);
  EXPECT_FALSE(opened.status.detail.empty()) << "a refusal with no reason is not an explanation";

  // Not `FailedPrecondition`: with no camera at all, no other order of calls would work.
  EXPECT_EQ(camera.StartPreview().code, StatusCode::CameraUnavailable);
  EXPECT_EQ(camera.PeekPreviewFrame().status.code, StatusCode::CameraUnavailable);
  EXPECT_EQ(camera.SetLocks(true, true, true).code, StatusCode::CameraUnavailable);
  EXPECT_EQ(camera.Capabilities().status.code, StatusCode::CameraUnavailable);

  // Already so, and a refusal would have a session's own cleanup report a failure.
  EXPECT_TRUE(camera.StopPreview().ok());
  EXPECT_TRUE(camera.Close().ok());
}

// Below, what only the fake can be asked: what the session did to it.

TEST(FakeCamera, ARefusedLockWriteChangesNothing) {
  FakeCameraAccess camera;
  camera.SlowToOnLock(2.0);

  EXPECT_EQ(camera.SetLocks(true, true, true).code, StatusCode::FailedPrecondition);

  ASSERT_TRUE(camera.Open(CameraOpenSpec{}).ok());
  EXPECT_DOUBLE_EQ(camera.Capabilities().value.maxBurstFps, 30.0)
      << "a lock write this camera refused still slowed it down";
}

TEST(FakeCamera, RecordsThatTheSessionLockedExposureForABurst) {
  FakeCameraAccess camera;
  ASSERT_TRUE(camera.Open(CameraOpenSpec{}).ok());
  ASSERT_TRUE(camera.SetLocks(true, true, true).ok());
  EXPECT_TRUE(camera.ExposureLocked());
}

TEST(FakeCamera, PeekedFramesCarryDistinctPixelsSoSelectionIsObservable) {
  FakeCameraAccess camera;
  ASSERT_TRUE(camera.Open(CameraOpenSpec{}).ok());
  ASSERT_TRUE(camera.StartPreview().ok());
  std::vector<FrameRef> taken;
  for (int i = 0; i < 3; ++i) {
    auto frame = camera.PeekPreviewFrame();
    ASSERT_TRUE(frame.ok());
    taken.push_back(frame.value);
  }

  std::set<std::vector<uint8_t>> contents;
  for (const auto& frame : taken) {
    auto pinned = camera.store()->Pin(frame);
    ASSERT_TRUE(pinned.ok());
    contents.emplace(pinned.value.begin(), pinned.value.end());
    ASSERT_TRUE(camera.store()->Release(frame).ok());
  }
  EXPECT_EQ(contents.size(), 3u);
}

}  // namespace
}  // namespace sphanorama
