#pragma once

#include <deque>
#include <map>
#include <optional>
#include <set>
#include <vector>

#include "sphanorama/engines/coverage_planner_engine.h"
#include "sphanorama/engines/frame_preview_engine.h"
#include "sphanorama/engines/frame_quality_engine.h"
#include "sphanorama/engines/pose_engine.h"
#include "sphanorama/managers/capture_session_manager.h"
#include "sphanorama/resource_access/camera_access.h"
#include "sphanorama/resource_access/frame_store_access.h"
#include "sphanorama/resource_access/motion_sensor_access.h"
#include "sphanorama/resource_access/project_store_access.h"
#include "sphanorama/utilities/clock.h"

namespace sphanorama {

// Owns the live capture session: the plan, each cell's candidates, the pose. It decides when to ask
// each engine and never what the answer is.
class CaptureSessionManager final : public ICaptureSessionManager {
 public:
  CaptureSessionManager(ICoveragePlannerEngine& planner, IPoseEngine& pose,
                        IFrameQualityEngine& quality, IFramePreviewEngine& preview,
                        ICameraAccess& camera, IMotionSensorAccess& sensor,
                        IFrameStoreAccess& frames, IProjectStoreAccess& projects, IClock& clock);

  Result<SessionId> Begin(ProjectId project, const CapturePlanSpec& spec) override;
  Result<SessionId> Resume(ProjectId project) override;
  Result<CapturePlan> GetPlan() const override;
  Result<CaptureGuidance> OnMotion() override;
  Status ArmBurst(NodeId node, const BurstSpec& burst) override;
  Result<CameraCapabilities> CameraInUse() const override;
  Result<CoverageState> Coverage() const override;
  Result<std::vector<Candidate>> Candidates(NodeId node) const override;
  Result<FramePreview> CandidatePreview(NodeId node, CandidateId candidate,
                                        int32_t maxEdge) const override;
  Status RequestRetake(NodeId node, bool replace) override;
  Result<CapturePlan> FillGaps(const FoundGaps& found) override;
  Status End() override;

 private:
  // The time the camera has been held on one cell, which fires a burst with nobody pressing
  // anything (ADR 0043). Added up a tick at a time, since a start time would also count a stretch
  // the sensor was silent through, and the phone may have left the cell in it.
  struct Dwell {
    std::optional<NodeId> node;
    int64_t heldNs = 0;
    int64_t markedNs = 0;
  };

  struct Burst {
    NodeId node;
    // The cell's direction and cone, which cannot change while a burst is armed (ADR 0086).
    Quat aim;
    double coneDeg = 0.0;
    BurstSpec spec;
    // Held apart from the cell until the whole burst ranks: a cell with any candidate counts as
    // covered, and this burst can still roll back.
    std::vector<Candidate> pending;
    int64_t nextFrameNs = 0;
  };

  // What the disk has yet to take. A session document names only frames that have been offered to
  // the tier, and a frame is forgotten only once no document on disk names it (ADR 0093).
  struct Backlog {
    // Left in the heap by a finished burst, and written out one a tick: a frame takes some 30 ms.
    std::deque<FrameRef> frames;
    // Turned down by the tier, and offered again now and then.
    std::deque<FrameRef> refused;
    // Ranked out of a full cell while these are on the disk and what took their place may not be. The
    // document names them until it is.
    std::vector<Candidate> displaced;
    // In no cell any more, and still to be forgotten.
    std::vector<FrameRef> dropped;
    bool document = false;
    bool documentRefused = false;
    int64_t retryNs = 0;
  };

  struct Session {
    ProjectId project;
    SessionId id;
    CapturePlan plan;
    // Here and not in the engine, since only a manager holds state (ADR 0016).
    PoseState pose;
    // When the pose last caught up with the readings. It keeps its confidence after the sensor stops.
    int64_t lastSampleNs = 0;
    std::map<uint64_t, std::vector<Candidate>> candidates;
    // Cells with photos that were asked for once more. No document says so: whoever comes back to
    // the capture later finds them covered.
    std::set<uint64_t> retakes;
    // Asked again at every arm (ADR 0045).
    CameraCapabilities camera;
    Dwell dwell;
    std::optional<Burst> burst;
    Backlog backlog;
    // A finished burst's locks, which the camera would not give back yet.
    bool cameraStillLocked = false;
  };

  Status Exists(ProjectId project) const;
  Status RequireSession() const;
  // Refuses a device that cannot sense which way it points, or cannot say (ADR 0044).
  Result<MotionCapability> RequireMotion();
  // The pose the session starts from, the sensor and the preview. A refusal by any of them turns the
  // camera, which is open by now, off again.
  Result<PoseState> StartTracking(MotionCapability motion);
  // Turns the sensor, the preview and the camera off, and answers whether the camera closed.
  Status StopDevices();

  Status WriteSessionDocument() const;
  // Offers every waiting frame to the tier, writes the document and forgets what it stopped naming.
  // A refused write is tried again by later ticks.
  Status Save();
  // One tick's share of the backlog.
  void SaveSome();
  void SpillNext();
  // Saves for the last time. What the tier refuses once more leaves the capture, and the answer
  // says so.
  Status SaveTheLast();
  // Ok, too, where there is nothing left to do about this frame.
  Status Spill(const FrameRef& frame);
  // Whether something is waiting that nothing has refused.
  bool IsBehind() const;
  // Forgets a frame no document names, now or once the store lets go of it.
  void Forget(const FrameRef& frame);

  bool HasNode(NodeId node) const;
  const CoverageNode* FindNode(NodeId node) const;
  std::vector<Candidate> AllCandidates() const;
  // Puts a cell's frames in line for the store's cheaper tier (ADR 0023).
  void Cool(const std::vector<Candidate>& candidates);
  // Drops a ranked cell's surplus, of the first `judged` candidates only (ADR 0037), and never the one
  // the user picked.
  void Trim(std::vector<Candidate>& cell, size_t judged);

  // The camera's own frame period, or zero when the platform will not say.
  int64_t CameraFramePeriodNs() const;
  int64_t BurstIntervalNs() const;
  // A wait of its own rather than an interval, though the camera's rate is a floor for both
  // (ADR 0032).
  int64_t BurstSettleNs() const;
  enum class BurstTick { Filling, Filled, LeftTheCell, SensorSilent };
  // Takes at most one frame, and only with the sensor reporting the camera on the armed cell.
  // `interrupted` is readings that had stopped, and started again with this tick.
  Result<BurstTick> AdvanceBurst(bool interrupted);
  bool SensorIsSilent() const;
  bool OnArmedCell() const;
  // Ends a burst and releases the camera's locks. Every way out of a burst comes through here, and
  // it answers whether the unlock took.
  Status Disarm(bool rollBack);
  // Rolls a burst back and hands on what caused it. Every failing tick comes through here.
  Status Abandon(const Status& cause);

  ICoveragePlannerEngine& planner_;
  IPoseEngine& pose_;
  IFrameQualityEngine& quality_;
  IFramePreviewEngine& preview_;
  ICameraAccess& camera_;
  IMotionSensorAccess& sensor_;
  IFrameStoreAccess& frames_;
  IProjectStoreAccess& projects_;
  IClock& clock_;

  std::optional<Session> session_;
  // Outside the session, since the page may still hold an identity the last one issued.
  uint64_t next_session_ = 1;
  uint64_t next_candidate_ = 1;
};

}  // namespace sphanorama
