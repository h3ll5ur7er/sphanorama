#pragma once

#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <vector>

#include "resource_access/frame_store_access/spill_sink.h"

namespace sphanorama {

// A spill sink that keeps what it is given, so a test can assert the bytes actually left the
// store rather than only that a counter moved. Its failure switches exist because every
// interesting thing a real sink does — an OPFS handle on a phone with no quota left — is a
// failure, and a sink that cannot fail would let the store's recovery paths go untested.
class FakeSpillSink final : public ISpillSink {
 public:
  Status Write(uint64_t frame, std::span<const uint8_t> bytes, uint64_t hash) override;
  Result<uint64_t> Read(uint64_t frame, std::span<uint8_t> bytes) override;
  Result<bool> Has(uint64_t frame, int64_t size) override;
  Status Drop(uint64_t frame) override;
  Status Open(ProjectId project) override;
  Status Remove(ProjectId project) override;
  Result<bool> HasPhotosOf(ProjectId project) override;

  // Test affordances, and what they say of a frame is about the open project's, as the calls are.
  bool Holds(uint64_t frame) const { return Files().count(frame) != 0; }
  const std::vector<uint8_t>& Held(uint64_t frame) const { return Files().at(frame).bytes; }
  // One bit of a stored photo, changed behind everybody's back.
  void Damage(uint64_t frame) { projects_[open_].at(frame).bytes.front() ^= 1; }
  // A photo stored before hashes were.
  void ForgetHash(uint64_t frame) { projects_[open_].at(frame).hash = 0; }
  int Writes() const { return writes_; }
  int Drops() const { return drops_; }
  // The detail carried by a refused write, settable to nothing on purpose: `Fail`'s detail
  // argument defaults to empty, so a sink that refuses and says nothing is conforming rather than
  // broken, and a store that cannot tell that from "no refusal at all" reports only the ceiling.
  void FailWrites(bool fail, std::string detail = "no room to spill this frame") {
    fail_writes_ = fail;
    write_refusal_ = std::move(detail);
  }
  // What the browser sink does when a rewrite fails: its old slot was released before the new one
  // was taken, so the frame's earlier copy is gone along with the write that failed.
  void LoseCopyOnFailedWrite(bool lose) { lose_on_failed_write_ = lose; }
  void FailReads(bool fail) { fail_reads_ = fail; }
  void FailDrops(bool fail) { fail_drops_ = fail; }
  // What a project's files answer while another tab holds them, among others.
  void FailOpens(bool fail, StatusCode code = StatusCode::Busy) {
    fail_opens_ = fail;
    open_refusal_ = code;
  }
  void FailRemoves(bool fail, StatusCode code = StatusCode::Busy) {
    fail_removes_ = fail;
    remove_refusal_ = code;
  }
  // The code is the test's, so a refusal of the caller's own choosing cannot pass for the sink's.
  void FailHasPhotos(bool fail, StatusCode code = StatusCode::Internal) {
    fail_has_photos_ = fail;
    has_photos_refusal_ = code;
  }
  void FailHas(bool fail) { fail_has_ = fail; }
  // Of the open project, and of any.
  size_t HeldCount() const { return Files().size(); }
  size_t HeldCount(ProjectId project) const {
    const auto it = projects_.find(project.value);
    return it == projects_.end() ? 0 : it->second.size();
  }
  // What the store has asked for, in order: "open 3", "remove 3".
  const std::vector<std::string>& Asked() const { return asked_; }

 private:
  struct File {
    std::vector<uint8_t> bytes;
    uint64_t hash = 0;
  };
  const std::map<uint64_t, File>& Files() const {
    static const std::map<uint64_t, File> none;
    const auto it = projects_.find(open_);
    return it == projects_.end() ? none : it->second;
  }

  std::map<uint64_t, std::map<uint64_t, File>> projects_;
  // Open on a project from the start, for the many tests of components that only read frames. Zero is
  // none open, which `Remove` leaves behind.
  uint64_t open_ = 1;
  std::vector<std::string> asked_;
  int writes_ = 0;
  int drops_ = 0;
  bool fail_writes_ = false;
  std::string write_refusal_ = "no room to spill this frame";
  bool lose_on_failed_write_ = false;
  bool fail_reads_ = false;
  bool fail_has_ = false;
  bool fail_drops_ = false;
  bool fail_opens_ = false;
  StatusCode open_refusal_ = StatusCode::Busy;
  bool fail_removes_ = false;
  StatusCode remove_refusal_ = StatusCode::Busy;
  bool fail_has_photos_ = false;
  StatusCode has_photos_refusal_ = StatusCode::Internal;
};

}  // namespace sphanorama
