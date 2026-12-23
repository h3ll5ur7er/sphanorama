// A camera that goes while a capture is running, as when a phone call takes it. Nobody closed it,
// and every call to it is refused from then on. What was captured before has to come through that.
#include "managers/capture_session_manager/capture_rig.h"

#include <memory>

namespace sphanorama {
namespace {

class LostCamera : public ResumedSession {
 protected:
  void SetUp() override {
    ResumedSession::SetUp();
    tiered = NewStore();
    lens = std::make_unique<FakeCameraAccess>(tiered);
    capture.reset(
        new CaptureSessionManager(Manager({.camera = lens.get(), .frames = tiered.get()})));
    ASSERT_TRUE(capture->Begin(kProject, Spec()).ok());
    cell = capture->GetPlan().value.nodes.front().id;
    ASSERT_TRUE(FireBurstOn(*capture, clock, cell, BurstSpec{}).ok());
  }

  size_t Photos() { return capture->Candidates(cell).value.size(); }

  std::shared_ptr<MemoryFrameStoreAccess> tiered;
  std::unique_ptr<FakeCameraAccess> lens;
  std::unique_ptr<CaptureSessionManager> capture;
  NodeId cell;
};

TEST_F(LostCamera, MidBurstCostsThatBurstAndNothingElse) {
  ASSERT_TRUE(capture->ArmBurst(cell, BurstSpec{}).ok());
  clock.AdvanceMs(BurstSpec{}.settleMs);
  ASSERT_TRUE(capture->OnMotion().ok());
  const int before = lens->FramesTaken();
  lens->EndStream();
  clock.AdvanceMs(BurstSpec{}.intervalMs);
  EXPECT_EQ(capture->OnMotion().status.code, StatusCode::FailedPrecondition);
  EXPECT_EQ(lens->FramesTaken(), before);
  EXPECT_EQ(Photos(), 5u) << "the cell has what it had before the burst";

  // The burst is over, and does not wait for a camera that will not come back.
  EXPECT_TRUE(capture->OnMotion().ok());
  EXPECT_TRUE(capture->End().ok());
  EXPECT_EQ(sink.HeldCount(), 5u);
}

TEST_F(LostCamera, NoBurstIsArmedWithoutOne) {
  lens->EndStream();
  EXPECT_EQ(capture->ArmBurst(cell, BurstSpec{}).code, StatusCode::FailedPrecondition);
  BurstSpec unlocked;
  unlocked.lockExposure = unlocked.lockWhiteBalance = unlocked.lockFocus = false;
  EXPECT_EQ(capture->ArmBurst(cell, unlocked).code, StatusCode::FailedPrecondition);
  EXPECT_TRUE(capture->End().ok());
  EXPECT_EQ(sink.HeldCount(), 5u);
}

}  // namespace
}  // namespace sphanorama
