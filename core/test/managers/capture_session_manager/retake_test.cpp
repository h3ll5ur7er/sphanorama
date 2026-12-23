#include "managers/capture_session_manager/capture_rig.h"

#include <algorithm>
#include <memory>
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
  ASSERT_TRUE(manager->OnMotion({}).ok());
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
// `ReversedQualityEngine` reverses the *current* vector, so a candidate's place oscillates as the
// cell is reordered — an offered frame sank to the back after one burst and came back to the
// middle after the next. That is fine for asserting that ranking happened and useless for
// asserting what a trim reaches for, which needs a candidate to stay at the bottom.
class NewestFirstQualityEngine final : public IFrameQualityEngine {
 public:
  Result<QualityScore> Score(const FrameRef&, const PoseSample&, const NodeContext&) override {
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

  Result<QualityScore> Score(const FrameRef&, const PoseSample&, const NodeContext&) override {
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

// A cell that keeps every frame ever shot at it is a cell that cannot be ranked: scoring reads
// every candidate's pixels, so ranking faults the whole accumulated set back into the heap at
// once. On an iPhone that arrived as 25 candidates of 1280x960x4 — 123 MB against a 128 MB
// ceiling — after five bursts landed on one cell.
class CaptureSessionRetakes : public CaptureSession {
 protected:
  // Newest first, by identity rather than by position, so a candidate that ranks last stays
  // last however often the cell is reordered. Which frames a trim keeps and which it reaches for
  // is then a fact the test can state.
  NewestFirstQualityEngine newestFirst;
  ForgetfulQualityEngine forgetful;

  std::unique_ptr<CaptureSessionManager> Rebuilt() {
    return std::make_unique<CaptureSessionManager>(planner, pose, newestFirst, preview, *camera,
                                                   *sensor, *store, *projects, clock);
  }

  std::unique_ptr<CaptureSessionManager> RebuiltForgetful() {
    return std::make_unique<CaptureSessionManager>(planner, pose, forgetful, preview, *camera,
                                                   *sensor, *store, *projects, clock);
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

TEST_F(CaptureSessionRetakes, WhatACellStopsKeepingItAlsoStopsHolding) {
  // The half that matters. Dropping a candidate from the vector and leaving its frame in the
  // store would bound the paperwork and not the memory, which is the entire complaint: the
  // pixels are what the ranking faults back in.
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

TEST_F(CaptureSessionRetakes, TheCapCountsFramesRatherThanOwnership) {
  // What the cap bounds is how many frames a ranking faults back into the heap, and `Rank` reads
  // every candidate's pixels regardless of who allocated them. So a frame the caller offered
  // takes a place under the cap like any other — it is not forgotten, because it is not this
  // manager's to end, but it does not come free either.
  //
  // Stated as a comparison rather than against the constant: what has to hold is that offering a
  // frame into a cell already at the cap does not make the cell bigger.
  auto manager = Rebuilt();
  ASSERT_TRUE(manager->Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(*manager);

  BurstSpec burst;
  burst.frameCount = 5;
  for (int retake = 0; retake < 3; ++retake) {
    ASSERT_TRUE(FireBurstOn(*manager, clock, node, burst).ok()) << "retake " << retake;
  }
  const std::vector<Candidate> atTheCap = manager->Candidates(node).value;
  ASSERT_LT(atTheCap.size(), 15u) << "the cell never reached the cap, so this asserts nothing";

  // Offered last, so it takes the highest identity and this engine ranks it first — the position
  // where a slot is actually contested.
  auto imported = store->Allocate(32, 24, PixelFormat::RGBA8);
  ASSERT_TRUE(imported.ok());
  ASSERT_EQ(manager->OfferFrame(node, imported.value, PoseSample{}).value, FrameVerdict::Accepted);

  auto kept = manager->Candidates(node);
  ASSERT_TRUE(kept.ok()) << kept.status.detail;
  EXPECT_EQ(kept.value.size(), atTheCap.size())
      << "the offered frame was added on top of the cap rather than taking a place under it";
  EXPECT_TRUE(std::any_of(kept.value.begin(), kept.value.end(), [&](const Candidate& candidate) {
    return candidate.frame.id.value == imported.value.id.value;
  })) << "the offered frame is what should have survived";

  // And the burst candidate it displaced left properly: dropped from the cell and its frame
  // forgotten, which is the same treatment any other surplus gets.
  int displaced = 0;
  for (const Candidate& was : atTheCap) {
    const bool still = std::any_of(kept.value.begin(), kept.value.end(),
                                   [&was](const Candidate& now) {
                                     return now.id.value == was.id.value;
                                   });
    if (still) continue;
    ++displaced;
    EXPECT_EQ(store->ResidencyOf(was.frame).status.code, StatusCode::NotFound)
        << "candidate " << was.id.value << " left the cell but its frame stayed in the store";
  }
  EXPECT_EQ(displaced, 1) << "exactly one candidate should have made room for the offered frame";
}

TEST_F(CaptureSessionRetakes, ADiscardedFrameTheStoreWouldNotLetGoOfKeepsItsCandidateToo) {
  // The same rule as the trim below, in the other place that forgets. `Discard` — which is what a
  // replacing retake runs — called `Forget` and threw the status away, then cleared the vector.
  // A refused `Forget` leaves the entry in place and goes on charging the budget, so clearing the
  // cell dropped the last handle to bytes the store was still accounting for: an orphan nothing
  // can name, free, checkpoint or resume.
  //
  // Arranged with a pin, which is `Forget`'s own documented refusal: `Pin` promises its span until
  // `Release`, so the store will not erase the entry underneath one. An earlier version of this
  // comment blamed `OpfsSpillSink::Drop` and was wrong on both platforms — the browser host's
  // `drop` answers true on every path, and natively `Forget` reaches no sink at all. `Discard`
  // retracted that sentence in round 4 and this one kept it, which is the same failure this
  // branch keeps producing: the correction reached the code and not the test beside it.
  auto manager = Rebuilt();
  ASSERT_TRUE(manager->Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(*manager);

  BurstSpec burst;
  burst.frameCount = 3;
  ASSERT_TRUE(FireBurstOn(*manager, clock, node, burst).ok());
  const std::vector<Candidate> before = manager->Candidates(node).value;
  ASSERT_FALSE(before.empty());

  // Pinned, which is the store's own documented refusal: `Pin` promises its span until `Release`,
  // so erasing the entry underneath it would be a use-after-free.
  const Candidate& stuck = before.front();
  ASSERT_TRUE(store->Pin(stuck.frame).ok());

  ASSERT_TRUE(manager->RequestRetake(node, true).ok());

  auto kept = manager->Candidates(node);
  ASSERT_TRUE(kept.ok()) << kept.status.detail;
  EXPECT_TRUE(std::any_of(kept.value.begin(), kept.value.end(), [&](const Candidate& now) {
    return now.id.value == stuck.id.value;
  })) << "a discarded candidate was dropped although its frame could not be forgotten, so the "
         "bytes are charged to a capture with no handle left to them";
  EXPECT_TRUE(store->ResidencyOf(stuck.frame).ok())
      << "the store should still be holding the frame it refused to let go of";

  // And everything it *could* forget is gone, so this is a rule about refusals rather than a
  // retake that stopped discarding.
  EXPECT_EQ(kept.value.size(), 1u)
      << "the candidates whose frames were forgotten should have left the cell";

  // Still the manager's, which is the half that makes keeping it worth anything — and the half a
  // reviewer found unpinned: dropping only the `continue`, so a kept candidate loses its
  // `burst_owned_` entry, passed the whole suite. Ownership is what `Checkpoint` writes down,
  // what `Cool` demotes and what `Trim` counts against the cap, so a frame kept without it is
  // the orphan this test is about, deferred to the next reload rather than avoided.
  //
  // Read through the document, because that is where the loss shows: `Checkpoint` writes only
  // candidates this session owns.
  ASSERT_TRUE(manager->End().ok());
  auto document = projects->ReadDocument(kProject, "session");
  ASSERT_TRUE(document.ok()) << document.status.detail;
  int candidateLines = 0;
  std::istringstream lines(document.value);
  for (std::string line; std::getline(lines, line);) {
    if (line.rfind("candidate ", 0) == 0) ++candidateLines;
  }
  EXPECT_EQ(candidateLines, 1)
      << "the kept candidate was not checkpointed, so the frame it holds is one no later session "
         "can name, cool, trim or free";
}

TEST_F(CaptureSessionRetakes, AStuckCandidateLeavesOnTheRetakeAfterTheStoreLetsGo) {
  // "The cell stays covered until a later retake succeeds" is what the contract promises, and a
  // reviewer found nothing testing the second half: a `Discard` that kept a stuck candidate and
  // never tried it again passed the whole suite. That is not a smaller bug than the orphan — it
  // is the ADR 0044 dead end by another door, a cell permanently covered, never a hole again, so
  // the dwell can never mature on it and its frame is never freed.
  auto manager = Rebuilt();
  ASSERT_TRUE(manager->Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(*manager);

  BurstSpec burst;
  burst.frameCount = 3;
  ASSERT_TRUE(FireBurstOn(*manager, clock, node, burst).ok());
  const Candidate stuck = manager->Candidates(node).value.front();
  ASSERT_TRUE(store->Pin(stuck.frame).ok());

  ASSERT_TRUE(manager->RequestRetake(node, true).ok());
  ASSERT_EQ(manager->Candidates(node).value.size(), 1u) << "the fixture expects one left behind";

  // The pin goes — the caller finished reading, the burst that held it ended — and the next
  // retake is the one that has to notice.
  ASSERT_TRUE(store->Release(stuck.frame).ok());
  ASSERT_TRUE(manager->RequestRetake(node, true).ok());

  EXPECT_TRUE(manager->Candidates(node).value.empty())
      << "a candidate the store would now let go of was still being kept, so the cell is covered "
         "for the life of the session and nothing can ever re-shoot it";
  EXPECT_EQ(store->ResidencyOf(stuck.frame).status.code, StatusCode::NotFound)
      << "the frame outlived the candidate that named it";
}

TEST_F(CaptureSessionRetakes, AFrameTheStoreWouldNotLetGoOfKeepsItsCandidate) {
  // `Forget` can refuse, and when it does the entry stays and the budget goes on accounting for
  // it — the store says so itself, because its callers are expected to still hold the frame.
  // Dropping the candidate anyway would throw away the last handle to bytes the store is still
  // charging for: an orphan nothing can name, free, checkpoint or resume. So a trim that cannot
  // end a frame keeps the candidate instead, and the next one tries again.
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

  // The one ranked last, which is where the next trim reaches first. Pinned, which is the
  // store's own documented refusal: Pin promises its span until Release, so erasing the entry
  // underneath it would be a use-after-free.
  const Candidate& doomed = before.back();
  ASSERT_TRUE(store->Pin(doomed.frame).ok());

  ASSERT_TRUE(FireBurstOn(*manager, clock, node, burst).ok());

  auto kept = manager->Candidates(node);
  ASSERT_TRUE(kept.ok()) << kept.status.detail;
  EXPECT_TRUE(std::any_of(kept.value.begin(), kept.value.end(), [&](const Candidate& now) {
    return now.id.value == doomed.id.value;
  })) << "the candidate was dropped although its frame could not be forgotten";
  EXPECT_TRUE(store->ResidencyOf(doomed.frame).ok())
      << "the store should still be holding the frame it refused to let go of";

  // And once the pin is gone the next trim finishes the job, so this is a retry rather than a
  // candidate that has become permanent.
  ASSERT_TRUE(store->Release(doomed.frame).ok());
  ASSERT_TRUE(FireBurstOn(*manager, clock, node, burst).ok());
  auto after = manager->Candidates(node);
  ASSERT_TRUE(after.ok());
  EXPECT_FALSE(std::any_of(after.value.begin(), after.value.end(), [&](const Candidate& now) {
    return now.id.value == doomed.id.value;
  })) << "the candidate outlived the refusal that saved it";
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

TEST_F(CaptureSessionRetakes, AFrameSomebodyElseOwnsIsNeverTrimmed) {
  // `Cool` already refuses to touch an offered frame, because changing the residency of a
  // borrowed handle is a surprise the borrower cannot expect. Forgetting one outright is the
  // same mistake with nothing left to recover — the caller still holds the handle, and the
  // bytes under it would be gone.
  auto manager = Rebuilt();
  ASSERT_TRUE(manager->Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(*manager);

  auto imported = store->Allocate(32, 24, PixelFormat::RGBA8);
  ASSERT_TRUE(imported.ok());
  ASSERT_EQ(manager->OfferFrame(node, imported.value, PoseSample{}).value, FrameVerdict::Accepted);

  // Offered first, so it has the lowest identity and every burst frame outranks it for good.
  // It sits at the bottom of the cell, which is exactly where a trim reaches — and the only
  // thing that saves it is that this manager did not take it.
  BurstSpec burst;
  burst.frameCount = 5;
  for (int retake = 0; retake < 3; ++retake) {
    ASSERT_TRUE(FireBurstOn(*manager, clock, node, burst).ok()) << "retake " << retake;
  }

  auto kept = manager->Candidates(node);
  ASSERT_TRUE(kept.ok());
  EXPECT_TRUE(std::any_of(kept.value.begin(), kept.value.end(), [&](const Candidate& candidate) {
    return candidate.frame.id.value == imported.value.id.value;
  })) << "the offered frame was trimmed out of the cell";
  EXPECT_TRUE(store->ResidencyOf(imported.value).ok())
      << "the caller's frame was forgotten out from under it";
}

//
// `Rank` is where "best" is decided (V6), and the manager already asks it on every committed
// burst — and threw the answer away, so `Candidates` handed back capture order. A review client
// showing that strip would either display frames in the order the shutter fired, which is not an
// opinion about anything, or rank them itself, which is the engine's job in the client's hands.

TEST_F(CaptureSession, CandidatesComeBackRankedRatherThanInCaptureOrder) {
  ReversedQualityEngine reversed;
  CaptureSessionManager ranked(planner, pose, reversed, preview, *camera, *sensor, *store,
                               *projects, clock);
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
  CaptureSessionManager ranked(planner, pose, reversed, preview, *camera, *sensor, *store,
                               *projects, clock);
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
  CaptureSessionManager ranked(planner, pose, reversed, preview, *camera, *sensor, *store,
                               *projects, clock);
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

}  // namespace
}  // namespace sphanorama
