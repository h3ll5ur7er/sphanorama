#include "support/fake_spill_sink.h"

#include <algorithm>

namespace sphanorama {
namespace {
constexpr const char* kComponent = "FakeSpillSink";
}  // namespace

Status FakeSpillSink::Write(uint64_t frame, std::span<const uint8_t> bytes, uint64_t hash) {
  if (open_ == 0) return Fail(StatusCode::FailedPrecondition, kComponent, "no project is open");
  if (fail_writes_) {
    // Refused *and* stored nothing, which is the case worth modelling: a sink that half-wrote and
    // reported failure would leave the store choosing between two wrong answers.
    if (lose_on_failed_write_) projects_[open_].erase(frame);
    return Fail(StatusCode::StorageQuotaExceeded, kComponent, write_refusal_);
  }
  projects_[open_][frame] = File{{bytes.begin(), bytes.end()}, hash};
  ++writes_;
  return Status::Ok();
}

Result<uint64_t> FakeSpillSink::Read(uint64_t frame, std::span<uint8_t> bytes) {
  if (fail_reads_) {
    return Err<uint64_t>(StatusCode::Internal, kComponent, "the handle would not read");
  }
  const auto it = Files().find(frame);
  if (it == Files().end()) {
    return Err<uint64_t>(StatusCode::NotFound, kComponent, "nothing spilled here");
  }
  const File& file = it->second;
  if (file.bytes.size() != bytes.size()) {
    return Err<uint64_t>(StatusCode::Internal, kComponent, "the spilled frame is a different size");
  }
  std::copy(file.bytes.begin(), file.bytes.end(), bytes.begin());
  return Ok(file.hash);
}

Result<bool> FakeSpillSink::Has(uint64_t frame, int64_t size) {
  if (fail_has_) return Err<bool>(StatusCode::Unsupported, kComponent, "this tier cannot say");
  return Ok(Holds(frame) && static_cast<int64_t>(Held(frame).size()) == size);
}

Status FakeSpillSink::Drop(uint64_t frame) {
  // Refused before the erase, deliberately: a real handle that cannot free a slot still holds the
  // bytes, and the store's own answer to that is to keep the entry so the budget keeps accounting
  // for them. A fake that dropped the frame anyway would let that be true only here.
  if (fail_drops_) return Fail(StatusCode::Internal, kComponent, "the handle would not free this");
  ++drops_;
  projects_[open_].erase(frame);
  return Status::Ok();
}

Status FakeSpillSink::Open(ProjectId project) {
  asked_.push_back("open " + std::to_string(project.value));
  if (fail_opens_) return Fail(open_refusal_, kComponent, "this capture is open in another tab");
  open_ = project.value;
  return Status::Ok();
}

Status FakeSpillSink::Remove(ProjectId project) {
  asked_.push_back("remove " + std::to_string(project.value));
  if (fail_removes_) return Fail(remove_refusal_, kComponent, "this capture is open in another tab");
  projects_.erase(project.value);
  if (open_ == project.value) open_ = 0;
  return Status::Ok();
}

Result<bool> FakeSpillSink::HasPhotosOf(ProjectId project) {
  if (fail_has_photos_) {
    return Err<bool>(has_photos_refusal_, kComponent, "the directory would not say");
  }
  return Ok(HeldCount(project) != 0);
}

}  // namespace sphanorama
