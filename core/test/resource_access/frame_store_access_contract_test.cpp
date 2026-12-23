// The frame-store contract, as a suite that runs against every implementation.
//
// Only the in-memory store is listed today. When the OPFS-backed browser store arrives it joins
// the type list below, and the property that matters — that all implementations agree — is
// checked by construction rather than by reading two files side by side.
#include <gtest/gtest.h>

#include <algorithm>
#include <memory>

#include "sphanorama/resource_access/frame_store_access.h"
#include "support/frame_store_factory.h"

namespace sphanorama {
namespace {

template <typename Factory>
class FrameStoreAccessContract : public ::testing::Test {
 protected:
  // Declared before the store, so it outlives it: the store holds a pointer, not ownership, and
  // member destruction runs in reverse.
  typename Factory::Sink sink;
  decltype(Factory::Create(nullptr)) store = Factory::Create(&sink);

  FrameRef Allocate(int32_t w = 4, int32_t h = 4) {
    auto r = store->Allocate(w, h, PixelFormat::RGBA8);
    EXPECT_TRUE(r.ok()) << r.status.detail;
    return r.value;
  }

  void Fill(const FrameRef& frame, uint8_t value) {
    auto pinned = store->Pin(frame);
    ASSERT_TRUE(pinned.ok()) << pinned.status.detail;
    std::fill(pinned.value.begin(), pinned.value.end(), value);
    ASSERT_TRUE(store->Release(frame).ok());
  }

  uint8_t FirstByte(const FrameRef& frame) {
    auto pinned = store->Pin(frame);
    EXPECT_TRUE(pinned.ok()) << pinned.status.detail;
    const uint8_t value = pinned.value.empty() ? 0 : pinned.value[0];
    EXPECT_TRUE(store->Release(frame).ok());
    return value;
  }
};

using Implementations = ::testing::Types<MemoryFrameStoreAccessFactory>;
TYPED_TEST_SUITE(FrameStoreAccessContract, Implementations);

TYPED_TEST(FrameStoreAccessContract, AllocateReturnsAFrameMatchingTheRequest) {
  const FrameRef frame = this->Allocate(8, 5);
  EXPECT_EQ(frame.width, 8);
  EXPECT_EQ(frame.height, 5);
  EXPECT_EQ(frame.format, PixelFormat::RGBA8);
  EXPECT_TRUE(frame.id.valid());
}

TYPED_TEST(FrameStoreAccessContract, EachAllocationGetsItsOwnIdentity) {
  EXPECT_NE(this->Allocate().id.value, this->Allocate().id.value);
}

TYPED_TEST(FrameStoreAccessContract, PinYieldsEnoughBytesForTheFrame) {
  const FrameRef frame = this->Allocate(4, 4);
  auto pinned = this->store->Pin(frame);
  ASSERT_TRUE(pinned.ok());
  EXPECT_GE(pinned.value.size(), 4u * 4u * 4u);
  EXPECT_TRUE(this->store->Release(frame).ok());
}

TYPED_TEST(FrameStoreAccessContract, WritesSurviveAReleaseAndRepin) {
  const FrameRef frame = this->Allocate();
  this->Fill(frame, 0xAB);
  EXPECT_EQ(this->FirstByte(frame), 0xAB);
}

TYPED_TEST(FrameStoreAccessContract, PinFaultsASpilledFrameBackIn) {
  // The whole point of spilling: a burst rests on disk and comes back byte-identical when the
  // build finally needs it. If this ever fails, retakes silently rebuild from corrupted input.
  const FrameRef frame = this->Allocate();
  this->Fill(frame, 0x5C);
  ASSERT_TRUE(this->store->Demote(frame, Residency::Spilled).ok());
  EXPECT_EQ(this->FirstByte(frame), 0x5C);
}

TYPED_TEST(FrameStoreAccessContract, HasIsWhetherTheBytesCanBeReadBack) {
  const FrameRef frame = this->Allocate();
  EXPECT_TRUE(this->store->Has(frame).value) << "in memory";
  ASSERT_TRUE(this->store->Demote(frame, Residency::Spilled).ok());
  EXPECT_TRUE(this->store->Has(frame).value) << "in the tier";

  ASSERT_TRUE(this->sink.Drop(frame.id.value).ok());
  const Result<bool> lost = this->store->Has(frame);
  ASSERT_TRUE(lost.ok());
  EXPECT_FALSE(lost.value) << "the tier has lost it";

  const std::vector<uint8_t> half(4 * 4 * 4 / 2);
  ASSERT_TRUE(this->sink.Write(frame.id.value, half).ok());
  EXPECT_FALSE(this->store->Has(frame).value) << "half a frame is not one";

  FrameRef stranger = frame;
  stranger.id = FrameId{999};
  EXPECT_FALSE(this->store->Has(stranger).value) << "never heard of";
}

TYPED_TEST(FrameStoreAccessContract, ATierThatCannotSayWhatItHoldsIsNotReadAsHavingLostIt) {
  // "No" makes a resume give the cell up and capture it again, so a tier that cannot answer has to
  // be told apart from one that has looked.
  const FrameRef frame = this->Allocate();
  this->sink.FailHas(true);
  EXPECT_TRUE(this->store->Has(frame).value) << "in memory, so the tier is not asked";
  ASSERT_TRUE(this->store->Demote(frame, Residency::Spilled).ok());
  EXPECT_EQ(this->store->Has(frame).status.code, StatusCode::Unsupported);
}

TYPED_TEST(FrameStoreAccessContract, FaultingInIsRefusedWhenTheHeapHasNoRoomLeft) {
  // Spilling frees budget, and something else takes it. Promoting on Pin without re-checking the
  // ceiling is how a store that models mobile memory pressure quietly stops modelling it: the
  // manager tests keep passing while the phone is over its budget.
  const FrameRef spilled = this->Allocate();
  ASSERT_TRUE(this->store->Demote(spilled, Residency::Spilled).ok());

  auto budget = this->store->Budget();
  ASSERT_TRUE(budget.ok());
  std::vector<FrameRef> hogs;
  while (true) {
    auto more = this->store->Allocate(4, 4, PixelFormat::RGBA8);
    if (!more.ok()) break;
    hogs.push_back(more.value);
  }

  EXPECT_EQ(this->store->Pin(spilled).status.code, StatusCode::FrameStoreExhausted);
  auto after = this->store->Budget();
  ASSERT_TRUE(after.ok());
  EXPECT_LE(after.value.heapUsedBytes, after.value.heapCeilingBytes);
}

TYPED_TEST(FrameStoreAccessContract, AFrameWhoseReleaseWasRefusedCanStillBeForgotten) {
  // The other side of the rule above, and the one a recovery path depends on. `Release` refuses a
  // frame that is *not* pinned; `Forget` refuses one that *is*. The two conditions are disjoint, so
  // the `Forget` that follows a refused `Release` — which is how `BrowserCameraAccess` and the
  // registration engine's rollback both unwind — frees the bytes rather than bouncing off the same
  // state twice.
  //
  // Written because a reviewer read it the other way round, as a recovery guaranteed to be a no-op
  // that orphans the allocation. That would be a real leak if it were true, and nothing in the suite
  // said which way it went.
  const FrameRef frame = this->Allocate();
  EXPECT_EQ(this->store->Release(frame).code, StatusCode::FailedPrecondition)
      << "a frame nobody pinned cannot be released";

  auto budgetBefore = this->store->Budget();
  ASSERT_TRUE(budgetBefore.ok());
  EXPECT_GT(budgetBefore.value.heapUsedBytes, 0) << "the bytes are still charged at this point";

  EXPECT_TRUE(this->store->Forget(frame).ok())
      << "the refused Release left the frame unpinned, which is exactly what Forget requires";
  EXPECT_EQ(this->store->ResidencyOf(frame).status.code, StatusCode::NotFound);
  auto budgetAfter = this->store->Budget();
  ASSERT_TRUE(budgetAfter.ok());
  EXPECT_LT(budgetAfter.value.heapUsedBytes, budgetBefore.value.heapUsedBytes)
      << "the bytes were not given back, so the recovery really was a no-op";
}

TYPED_TEST(FrameStoreAccessContract, ForgettingAPinnedFrameIsRefused) {
  // Pin hands out a span and promises it stays valid until Release. Forget erasing the entry
  // underneath that promise is a use-after-free for whoever is still holding the span — and the
  // manager's rollback paths call Forget on frames it may not have released yet, so this is a
  // lifetime rule every implementation has to keep, not a detail of one.
  const FrameRef frame = this->Allocate();
  auto pinned = this->store->Pin(frame);
  ASSERT_TRUE(pinned.ok());

  EXPECT_EQ(this->store->Forget(frame).code, StatusCode::FailedPrecondition);
  // Still there, and still the same bytes: a refused Forget must not half-destroy anything.
  EXPECT_TRUE(this->store->ResidencyOf(frame).ok());

  ASSERT_TRUE(this->store->Release(frame).ok());
  EXPECT_TRUE(this->store->Forget(frame).ok());
}

TYPED_TEST(FrameStoreAccessContract, DemotingAPinnedFrameIsRefused) {
  // Pin's promise again: a spill frees the buffer, and whoever holds the span would read freed memory.
  const FrameRef frame = this->Allocate();
  auto pinned = this->store->Pin(frame);
  ASSERT_TRUE(pinned.ok());
  std::fill(pinned.value.begin(), pinned.value.end(), uint8_t{0x42});

  EXPECT_EQ(this->store->Demote(frame, Residency::Spilled).code, StatusCode::FailedPrecondition);
  EXPECT_EQ(this->store->Demote(frame, Residency::HeapEncoded).code,
            StatusCode::FailedPrecondition);
  EXPECT_EQ(this->store->ResidencyOf(frame).value, Residency::HeapPinned);
  EXPECT_EQ(this->sink.Writes(), 0);

  ASSERT_TRUE(this->store->Release(frame).ok());
  EXPECT_TRUE(this->store->Demote(frame, Residency::Spilled).ok());
  EXPECT_EQ(this->FirstByte(frame), 0x42);
}

TYPED_TEST(FrameStoreAccessContract, AdoptsAFrameSpilledByAStoreThatIsGone) {
  // The reload. A capture's frames end up in the sink when their cell is committed (ADR 0023),
  // and the store that put them there dies with the tab — so the only thing left naming them is
  // the session document, and coming back means handing those names to a store that never
  // allocated them.
  auto frame = this->Allocate();
  this->Fill(frame, 0xAB);
  ASSERT_TRUE(this->store->Demote(frame, Residency::Spilled).ok());

  std::unique_ptr<IFrameStoreAccess> revived = TypeParam::Create(&this->sink);
  ASSERT_TRUE(revived->Adopt(frame).ok());

  // Spilled, not resident: adopting is a promise about where the bytes are, and a store that
  // called them heap-resident would be charging a budget for memory it does not hold.
  auto residency = revived->ResidencyOf(frame);
  ASSERT_TRUE(residency.ok()) << residency.status.detail;
  EXPECT_EQ(residency.value, Residency::Spilled);

  auto pinned = revived->Pin(frame);
  ASSERT_TRUE(pinned.ok()) << pinned.status.detail;
  ASSERT_FALSE(pinned.value.empty());
  EXPECT_EQ(pinned.value[0], 0xAB);
  EXPECT_TRUE(revived->Release(frame).ok());
}

TYPED_TEST(FrameStoreAccessContract, AdoptingAnIdentityThatIsNotOneIsRefused) {
  // Zero is not an identity: `Id::valid()` is `value != 0`, and every counter here starts at 1.
  // A store that took one would hold an entry nothing can legitimately name, and step its own
  // counter from a number that should never have existed — after which every later question
  // about what it holds has a wrong answer in it.
  auto frame = this->Allocate();
  this->Fill(frame, 0x11);
  ASSERT_TRUE(this->store->Demote(frame, Residency::Spilled).ok());

  std::unique_ptr<IFrameStoreAccess> revived = TypeParam::Create(&this->sink);

  FrameRef nameless = frame;
  nameless.id = FrameId{0};
  EXPECT_EQ(revived->Adopt(nameless).code, StatusCode::InvalidArgument);

  FrameRef bufferless = frame;
  bufferless.buffer = BufferId{0};
  EXPECT_EQ(revived->Adopt(bufferless).code, StatusCode::InvalidArgument);

  // And the refusals left nothing behind: the real frame still adopts.
  EXPECT_TRUE(revived->Adopt(frame).ok());
}

TYPED_TEST(FrameStoreAccessContract, AdoptingAFrameThatCouldNeverBePinnedIsRefused) {
  // The geometry comes out of a document, which can be damaged. What `Allocate` would not make has no
  // copy in the tier, and taking it would leave the failure to the first `Pin`.
  FrameRef frame;
  frame.id = FrameId{7};
  frame.buffer = BufferId{7};
  frame.format = PixelFormat::RGBA8;
  const auto adopting = [&](int32_t width, int32_t height) {
    frame.width = width;
    frame.height = height;
    return this->store->Adopt(frame).code;
  };

  EXPECT_EQ(adopting(2147483646, 1073741825), StatusCode::InvalidArgument)
      << "eight bytes short of the largest int64";
  EXPECT_EQ(adopting(600'000'000, 1), StatusCode::InvalidArgument) << "a row past int32";
  const int64_t ceiling = this->store->Budget().value.heapCeilingBytes;
  const auto rows = static_cast<int32_t>(ceiling / (256 * 4));
  EXPECT_EQ(adopting(256, rows + 1), StatusCode::FrameStoreExhausted) << "more than the whole heap";
  EXPECT_EQ(this->store->Budget().value.spilledBytes, 0) << "a refused frame was counted";

  EXPECT_EQ(adopting(256, rows), StatusCode::Ok) << "exactly the heap can be pinned in an empty one";
}

TYPED_TEST(FrameStoreAccessContract, AdoptingAnIdentityTheCounterCannotStepPastIsRefused) {
  // The counter steps past what is adopted. At the top it would wrap and issue the capture's own
  // frames again, and past 2^53 the browser's tier cannot tell two identities apart.
  FrameRef frame = this->Allocate();
  const uint64_t issued = frame.id.value;
  for (const uint64_t id : {uint64_t{1} << 52, (uint64_t{1} << 53) + 1, ~uint64_t{0}}) {
    frame.id = FrameId{id};
    EXPECT_EQ(this->store->Adopt(frame).code, StatusCode::InvalidArgument) << id;
  }
  EXPECT_EQ(this->Allocate().id.value, issued + 1) << "a refused identity moved the counter";

  frame.id = FrameId{(uint64_t{1} << 52) - 1};
  EXPECT_TRUE(this->store->Adopt(frame).ok()) << "the last one with headroom";
  EXPECT_EQ(this->Allocate().id.value, uint64_t{1} << 52);
}

TYPED_TEST(FrameStoreAccessContract, AdoptingOverALiveFrameIsRefused) {
  // Two *different* frames under one identity is a store that hands the wrong pixels to whoever
  // asks second. This one is resident and was allocated here; the document's frame of the same
  // name is somebody else's.
  auto frame = this->Allocate();
  EXPECT_FALSE(this->store->Adopt(frame).ok());
}

TYPED_TEST(FrameStoreAccessContract, AdoptingTheSameSpilledFrameTwiceIsAccepted) {
  // A restore that failed partway has already taken frames back, and undoing that means
  // forgetting them — which takes the sink's copy of the capture with it. So the second attempt
  // asks for the same identities, and being refused there is the difference between a retry that
  // works and a capture nobody can ever open again.
  auto frame = this->Allocate();
  this->Fill(frame, 0x5c);
  ASSERT_TRUE(this->store->Demote(frame, Residency::Spilled).ok());

  std::unique_ptr<IFrameStoreAccess> revived = TypeParam::Create(&this->sink);
  ASSERT_TRUE(revived->Adopt(frame).ok());
  EXPECT_TRUE(revived->Adopt(frame).ok());

  // And it is still the frame it was, not an empty one wearing its name.
  auto pinned = revived->Pin(frame);
  ASSERT_TRUE(pinned.ok()) << pinned.status.detail;
  EXPECT_EQ(pinned.value[0], 0x5c);
  EXPECT_TRUE(revived->Release(frame).ok());
}

TYPED_TEST(FrameStoreAccessContract, AnAdoptedIdentityIsNeverHandedOutAgain) {
  // A resumed session keeps capturing, and its new frames come from the same counter that issued
  // the restored ones. A store that started again from where it left off would collide with the
  // document it had just been handed.
  // Exactly the identity this store would issue next, which is the collision that actually
  // happens: the document was written by a store that counted the same way from the same start.
  FrameRef restored = this->Allocate();
  restored.id = FrameId{restored.id.value + 1};
  restored.buffer = BufferId{restored.id.value};
  ASSERT_TRUE(this->store->Adopt(restored).ok());

  for (int i = 0; i < 3; ++i) {
    EXPECT_NE(this->Allocate().id.value, restored.id.value) << "allocation " << i;
  }
}

TYPED_TEST(FrameStoreAccessContract, ClearEmptiesTheStore) {
  // Frame identities restart at 1 in every process, and the spill tier outlives the process
  // (ADR 0030). A new capture therefore writes over the frames an older session document still
  // names unless something empties the tier first, and this is that something.
  const FrameRef heap = this->Allocate();
  const FrameRef spilled = this->Allocate();
  ASSERT_TRUE(this->store->Demote(spilled, Residency::Spilled).ok());

  ASSERT_TRUE(this->store->Clear().ok());

  EXPECT_EQ(this->store->ResidencyOf(heap).status.code, StatusCode::NotFound);
  EXPECT_EQ(this->store->ResidencyOf(spilled).status.code, StatusCode::NotFound);

  auto budget = this->store->Budget();
  ASSERT_TRUE(budget.ok());
  EXPECT_EQ(budget.value.heapUsedBytes, 0);
}

TYPED_TEST(FrameStoreAccessContract, ClearTakesTheSpilledBytesWithIt) {
  // The half that matters. A clear that emptied only this process's map would leave the tier
  // holding the old capture's pixels at the offsets the next capture is about to claim — which
  // is the corruption this exists to prevent, and it is invisible from inside the store.
  const FrameRef frame = this->Allocate();
  this->Fill(frame, 0x5a);
  ASSERT_TRUE(this->store->Demote(frame, Residency::Spilled).ok());
  ASSERT_TRUE(this->sink.Holds(frame.id.value)) << "the arrangement never spilled anything";

  ASSERT_TRUE(this->store->Clear().ok());

  EXPECT_FALSE(this->sink.Holds(frame.id.value))
      << "the tier still holds a frame the store has forgotten";
  // The whole tier, not the frames this store happens to know about — the ones that make a clear
  // necessary belong to a process that is gone, and asserting only on `frame` would pass against
  // a store that walked its own map calling Drop.
  EXPECT_EQ(this->sink.HeldCount(), 0u);
  EXPECT_EQ(this->sink.Clears(), 1);
}

TYPED_TEST(FrameStoreAccessContract, ClearDoesNotHandBackAnIdentityItJustForgot) {
  // A handle is a plain value and callers keep them: a session document names frames by id, and
  // so does a candidate in flight. If clearing wound the counter back, a stale handle would stop
  // being dangling and start naming somebody else's pixels — a wrong frame that reads as a right
  // one, which is strictly worse than the NotFound above.
  const FrameRef before = this->Allocate();
  ASSERT_TRUE(this->store->Clear().ok());

  for (int i = 0; i < 3; ++i) {
    EXPECT_NE(this->Allocate().id.value, before.id.value) << "allocation " << i;
  }
}

TYPED_TEST(FrameStoreAccessContract, ClearIsRefusedWhileAFrameIsPinned) {
  // Pin guarantees the mapping until Release, and a span into a freed vector does not stop
  // looking like a span. A store that let a clear run underneath an engine would corrupt memory
  // rather than report anything, so the refusal is the contract.
  const FrameRef pinned = this->Allocate();
  const FrameRef other = this->Allocate();
  auto mapped = this->store->Pin(pinned);
  ASSERT_TRUE(mapped.ok()) << mapped.status.detail;

  EXPECT_EQ(this->store->Clear().code, StatusCode::FailedPrecondition);

  // Refused *and* unchanged: a clear that had already dropped half the store before noticing the
  // pin would be worse than one that went through.
  EXPECT_TRUE(this->store->ResidencyOf(other).ok()) << "the refused clear took a frame with it";
  std::fill(mapped.value.begin(), mapped.value.end(), 0x11);
  EXPECT_TRUE(this->store->Release(pinned).ok());
  EXPECT_EQ(this->FirstByte(pinned), 0x11);

  // And it works once the pin is gone, so the refusal is about the pin and not about the store.
  EXPECT_TRUE(this->store->Clear().ok());
}

TYPED_TEST(FrameStoreAccessContract, ClearIsRefusedWithTheStoreIntactWhenTheTierWillNotEmpty) {
  // The direction of this failure is the decision. Dropping the map anyway would leave the tier
  // holding bytes nothing can name and the next capture writing over them — silently. Refusing
  // means a session declines to begin on a device whose tier is stuck, which is loud, recoverable
  // and cannot corrupt a sphere that is still on disk.
  const FrameRef frame = this->Allocate();
  this->Fill(frame, 0x33);
  ASSERT_TRUE(this->store->Demote(frame, Residency::Spilled).ok());
  this->sink.FailClears(true);

  EXPECT_FALSE(this->store->Clear().ok());

  this->sink.FailClears(false);
  EXPECT_TRUE(this->store->ResidencyOf(frame).ok()) << "the refused clear forgot the frame anyway";
  EXPECT_EQ(this->FirstByte(frame), 0x33) << "and its pixels did not survive";
}

TYPED_TEST(FrameStoreAccessContract, ClearingAnEmptyStoreIsFine) {
  // Begin calls this before every session, including the first one on a device that has never
  // spilled anything. "Nothing to do" is the outcome the caller asked for, not a failure.
  EXPECT_TRUE(this->store->Clear().ok());
  EXPECT_TRUE(this->store->Clear().ok());
}

TYPED_TEST(FrameStoreAccessContract, TheTierSaysWhichCaptureItIsHolding) {
  // What a clear leaves behind, which `ClearEmptiesTheStore` above cannot see: identities restart
  // at 1 in the next process, so an emptied tier is about to be refilled under exactly the names
  // some other project's session document is still carrying. The token is how a document says
  // which capture its frames were written for, and the store is the only thing that can be asked.
  const FrameRef frame = this->Allocate();
  auto before = this->store->TierGeneration();
  ASSERT_TRUE(before.ok()) << before.status.detail;

  // Using the store does not move it. It is a property of the tier's contents as a whole, not of
  // this store's map — a document written after a spill has to match one written before it.
  ASSERT_TRUE(this->store->Demote(frame, Residency::Spilled).ok());
  ASSERT_TRUE(this->store->Forget(frame).ok());
  auto during = this->store->TierGeneration();
  ASSERT_TRUE(during.ok());
  EXPECT_EQ(during.value, before.value);

  ASSERT_TRUE(this->store->Clear().ok());
  auto after = this->store->TierGeneration();
  ASSERT_TRUE(after.ok()) << after.status.detail;
  EXPECT_NE(after.value, before.value) << "the emptied tier still answers to the capture it held";
}

TYPED_TEST(FrameStoreAccessContract, TheTierGenerationOutlivesTheStoreThatReadIt) {
  // The property the whole check rests on. A store dies with its tab and the tier does not, so a
  // token that lived in the store would be a fresh one every session — matching nothing, or worse,
  // matching by accident. What answers is the tier.
  auto held = this->store->TierGeneration();
  ASSERT_TRUE(held.ok());

  std::unique_ptr<IFrameStoreAccess> revived = TypeParam::Create(&this->sink);
  auto again = revived->TierGeneration();
  ASSERT_TRUE(again.ok());
  EXPECT_EQ(again.value, held.value);
}

TYPED_TEST(FrameStoreAccessContract, ATierThatWouldNotEmptyStillAnswersForWhatItHolds) {
  // A refused clear is a clear that did not happen, and that has to include this: the frames are
  // still down there under the identities their document names, so a token that had moved on would
  // strand a capture whose pixels are exactly where it left them.
  auto before = this->store->TierGeneration();
  ASSERT_TRUE(before.ok());
  this->sink.FailClears(true);
  ASSERT_FALSE(this->store->Clear().ok());
  this->sink.FailClears(false);

  auto after = this->store->TierGeneration();
  ASSERT_TRUE(after.ok());
  EXPECT_EQ(after.value, before.value);
}

TYPED_TEST(FrameStoreAccessContract, ATierThatCannotSayIsNotGuessedAt) {
  // Reachable on a page whose worker script is older than the module calling it — the same
  // half-updated page the browser sink's `clear` already guards against. Any number invented here
  // would be one a session document could be written against and later matched to, which is the
  // failure the token exists to remove rather than a smaller version of it.
  this->sink.FailGenerations(true);
  EXPECT_FALSE(this->store->TierGeneration().ok());
  this->sink.FailGenerations(false);
  EXPECT_TRUE(this->store->TierGeneration().ok());
}

TYPED_TEST(FrameStoreAccessContract, ATierThatAnswersZeroIsRefused) {
  // Zero is this store's answer for having no tier at all, so passing a tier's zero up would say its
  // frames cannot outlive the process while `Adopt` goes on taking them.
  this->sink.AnswerGeneration(0);
  EXPECT_EQ(this->store->TierGeneration().status.code, StatusCode::Internal);
  this->sink.AnswerGeneration(9);
  EXPECT_EQ(this->store->TierGeneration().value, 9u);
}

TYPED_TEST(FrameStoreAccessContract, ResidencyIsQueriedFromTheStoreNotTheHandle) {
  const FrameRef frame = this->Allocate();
  ASSERT_TRUE(this->store->Demote(frame, Residency::Spilled).ok());
  auto residency = this->store->ResidencyOf(frame);
  ASSERT_TRUE(residency.ok());
  EXPECT_EQ(residency.value, Residency::Spilled);
}

TYPED_TEST(FrameStoreAccessContract, PinPromotesBackToTheHeap) {
  const FrameRef frame = this->Allocate();
  ASSERT_TRUE(this->store->Demote(frame, Residency::Spilled).ok());
  auto pinned = this->store->Pin(frame);
  ASSERT_TRUE(pinned.ok());
  auto residency = this->store->ResidencyOf(frame);
  ASSERT_TRUE(residency.ok());
  EXPECT_EQ(residency.value, Residency::HeapPinned);
  EXPECT_TRUE(this->store->Release(frame).ok());
}

TYPED_TEST(FrameStoreAccessContract, ForgottenFramesAreGone) {
  const FrameRef frame = this->Allocate();
  ASSERT_TRUE(this->store->Forget(frame).ok());
  EXPECT_EQ(this->store->Pin(frame).status.code, StatusCode::NotFound);
  EXPECT_EQ(this->store->ResidencyOf(frame).status.code, StatusCode::NotFound);
}

TYPED_TEST(FrameStoreAccessContract, OperationsOnAnUnknownFrameReportNotFound) {
  FrameRef stranger;
  stranger.id = FrameId{999999};
  EXPECT_EQ(this->store->Pin(stranger).status.code, StatusCode::NotFound);
  EXPECT_EQ(this->store->Demote(stranger, Residency::Spilled).code, StatusCode::NotFound);
  EXPECT_EQ(this->store->ContentHash(stranger).status.code, StatusCode::NotFound);
}

TYPED_TEST(FrameStoreAccessContract, ContentHashDependsOnBytesNotIdentity) {
  // The build graph is keyed on this. Two cells that captured the same pixels must produce the
  // same fingerprint, or a rebuild recomputes work it already has cached.
  const FrameRef a = this->Allocate();
  const FrameRef b = this->Allocate();
  this->Fill(a, 0x11);
  this->Fill(b, 0x11);
  auto ha = this->store->ContentHash(a);
  auto hb = this->store->ContentHash(b);
  ASSERT_TRUE(ha.ok());
  ASSERT_TRUE(hb.ok());
  EXPECT_EQ(ha.value, hb.value);
}

TYPED_TEST(FrameStoreAccessContract, ContentHashChangesWhenThePixelsChange) {
  const FrameRef frame = this->Allocate();
  this->Fill(frame, 0x11);
  const uint64_t before = this->store->ContentHash(frame).value;
  this->Fill(frame, 0x22);
  EXPECT_NE(this->store->ContentHash(frame).value, before);
}

TYPED_TEST(FrameStoreAccessContract, BudgetTracksWhatIsHeldInTheHeap) {
  auto empty = this->store->Budget();
  ASSERT_TRUE(empty.ok());
  EXPECT_GT(empty.value.heapCeilingBytes, 0);

  const FrameRef frame = this->Allocate(16, 16);
  auto used = this->store->Budget();
  ASSERT_TRUE(used.ok());
  EXPECT_GT(used.value.heapUsedBytes, empty.value.heapUsedBytes);

  ASSERT_TRUE(this->store->Forget(frame).ok());
  auto after = this->store->Budget();
  ASSERT_TRUE(after.ok());
  EXPECT_EQ(after.value.heapUsedBytes, empty.value.heapUsedBytes);
}

TYPED_TEST(FrameStoreAccessContract, SpillingMovesBytesOutOfTheHeapBudget) {
  const FrameRef frame = this->Allocate(16, 16);
  const int64_t resident = this->store->Budget().value.heapUsedBytes;
  ASSERT_TRUE(this->store->Demote(frame, Residency::Spilled).ok());

  auto after = this->store->Budget();
  ASSERT_TRUE(after.ok());
  EXPECT_LT(after.value.heapUsedBytes, resident);
  EXPECT_GT(after.value.spilledBytes, 0);
}

TYPED_TEST(FrameStoreAccessContract, ExhaustionIsReportedRatherThanCrashing) {
  // An OOM on a phone is a fatal page crash, so the store has to refuse before it gets there.
  Status last;
  for (int i = 0; i < 10000; ++i) {
    auto r = this->store->Allocate(256, 256, PixelFormat::RGBA8);
    if (!r.ok()) {
      last = r.status;
      break;
    }
  }
  EXPECT_EQ(last.code, StatusCode::FrameStoreExhausted);
}

TYPED_TEST(FrameStoreAccessContract, RejectsNonsenseDimensions) {
  EXPECT_EQ(this->store->Allocate(0, 4, PixelFormat::RGBA8).status.code,
            StatusCode::InvalidArgument);
  EXPECT_EQ(this->store->Allocate(4, 4, PixelFormat::Unknown).status.code,
            StatusCode::InvalidArgument);
}

TYPED_TEST(FrameStoreAccessContract, RefusesToDemoteToATierADemotionCannotProduce) {
  // A store that accepted any Residency would have ResidencyOf reporting a state that was never
  // established. Pinned is the one that bites: it claimed a mapping nothing had made, and the
  // Release that followed then failed against a pin count of zero.
  const FrameRef frame = this->Allocate();
  EXPECT_EQ(this->store->Demote(frame, Residency::HeapPinned).code, StatusCode::InvalidArgument);
  EXPECT_EQ(this->store->Demote(frame, Residency::GpuTexture).code, StatusCode::Unsupported);

  // Refused *and* unchanged: a rejected demotion that had already moved the frame would be worse
  // than one that succeeded.
  auto residency = this->store->ResidencyOf(frame);
  ASSERT_TRUE(residency.ok());
  EXPECT_EQ(residency.value, Residency::HeapEncoded);
  EXPECT_TRUE(this->store->Pin(frame).ok()) << "the refused demotion left the frame unusable";
  EXPECT_TRUE(this->store->Release(frame).ok());
}

TYPED_TEST(FrameStoreAccessContract, AFrameWhoseRowDoesNotFitAStrideIsRefused) {
  // Neither of these is a frame that happens not to fit, and the caller is told so. The second is
  // eight bytes short of the largest int64, so adding it to what is resident would overflow.
  this->Allocate();
  const int64_t before = this->store->Budget().value.heapUsedBytes;
  EXPECT_EQ(this->store->Allocate(600'000'000, 1, PixelFormat::RGBA8).status.code,
            StatusCode::InvalidArgument);
  EXPECT_EQ(this->store->Allocate(2147483646, 1073741825, PixelFormat::RGBA8).status.code,
            StatusCode::InvalidArgument);
  EXPECT_EQ(this->store->Budget().value.heapUsedBytes, before);
}

}  // namespace
}  // namespace sphanorama
