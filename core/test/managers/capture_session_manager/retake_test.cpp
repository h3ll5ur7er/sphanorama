#include "managers/capture_session_manager/capture_rig.h"

#include <algorithm>
#include <memory>
#include <numbers>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

namespace sphanorama {
namespace {

TEST_F(CaptureSession, ARetakeOfTheCellBeingFiredAtAbandonsThatBurst) {
  // The burst was taken for the set the caller is about to change, and its rollback mark points
  // into a vector a replacing retake is about to empty.
  Begin();
  BurstSpec burst;
  burst.frameCount = 4;
  const NodeId node = FirstNode();
  ASSERT_TRUE(manager->ArmBurst(node, burst).ok());
  clock.AdvanceMs(burst.settleMs);   // past the settle, so the tick below takes a frame
  ASSERT_TRUE(manager->OnMotion().ok());
  const int64_t held = store->Budget().value.heapUsedBytes;
  ASSERT_GT(held, 0);

  ASSERT_TRUE(manager->RequestRetake(node, /*replace=*/false).ok());
  EXPECT_TRUE(manager->Candidates(node).value.empty());
  EXPECT_LT(store->Budget().value.heapUsedBytes, held);
  EXPECT_FALSE(camera->ExposureLocked());
}

TEST_F(CaptureSession, ARetakeThatCannotGiveTheLocksBackSaysSoAndChangesNothing) {
  // A retake that answered Ok while the camera stayed pinned to the abandoned burst's exposure
  // would send the user off to re-aim at a viewfinder that cannot respond. Reported before the
  // candidate set is touched, so a caller that sees this and asks again gets the retake it wanted.
  Begin();
  BurstSpec burst;
  burst.frameCount = 2;
  burst.lockExposure = true;
  const NodeId node = FirstNode();
  ASSERT_TRUE(FireBurst(node, burst).ok());
  ASSERT_EQ(manager->Candidates(node).value.size(), 2u);

  ASSERT_TRUE(manager->ArmBurst(node, burst).ok());
  camera->FailUnlock(true);
  EXPECT_EQ(manager->RequestRetake(node, true).code, StatusCode::CameraUnavailable);
  EXPECT_EQ(manager->Candidates(node).value.size(), 2u)
      << "the evidence was discarded by a retake that reported failure";

  // And the second attempt does what was asked, because the burst itself is already gone.
  camera->FailUnlock(false);
  EXPECT_TRUE(manager->RequestRetake(node, true).ok());
  EXPECT_TRUE(manager->Candidates(node).value.empty());
}

TEST_F(CaptureSession, CandidatesAccumulateAcrossBursts) {
  // A retake adds evidence rather than replacing it, so the pool has to grow.
  Begin();
  BurstSpec burst;
  burst.frameCount = 2;
  const NodeId node = FirstNode();
  ASSERT_TRUE(FireBurst(node, burst).ok());
  ASSERT_TRUE(FireBurst(node, burst).ok());
  auto candidates = manager->Candidates(node);
  ASSERT_TRUE(candidates.ok());
  EXPECT_EQ(candidates.value.size(), 4u);
}

TEST_F(CaptureSession, RetakeKeepsExistingEvidenceByDefault) {
  Begin();
  BurstSpec burst;
  burst.frameCount = 2;
  const NodeId node = FirstNode();
  ASSERT_TRUE(FireBurst(node, burst).ok());
  ASSERT_TRUE(manager->RequestRetake(node, /*replace=*/false).ok());
  EXPECT_EQ(manager->Candidates(node).value.size(), 2u);
}

TEST_F(CaptureSession, RetakeCanDiscardWhenAskedTo) {
  // Both behaviours are real: a ghosted cell may be worth re-shooting from scratch, while a
  // blurred one is worth adding to.
  Begin();
  BurstSpec burst;
  burst.frameCount = 2;
  const NodeId node = FirstNode();
  ASSERT_TRUE(FireBurst(node, burst).ok());
  ASSERT_TRUE(manager->RequestRetake(node, /*replace=*/true).ok());
  EXPECT_TRUE(manager->Candidates(node).value.empty());
}

// The document is what a build reads (ADR 0070), so a cell emptied here and left written down would
// be built from frames the store has already forgotten — or refused for naming them.
TEST_F(CaptureSession, ADiscardingRetakeIsWrittenDown) {
  Begin();
  BurstSpec burst;
  burst.frameCount = 2;
  const NodeId node = FirstNode();
  ASSERT_TRUE(FireBurst(node, burst).ok());
  ASSERT_TRUE(manager->RequestRetake(node, /*replace=*/true).ok());
  auto written = projects->ReadDocument(kProject, kSessionDocumentKey);
  ASSERT_TRUE(written.ok());
  SessionDocument document;
  ASSERT_TRUE(DecodeSessionDocument(written.value, document));
  for (const Candidate& candidate : document.candidates) {
    EXPECT_NE(candidate.node, node) << "candidate " << candidate.id.value << " was discarded";
  }
}

TEST_F(CaptureSession, DiscardedFramesAreReleasedFromTheStore) {
  // 48 cells of bursts is roughly 15 GB. A replace-retake that leaked its old frames would run
  // the device out of memory inside one session.
  Begin();
  BurstSpec burst;
  burst.frameCount = 3;
  const NodeId node = FirstNode();
  ASSERT_TRUE(FireBurst(node, burst).ok());
  const int64_t held = store->Budget().value.heapUsedBytes;
  ASSERT_GT(held, 0);

  ASSERT_TRUE(manager->RequestRetake(node, /*replace=*/true).ok());
  EXPECT_LT(store->Budget().value.heapUsedBytes, held);
}

//
// Ranks by identity, newest first, whatever order the cell happens to be in.
//
// `ReversedQualityEngine` reverses the *current* vector, so a candidate's place moves with every
// burst. What a trim reaches for needs a candidate that stays at the bottom.
class NewestFirstQualityEngine final : public IFrameQualityEngine {
 public:
  Result<QualityScore> Score(const FrameRef&) override {
    return Ok(QualityScore{});
  }

  Result<std::vector<CandidateId>> Rank(std::span<const Candidate> candidates,
                                        const SelectionPolicy&) override {
    std::vector<CandidateId> ranked;
    ranked.reserve(candidates.size());
    for (const Candidate& candidate : candidates) ranked.push_back(candidate.id);
    std::sort(ranked.begin(), ranked.end(), [](CandidateId a, CandidateId b) {
      return a.value > b.value;
    });
    return Ok(std::move(ranked));
  }
};

// An engine that does not name every candidate it was handed.
//
// `IFrameQualityEngine::Rank` says "ranked best-first" and does not say "all of them", and
// `Reorder` has always tolerated the gap by keeping whatever the ranking left out rather than
// dropping it. What a trim does with those is the question this arrangement asks: a candidate the
// engine declined to compare is not one it called worst.
class ForgetfulQualityEngine final : public IFrameQualityEngine {
 public:
  static constexpr size_t kUnnamed = 3;

  Result<QualityScore> Score(const FrameRef&) override {
    return Ok(QualityScore{});
  }

  Result<std::vector<CandidateId>> Rank(std::span<const Candidate> candidates,
                                        const SelectionPolicy&) override {
    std::vector<CandidateId> ranked;
    ranked.reserve(candidates.size());
    for (const Candidate& candidate : candidates) ranked.push_back(candidate.id);
    std::sort(ranked.begin(), ranked.end(), [](CandidateId a, CandidateId b) {
      return a.value > b.value;
    });
    // The lowest identities go unmentioned — the first burst's frames, which a newest-first
    // ranking puts at exactly the end of the cell a trim reaches for.
    if (ranked.size() > kUnnamed) ranked.resize(ranked.size() - kUnnamed);
    else ranked.clear();
    return Ok(std::move(ranked));
  }
};

// A cell that kept every frame ever shot at it would fill the disk and the strip it is chosen from.
class CaptureSessionRetakes : public CaptureSession {
 protected:
  // Newest first, by identity rather than by position, so a candidate that ranks last stays
  // last however often the cell is reordered. Which frames a trim keeps and which it reaches for
  // is then a fact the test can state.
  NewestFirstQualityEngine newestFirst;
  ForgetfulQualityEngine forgetful;

  std::unique_ptr<CaptureSessionManager> Rebuilt() {
    return std::unique_ptr<CaptureSessionManager>(
        new CaptureSessionManager(Manager({.quality = &newestFirst})));
  }

  std::unique_ptr<CaptureSessionManager> RebuiltForgetful() {
    return std::unique_ptr<CaptureSessionManager>(
        new CaptureSessionManager(Manager({.quality = &forgetful})));
  }
};

TEST_F(CaptureSessionRetakes, ACellStopsGrowingOnceItHasEnoughToChooseFrom) {
  // Retakes are the point of the feature, so they accumulate into the same cell and the best of
  // everything shot wins. What they must not do is accumulate without end.
  auto manager = Rebuilt();
  ASSERT_TRUE(manager->Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(*manager);

  BurstSpec burst;
  burst.frameCount = 5;
  for (int retake = 0; retake < 4; ++retake) {
    ASSERT_TRUE(FireBurstOn(*manager, clock, node, burst).ok()) << "retake " << retake;
  }

  auto kept = manager->Candidates(node);
  ASSERT_TRUE(kept.ok()) << kept.status.detail;
  // The property rather than the number. What the cap is set to is the manager's business and
  // asserting the constant back at it would prove only that the constant is the constant; what
  // has to hold is that twenty frames shot at one cell do not all stay in it.
  EXPECT_LT(kept.value.size(), 20u) << "twenty frames were shot at one cell and it kept them all";
  EXPECT_GE(kept.value.size(), 5u) << "a cell has to keep enough of a burst to choose from";

  // And stops there: two more retakes must not move it, or the bound is a slower growth rather
  // than a bound.
  const size_t settled = kept.value.size();
  for (int retake = 0; retake < 2; ++retake) {
    ASSERT_TRUE(FireBurstOn(*manager, clock, node, burst).ok()) << "later retake " << retake;
  }
  EXPECT_EQ(manager->Candidates(node).value.size(), settled);
}

// The first photos of a cell stay the best of it, as where something moved through a sharp picture.
class OldestFirstQualityEngine final : public IFrameQualityEngine {
 public:
  Result<QualityScore> Score(const FrameRef&) override { return Ok(QualityScore{}); }

  Result<std::vector<CandidateId>> Rank(std::span<const Candidate> candidates,
                                        const SelectionPolicy&) override {
    std::vector<CandidateId> ranked;
    for (const Candidate& candidate : candidates) ranked.push_back(candidate.id);
    std::sort(ranked.begin(), ranked.end(),
              [](CandidateId a, CandidateId b) { return a.value < b.value; });
    return Ok(std::move(ranked));
  }
};

std::set<uint64_t> IdsOf(const std::vector<Candidate>& cell) {
  std::set<uint64_t> ids;
  for (const Candidate& candidate : cell) ids.insert(candidate.id.value);
  return ids;
}

TEST_F(CaptureSessionRetakes, ARetakeKeepsItsOwnPhotosHoweverTheyRank) {
  // Somebody who asks for a cell again wants to choose from the new ones, and the ranking does not know
  // what was wrong with the old ones.
  OldestFirstQualityEngine oldestFirst;
  CaptureSessionManager manager = Manager({.quality = &oldestFirst});
  ASSERT_TRUE(manager.Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(manager);
  BurstSpec burst;
  burst.frameCount = 5;
  ASSERT_TRUE(FireBurstOn(manager, clock, node, burst).ok());
  const CandidateId best = manager.Candidates(node).value.front().id;

  uint64_t newest = manager.Candidates(node).value.back().id.value;
  for (int retake = 0; retake < 3; ++retake) {
    ASSERT_TRUE(manager.RequestRetake(node, false).ok());
    ASSERT_TRUE(FireBurstOn(manager, clock, node, burst).ok());
    const std::vector<Candidate> cell = manager.Candidates(node).value;
    const std::set<uint64_t> kept = IdsOf(cell);
    EXPECT_EQ(cell.size(), 8u);
    for (uint64_t taken = newest + 1; taken <= newest + 5; ++taken) {
      EXPECT_TRUE(kept.contains(taken)) << "photo " << taken << " of retake " << retake;
    }
    EXPECT_EQ(cell.front().id, best) << "the best of what was there gave way";
    newest += 5;
  }
}

TEST_F(CaptureSessionRetakes, ABurstOfMoreThanACellKeepsIsCutToItsBest) {
  auto manager = Rebuilt();
  ASSERT_TRUE(manager->Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(*manager);
  BurstSpec burst;
  burst.frameCount = 10;
  ASSERT_TRUE(FireBurstOn(*manager, clock, node, burst).ok());
  EXPECT_EQ(IdsOf(manager->Candidates(node).value), (std::set<uint64_t>{3, 4, 5, 6, 7, 8, 9, 10}));
}

TEST_F(CaptureSessionRetakes, ThePhotoTheUserPickedStaysHoweverItRanks) {
  auto manager = Rebuilt();
  ASSERT_TRUE(manager->Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(*manager);
  BurstSpec burst;
  burst.frameCount = 5;
  ASSERT_TRUE(FireBurstOn(*manager, clock, node, burst).ok());
  const Candidate picked = manager->Candidates(node).value.back();
  ASSERT_TRUE(projects->WriteDocument(kProject, SelectionDocumentKey(node),
                                      std::to_string(picked.id.value)).ok());

  for (int retake = 0; retake < 3; ++retake) {
    ASSERT_TRUE(manager->RequestRetake(node, false).ok());
    ASSERT_TRUE(FireBurstOn(*manager, clock, node, burst).ok());
    const std::vector<Candidate> cell = manager->Candidates(node).value;
    EXPECT_EQ(cell.size(), 8u);
    EXPECT_TRUE(IdsOf(cell).contains(picked.id.value)) << "gone with retake " << retake;
    EXPECT_TRUE(store->ResidencyOf(picked.frame).ok());
  }
}

TEST_F(CaptureSessionRetakes, WhereThePickCannotBeReadNoPhotoGoes) {
  // It may name any of them. The next burst cuts the cell to what it keeps.
  auto manager = Rebuilt();
  ASSERT_TRUE(manager->Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(*manager);
  BurstSpec burst;
  burst.frameCount = 5;
  ASSERT_TRUE(FireBurstOn(*manager, clock, node, burst).ok());
  projects->RefuseReadsOf(SelectionDocumentKey(node), StatusCode::Internal);
  ASSERT_TRUE(FireBurstOn(*manager, clock, node, burst).ok());
  EXPECT_EQ(manager->Candidates(node).value.size(), 10u);

  projects->RefuseReadsOf("");
  ASSERT_TRUE(FireBurstOn(*manager, clock, node, burst).ok());
  EXPECT_EQ(manager->Candidates(node).value.size(), 8u);
}

TEST_F(CaptureSessionRetakes, WhatACellStopsKeepingItAlsoStopsHolding) {
  // Dropping a candidate and leaving its frame in the store would bound the list and not the disk.
  auto manager = Rebuilt();
  ASSERT_TRUE(manager->Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(*manager);

  BurstSpec burst;
  burst.frameCount = 5;
  ASSERT_TRUE(FireBurstOn(*manager, clock, node, burst).ok());
  const std::vector<Candidate> first = manager->Candidates(node).value;
  ASSERT_EQ(first.size(), 5u);

  // Every frame of the next burst outranks every frame of this one, so these are the ones
  // that go.
  ASSERT_TRUE(FireBurstOn(*manager, clock, node, burst).ok());
  auto kept = manager->Candidates(node);
  ASSERT_TRUE(kept.ok());
  ASSERT_LT(kept.value.size(), 10u) << "ten frames, and the cell dropped none of them";

  int forgotten = 0;
  for (const Candidate& was : first) {
    const bool still = std::any_of(kept.value.begin(), kept.value.end(),
                                   [&was](const Candidate& now) {
                                     return now.id.value == was.id.value;
                                   });
    if (still) continue;
    ++forgotten;
    EXPECT_EQ(store->ResidencyOf(was.frame).status.code, StatusCode::NotFound)
        << "candidate " << was.id.value << " left the cell but its frame stayed in the store";
  }
  EXPECT_EQ(static_cast<size_t>(forgotten), 10 - kept.value.size())
      << "every candidate that left the cell should have been counted here";
  EXPECT_GT(forgotten, 0) << "the arrangement dropped nothing, so it asserted nothing";
}

TEST_F(CaptureSessionRetakes, ABurstOnItsOwnIsLeftAlone) {
  // The cap is a ceiling, not a quota. A cell that has been shot once holds what it was shot.
  auto manager = Rebuilt();
  ASSERT_TRUE(manager->Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(*manager);

  BurstSpec burst;
  burst.frameCount = 5;
  ASSERT_TRUE(FireBurstOn(*manager, clock, node, burst).ok());

  EXPECT_EQ(manager->Candidates(node).value.size(), 5u);
}

TEST_F(CaptureSessionRetakes, WhatTheRankingDidNotNameIsNotWhatItCalledWorst) {
  // `Reorder` puts everything the ranking named first and appends the rest in the order it found
  // them, which leaves an unranked candidate at the bottom of the cell — indistinguishable, by
  // position alone, from one the engine judged and placed last. A trim that reads position as
  // judgement therefore ends frames the engine never compared, and ends them silently.
  //
  // So a trim forgets only what the ranking actually named. What that costs is stated rather than
  // hidden: a cell whose engine leaves candidates out can exceed the cap, which is the state
  // before ADR 0037 rather than a new one, and `Allocate`'s refusal is still underneath it.
  auto manager = RebuiltForgetful();
  ASSERT_TRUE(manager->Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(*manager);

  BurstSpec burst;
  burst.frameCount = 5;
  ASSERT_TRUE(FireBurstOn(*manager, clock, node, burst).ok());
  // The first burst's lowest identities are the ones this engine never mentions again.
  std::vector<Candidate> unnamed = manager->Candidates(node).value;
  ASSERT_EQ(unnamed.size(), 5u);
  std::sort(unnamed.begin(), unnamed.end(), [](const Candidate& a, const Candidate& b) {
    return a.id.value < b.id.value;
  });
  unnamed.resize(ForgetfulQualityEngine::kUnnamed);

  for (int retake = 0; retake < 3; ++retake) {
    ASSERT_TRUE(FireBurstOn(*manager, clock, node, burst).ok()) << "retake " << retake;
  }

  auto kept = manager->Candidates(node);
  ASSERT_TRUE(kept.ok()) << kept.status.detail;
  for (const Candidate& missed : unnamed) {
    EXPECT_TRUE(std::any_of(kept.value.begin(), kept.value.end(),
                            [&missed](const Candidate& now) {
                              return now.id.value == missed.id.value;
                            }))
        << "candidate " << missed.id.value << " was trimmed and the engine never ranked it";
    EXPECT_TRUE(store->ResidencyOf(missed.frame).ok())
        << "candidate " << missed.id.value << "'s frame was forgotten without being judged";
  }

  // And they are at the *end* of the cell, which is why keeping them costs a judged candidate
  // nothing: `Reorder` places everything the engine named first, so an unranked candidate can
  // never sit ahead of a ranked one and take its place under the cap.
  const size_t named = kept.value.size() - ForgetfulQualityEngine::kUnnamed;
  for (size_t position = 0; position < kept.value.size(); ++position) {
    const bool isUnnamed = std::any_of(unnamed.begin(), unnamed.end(),
                                       [&](const Candidate& missed) {
                                         return missed.id.value == kept.value[position].id.value;
                                       });
    EXPECT_EQ(isUnnamed, position >= named)
        << "candidate " << kept.value[position].id.value << " is at position " << position
        << ", which is the wrong side of the ranked prefix";
  }

  // And the ones it did name are still trimmed, or this passes by having switched the cap off.
  EXPECT_LT(kept.value.size(), 20u) << "twenty frames were shot at one cell and it kept them all";
  EXPECT_GT(kept.value.size(), ForgetfulQualityEngine::kUnnamed)
      << "the ranked candidates were all dropped, so the assertions above proved nothing";
}

TEST_F(CaptureSessionRetakes, ARetakeEmptiesTheCellThoughTheStoreWillNotLetAFrameGoYet) {
  // The cell is a hole again, as asked. The frame is the store's to charge for until it lets go, so
  // the manager keeps the handle and asks again. A pin is what the store refuses to forget under.
  auto manager = Rebuilt();
  ASSERT_TRUE(manager->Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(*manager);
  BurstSpec burst;
  burst.frameCount = 3;
  ASSERT_TRUE(FireBurstOn(*manager, clock, node, burst).ok());
  const FrameRef stuck = manager->Candidates(node).value.front().frame;
  ASSERT_TRUE(store->Pin(stuck).ok());

  ASSERT_TRUE(manager->RequestRetake(node, true).ok());
  EXPECT_TRUE(manager->Candidates(node).value.empty());
  ASSERT_TRUE(store->ResidencyOf(stuck).ok()) << "the arrangement let go of the pinned frame";

  ASSERT_TRUE(store->Release(stuck).ok());
  ASSERT_TRUE(manager->End().ok());
  EXPECT_EQ(store->ResidencyOf(stuck).status.code, StatusCode::NotFound);
  EXPECT_EQ(store->Budget().value.heapUsedBytes, 0);
}

TEST_F(CaptureSessionRetakes, ATrimmedFrameTheStoreWillNotLetGoOfIsForgottenLater) {
  auto manager = Rebuilt();
  ASSERT_TRUE(manager->Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(*manager);
  BurstSpec burst;
  burst.frameCount = 5;
  for (int retake = 0; retake < 2; ++retake) {
    ASSERT_TRUE(FireBurstOn(*manager, clock, node, burst).ok()) << "retake " << retake;
  }
  // The one ranked last, which is where the next trim reaches first.
  const Candidate doomed = manager->Candidates(node).value.back();
  ASSERT_TRUE(store->Pin(doomed.frame).ok());

  ASSERT_TRUE(FireBurstOn(*manager, clock, node, burst).ok());
  for (const Candidate& kept : manager->Candidates(node).value) EXPECT_NE(kept.id, doomed.id);
  ASSERT_TRUE(store->ResidencyOf(doomed.frame).ok());

  ASSERT_TRUE(store->Release(doomed.frame).ok());
  ASSERT_TRUE(FireBurstOn(*manager, clock, node, burst).ok());
  ASSERT_TRUE(manager->End().ok());
  EXPECT_EQ(store->ResidencyOf(doomed.frame).status.code, StatusCode::NotFound);
}

TEST_F(CaptureSessionRetakes, AFrameTheStoreNoLongerHasLosesItsCandidateAnyway) {
  // The other side of that refusal, and the reason it is not simply "keep it whenever `Forget`
  // says no". `NotFound` is not the store declining to let go — it is the store not holding the
  // frame at all, so there is no handle worth keeping and no bytes anyone is being charged for.
  // A candidate kept here would be a row in a strip pointing at nothing, and it would never
  // leave, because every later trim would get the same answer.
  auto manager = Rebuilt();
  ASSERT_TRUE(manager->Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(*manager);

  BurstSpec burst;
  burst.frameCount = 5;
  for (int retake = 0; retake < 2; ++retake) {
    ASSERT_TRUE(FireBurstOn(*manager, clock, node, burst).ok()) << "retake " << retake;
  }
  const std::vector<Candidate> before = manager->Candidates(node).value;
  ASSERT_FALSE(before.empty());

  // Taken out from under the manager, so its own Forget answers NotFound when the trim reaches
  // this candidate. Nothing in the core does this today; the arrangement is what makes the
  // branch reachable at all.
  const Candidate& vanished = before.back();
  ASSERT_TRUE(store->Forget(vanished.frame).ok());

  ASSERT_TRUE(FireBurstOn(*manager, clock, node, burst).ok());

  auto kept = manager->Candidates(node);
  ASSERT_TRUE(kept.ok()) << kept.status.detail;
  EXPECT_FALSE(std::any_of(kept.value.begin(), kept.value.end(), [&](const Candidate& now) {
    return now.id.value == vanished.id.value;
  })) << "a candidate whose frame the store does not have was kept as evidence";
}

//
// `Rank` is where "best" is decided (V6), and the manager already asks it on every committed
// burst — and threw the answer away, so `Candidates` handed back capture order. A review client
// showing that strip would either display frames in the order the shutter fired, which is not an
// opinion about anything, or rank them itself, which is the engine's job in the client's hands.

TEST_F(CaptureSession, CandidatesComeBackRankedRatherThanInCaptureOrder) {
  ReversedQualityEngine reversed;
  CaptureSessionManager ranked = Manager({.quality = &reversed});
  ASSERT_TRUE(ranked.Begin(kProject, Spec()).ok());
  BurstSpec burst;
  burst.frameCount = 3;
  const NodeId node = ranked.GetPlan().value.nodes.front().id;
  ASSERT_TRUE(FireBurstOn(ranked, clock, node, burst).ok());

  const std::vector<Candidate> strip = ranked.Candidates(node).value;
  ASSERT_EQ(strip.size(), 3u);
  EXPECT_GT(strip[0].id.value, strip[1].id.value);
  EXPECT_GT(strip[1].id.value, strip[2].id.value);
}

// The document keeps the ranking too, and a build depends on it: a cell nobody picked from is built
// from the first candidate the document lists for it (ADR 0070). Read back through the codec
// rather than through `Candidates`, which is the manager's memory and not what a reload has.
TEST_F(CaptureSession, TheDocumentListsACellsCandidatesRankedToo) {
  ReversedQualityEngine reversed;
  CaptureSessionManager ranked = Manager({.quality = &reversed});
  ASSERT_TRUE(ranked.Begin(kProject, Spec()).ok());
  BurstSpec burst;
  burst.frameCount = 3;
  const NodeId node = ranked.GetPlan().value.nodes.front().id;
  ASSERT_TRUE(FireBurstOn(ranked, clock, node, burst).ok());

  auto written = projects->ReadDocument(kProject, kSessionDocumentKey);
  ASSERT_TRUE(written.ok());
  SessionDocument document;
  ASSERT_TRUE(DecodeSessionDocument(written.value, document));
  std::vector<uint64_t> listed;
  for (const Candidate& candidate : document.candidates) {
    if (candidate.node == node) listed.push_back(candidate.id.value);
  }
  std::vector<uint64_t> strip;
  for (const Candidate& candidate : ranked.Candidates(node).value) {
    strip.push_back(candidate.id.value);
  }
  ASSERT_EQ(listed.size(), 3u);
  EXPECT_EQ(listed, strip);
  EXPECT_GT(listed[0], listed[2]) << "the document is in capture order, not the ranking's";
}

TEST_F(CaptureSession, ARankingThatNamesACandidateTwiceDoesNotDuplicateIt) {
  // The other way a ranking can be wrong. Keeping candidates the ranking forgot is already
  // handled; a ranking that names one twice would grow the cell instead, and a cell holding two
  // entries with the same id has two frames as far as everything downstream can tell — the strip
  // shows both in force, and cooling and forgetting each run twice over one frame.
  ReversedQualityEngine reversed;
  reversed.RepeatTheBest(true);
  CaptureSessionManager ranked = Manager({.quality = &reversed});
  ASSERT_TRUE(ranked.Begin(kProject, Spec()).ok());
  BurstSpec burst;
  burst.frameCount = 3;
  const NodeId node = ranked.GetPlan().value.nodes.front().id;
  ASSERT_TRUE(FireBurstOn(ranked, clock, node, burst).ok());

  const std::vector<Candidate> strip = ranked.Candidates(node).value;
  EXPECT_EQ(strip.size(), 3u);
  std::set<uint64_t> seen;
  for (const auto& candidate : strip) seen.insert(candidate.id.value);
  EXPECT_EQ(seen.size(), strip.size());
}

TEST_F(CaptureSession, GuidanceLeadsToACellAskedForAgainBeforeAnyOtherOpenOne) {
  RingsCoveragePlannerEngine rings;
  CaptureSessionManager capture = Manager({.planner = &rings});
  ASSERT_TRUE(capture.Begin(kProject, Spec()).ok());
  const std::vector<CoverageNode> cells = capture.GetPlan().value.nodes;
  const std::vector<NodeId> shot{cells.front().id, cells[cells.size() / 2].id, cells.back().id};
  const auto cell = [&](NodeId id) {
    return *std::find_if(cells.begin(), cells.end(), [&](const CoverageNode& one) { return one.id == id; });
  };
  const auto shoot = [&](NodeId id) {
    TurnTo(capture, *sensor, pose, cell(id).targetOrientation);
    ASSERT_TRUE(FireBurstOn(capture, clock, id, BurstSpec{}).ok());
  };
  for (const NodeId id : shot) shoot(id);

  // Looks everywhere. Inside a cell guidance names that one (ADR 0041), and elsewhere the nearest of these.
  const auto leadsTo = [&](const std::vector<NodeId>& wanted) {
    int seeking = 0;
    for (double elevation = -80.0; elevation <= 80.0; elevation += 20.0) {
      for (double azimuth = 0.0; azimuth < 360.0; azimuth += 15.0) {
        const Quat looking = FromAzimuthElevation(azimuth, elevation);
        const auto away = [&](NodeId id) {
          return AngleBetweenDirections(Direction(looking), Direction(cell(id).targetOrientation));
        };
        const auto nearer = [&](NodeId a, NodeId b) { return away(a) < away(b); };
        TurnTo(capture, *sensor, pose, looking);
        const auto guided = capture.OnMotion();
        ASSERT_TRUE(guided.ok());
        const NodeId named = guided.value.targetNode;
        if (guided.value.action != GuidanceAction::Seek) {
          EXPECT_LE(guided.value.angularErrorDeg, cell(named).acceptanceConeDeg);
          continue;
        }
        ++seeking;
        EXPECT_TRUE(std::find(wanted.begin(), wanted.end(), named) != wanted.end()) << "cell " << named.value;
        EXPECT_NEAR(away(named), away(*std::min_element(wanted.begin(), wanted.end(), nearer)), 1e-12);
        for (const CoverageNode& one : cells) {
          EXPECT_GT(AngleBetweenDirections(Direction(looking), Direction(one.targetOrientation)) * 180.0
                        / std::numbers::pi,
                    one.acceptanceConeDeg);
        }
      }
    }
    EXPECT_GT(seeking, 100);
  };

  std::vector<NodeId> open;
  for (const CoverageNode& one : cells) {
    if (std::find(shot.begin(), shot.end(), one.id) == shot.end()) open.push_back(one.id);
  }
  leadsTo(open);
  ASSERT_TRUE(capture.RequestRetake(shot[0], false).ok());
  leadsTo({shot[0]});
  ASSERT_TRUE(capture.RequestRetake(shot[2], false).ok());
  leadsTo({shot[0], shot[2]});
  shoot(shot[0]);
  leadsTo({shot[2]});
  shoot(shot[2]);
  leadsTo(open);
}

TEST_F(CaptureSession, ABurstDuringARetakeStillFillsTheOpenCellThePhoneIsAimedAt) {
  RingsCoveragePlannerEngine rings;
  CaptureSessionManager capture = Manager({.planner = &rings});
  ASSERT_TRUE(capture.Begin(kProject, Spec()).ok());
  const std::vector<CoverageNode> cells = capture.GetPlan().value.nodes;
  TurnTo(capture, *sensor, pose, cells[0].targetOrientation);
  ASSERT_TRUE(FireBurstOn(capture, clock, cells[0].id, BurstSpec{}).ok());
  ASSERT_TRUE(capture.RequestRetake(cells[0].id, false).ok());

  TurnTo(capture, *sensor, pose, cells[1].targetOrientation);
  EXPECT_EQ(capture.OnMotion().value.action, GuidanceAction::HoldStill);
  EXPECT_EQ(AimedNode(capture), cells[1].id);
  EXPECT_FALSE(capture.ArmBurst(cells[0].id, BurstSpec{}).ok());
  ASSERT_TRUE(FireBurstOn(capture, clock, cells[1].id, BurstSpec{}).ok());
  EXPECT_EQ(capture.Coverage().value.nodesSatisfied, 1) << "the retake is still to be made";
}

}  // namespace
}  // namespace sphanorama
