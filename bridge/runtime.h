#pragma once

#include "engines/composition_engine/nearest_centre_composition_engine.h"
#include "engines/coverage_planner_engine/rings_coverage_planner_engine.h"
#include "engines/frame_preview_engine/box_frame_preview_engine.h"
#include "engines/frame_quality_engine/sharpness_frame_quality_engine.h"
#include "engines/pose_engine/orientation_pose_engine.h"
#include "engines/registration_engine/feature_registration_engine.h"
#include "managers/capture_session_manager/capture_session_manager.h"
#include "managers/panorama_build_manager/panorama_build_manager.h"
#include "managers/project_manager/project_manager.h"
#include "resource_access/camera_access/null_camera_access.h"
#include "resource_access/export_access/null_export_access.h"
#include "resource_access/frame_store_access/memory_frame_store_access.h"
#include "resource_access/image_codec_access/stb_image_codec_access.h"
#include "resource_access/motion_sensor_access/null_motion_sensor_access.h"
#include "utilities/clock.h"
#if defined(__EMSCRIPTEN__)
#include "resource_access/camera_access/browser_camera_access.h"
#include "resource_access/export_access/browser_export_access.h"
#include "resource_access/frame_store_access/opfs_spill_sink.h"
#include "resource_access/motion_sensor_access/browser_motion_sensor_access.h"
#include "resource_access/project_store_access/browser_project_store_access.h"
#else
#include "resource_access/project_store_access/memory_project_store_access.h"
#endif

namespace sphanorama::bridge {

// Composition root: the one place that decides which implementation each contract gets. Everything
// above it is wired by reference and never learns what it was given.
//
// A singleton because the C ABI has nowhere to keep a handle. The core runs in a worker of its own,
// so there is one of it.
class Runtime {
 public:
  static Runtime& Instance();

  ICaptureSessionManager& captureSession() { return capture_session_; }
  IPanoramaBuildManager& panoramaBuild() { return panorama_build_; }
  IProjectManager& project() { return project_; }

 private:
  Runtime() = default;

  RingsCoveragePlannerEngine planner_;
  OrientationPoseEngine pose_;

  // Before everything that holds a reference to it, since members are constructed in the order of
  // declaration.
  //
  // One store on both platforms, with a different place to spill to (ADR 0020). In the browser that
  // is a file the worker holds open (ADR 0019), and there is none where the browser has no such
  // files: the capture is then kept in memory and goes with the tab, which the page says first.
  // Natively there is none either, and 512 MB is enough for most tests and can still be filled by
  // one.
  //
  // The browser's ceiling is read from the device (`heap_budget.h`), because past what a phone
  // gives a tab there is no failed allocation, only a killed tab. Its first frame identity is one
  // no earlier page has issued, since the photos of those are still on the disk (ADR 0097).
#if defined(__EMSCRIPTEN__)
  static int64_t BrowserHeapCeilingBytes();
  static uint64_t FirstFrame();
  OpfsSpillSink spill_;
  MemoryFrameStoreAccess frames_{BrowserHeapCeilingBytes(),
                                 OpfsSpillSink::Available() ? &spill_ : nullptr, FirstFrame()};
#else
  static constexpr int64_t kNativeHeapCeilingBytes = 512ll << 20;
  MemoryFrameStoreAccess frames_{kNativeHeapCeilingBytes};
#endif

  // Ports over state the page keeps up to date, so that every call answers at once (ADR 0014,
  // ADR 0018). The camera takes the frame store because a frame it answers is an allocation there
  // (ADR 0021).
#if defined(__EMSCRIPTEN__)
  BrowserCameraAccess camera_{frames_};
  BrowserMotionSensorAccess motion_;
#else
  NullCameraAccess camera_;
  NullMotionSensorAccess motion_;
#endif

  // The engines that read pixels, through the one resource access an engine may touch (docs/03
  // §3.3).
  SharpnessFrameQualityEngine quality_{frames_};

  BoxFramePreviewEngine preview_{frames_};

  // ORB, because it is the fastest and a phone waits for one extraction a cell. What the slower
  // ones buy does not show: ORB places the photograph ring to a median of 0.04 degrees, and a pixel
  // of a 2048-wide preview is 0.18 (ADR 0071).
  FeatureRegistrationEngine registration_{frames_, FeatureDetector::Orb};
  NearestCentreCompositionEngine composition_{frames_};

#if defined(__EMSCRIPTEN__)
  BrowserProjectStoreAccess projects_;
#else
  MemoryProjectStoreAccess projects_;
#endif

  SystemClock clock_;

  CaptureSessionManager capture_session_{planner_, pose_, quality_, preview_, camera_,
                                         motion_, frames_, projects_, clock_};
  PanoramaBuildManager panorama_build_{registration_, composition_, planner_, frames_,
                                       projects_};
  // Inside the core, because a browser's encoders answer too late for a call that cannot wait
  // (ADR 0087).
  StbImageCodecAccess codec_{frames_};
#if defined(__EMSCRIPTEN__)
  BrowserExportAccess exporter_;
#else
  NullExportAccess exporter_;
#endif
  ProjectManager project_{projects_, frames_, codec_, exporter_};
};

}  // namespace sphanorama::bridge
