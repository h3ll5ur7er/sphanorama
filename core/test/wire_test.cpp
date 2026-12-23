// Everything above these is generated, so a bug here is one in every message. The reader has to
// survive a payload that is truncated or hostile.
#include <gtest/gtest.h>

#include <limits>
#include <utility>
#include <vector>

#include "sphanorama/wire.h"

namespace sphanorama::wire {
namespace {

Reader ReaderOver(const Writer& writer) {
  return Reader(writer.bytes().data(), writer.bytes().size());
}

TEST(Wire, RoundTripsEveryScalarKind) {
  Writer w;
  w.PutBool(true);
  w.PutI32(-42);
  w.PutU64(0xFEEDFACEDEADBEEFull);
  w.PutF64(3.5);
  w.PutString("hello");

  Reader r = ReaderOver(w);
  EXPECT_TRUE(r.GetBool());
  EXPECT_EQ(r.GetI32(), -42);
  EXPECT_EQ(r.GetU64(), 0xFEEDFACEDEADBEEFull);
  EXPECT_DOUBLE_EQ(r.GetF64(), 3.5);
  EXPECT_EQ(r.GetString(), "hello");
  EXPECT_TRUE(r.ok());
}

TEST(Wire, PreservesEveryBitOfA64BitNumber) {
  // A double holds 53 bits of it.
  const uint64_t hash = 0x0123456789ABCDEFull;
  Writer w;
  w.PutU64(hash);
  EXPECT_EQ(ReaderOver(w).GetU64(), hash);
}

TEST(Wire, HandlesEmptyStringsAndBytes) {
  Writer w;
  w.PutString("");
  w.PutBytes({});
  Reader r = ReaderOver(w);
  EXPECT_EQ(r.GetString(), "");
  EXPECT_TRUE(r.GetBytes().empty());
  EXPECT_TRUE(r.ok());
}

TEST(Wire, RoundTripsBinaryPayloads) {
  const std::vector<uint8_t> payload{0, 255, 7, 0, 128};
  Writer w;
  w.PutBytes(payload);
  EXPECT_EQ(ReaderOver(w).GetBytes(), payload);
}

// The facade keeps one result between calls, and a panorama's preview is 8 MB of it. A copy would
// leave the result holding the largest buffer it was ever assigned until the module unloads.
TEST(Wire, TakingTheBytesHandsOverTheBufferRatherThanCopyingIt) {
  Writer out;
  out.PutBytes(std::vector<uint8_t>(4096, 7));
  const uint8_t* written = out.bytes().data();

  const std::vector<uint8_t> taken = std::move(out).Take();

  EXPECT_EQ(taken.data(), written);
  EXPECT_EQ(taken.size(), 4096u + 4u);
}

TEST(Wire, ReadingPastTheEndFailsRatherThanReadingGarbage) {
  Writer w;
  w.PutI32(1);
  Reader r = ReaderOver(w);
  EXPECT_EQ(r.GetI32(), 1);
  EXPECT_TRUE(r.ok());
  (void)r.GetI32();
  EXPECT_FALSE(r.ok());
}

TEST(Wire, ATruncatedStringIsRejected) {
  // A length prefix that outruns the payload is what a truncated postMessage looks like.
  Writer w;
  w.PutI32(64);          // claims 64 bytes
  Reader r(w.bytes().data(), w.bytes().size());
  EXPECT_TRUE(r.GetString().empty());
  EXPECT_FALSE(r.ok());
}

TEST(Wire, ANegativeLengthIsRejected) {
  Writer w;
  w.PutI32(-1);
  Reader r(w.bytes().data(), w.bytes().size());
  (void)r.GetString();
  EXPECT_FALSE(r.ok());
}

TEST(Wire, AnAbsurdCountIsRejectedBeforeAnythingIsAllocated) {
  // On a phone a multi-gigabyte allocation is the tab dying.
  Writer w;
  w.PutI32(1'000'000'000);
  Reader r(w.bytes().data(), w.bytes().size());
  EXPECT_EQ(r.GetCount(4), 0u);
  EXPECT_FALSE(r.ok());
}

TEST(Wire, OnceFailedEveryFurtherReadIsANoOp) {
  // Callers check `ok()` once, after the last field.
  Reader r(nullptr, 0);
  (void)r.GetI32();
  ASSERT_FALSE(r.ok());
  EXPECT_EQ(r.GetI32(), 0);
  EXPECT_EQ(r.GetString(), "");
  EXPECT_FALSE(r.ok());
}

TEST(Wire, AnEmptyPayloadIsSafeToRead) {
  Reader r(nullptr, 0);
  EXPECT_FALSE(r.GetBool());
  EXPECT_FALSE(r.ok());
}

TEST(Wire, CountsAreCheckedAgainstBytesRemaining) {
  Writer w;
  w.PutCount(3);
  w.PutI32(1);
  Reader r = ReaderOver(w);
  EXPECT_EQ(r.GetCount(4), 0u);   // claims 3 elements of 4 bytes, only 4 bytes follow
  EXPECT_FALSE(r.ok());
}


TEST(Wire, CountIsCheckedWithoutMultiplyingSoItCannotWrap) {
  // A bound of `count * minimumBytesPerElement` would overflow. Where size_t is 32 bits, as on
  // wasm32, a count of 37675152 at 114 bytes wraps to 32, and a 40-byte payload would resize a
  // vector to 37 million samples. The minimum here overflows 64 bits, so that a native build fails
  // too.
  Writer w;
  w.PutCount(1000000);
  w.PutI32(0);

  const auto bytes = w.bytes();
  Reader r(bytes.data(), bytes.size());
  EXPECT_EQ(r.GetCount(size_t{1} << 60), 0u);
  EXPECT_FALSE(r.ok());
}

TEST(Wire, CountStillAcceptsWhatThePayloadCanActuallyHold) {
  // The bound is exact: two 8-byte elements in sixteen bytes fit.
  Writer w;
  w.PutCount(2);
  w.PutF64(1.0);
  w.PutF64(2.0);

  const auto bytes = w.bytes();
  Reader r(bytes.data(), bytes.size());
  EXPECT_EQ(r.GetCount(8), 2u);
  EXPECT_TRUE(r.ok());
}

TEST(Wire, CountIsRefusedWhenOneMoreByteWouldBeNeeded) {
  Writer w;
  w.PutCount(3);
  w.PutF64(1.0);
  w.PutF64(2.0);

  const auto bytes = w.bytes();
  Reader r(bytes.data(), bytes.size());
  EXPECT_EQ(r.GetCount(8), 0u);
  EXPECT_FALSE(r.ok());
}


TEST(Wire, AnIdIsOnlyValidWhenItIsAWholeNonNegativeNumberInRange) {
  // Every id from JavaScript is a double, whether the facade decodes it or the project-store port
  // lists what IndexedDB holds. Both ask this.
  EXPECT_TRUE(IsRepresentableId(0.0));
  EXPECT_TRUE(IsRepresentableId(1.0));
  EXPECT_TRUE(IsRepresentableId(9007199254740992.0));   // 2^53, still exact as a double

  EXPECT_FALSE(IsRepresentableId(std::numeric_limits<double>::quiet_NaN()));
  EXPECT_FALSE(IsRepresentableId(std::numeric_limits<double>::infinity()));
  EXPECT_FALSE(IsRepresentableId(-std::numeric_limits<double>::infinity()));
  EXPECT_FALSE(IsRepresentableId(-1.0));
  EXPECT_FALSE(IsRepresentableId(0.5));
  EXPECT_FALSE(IsRepresentableId(1e300));
}

TEST(Wire, ASignedTimestampIsOnlyValidWhenItIsAWholeNumberInsideInt64) {
  // `IsRepresentableInteger` takes 32-bit types only, because a 64-bit one's bounds are not all
  // exact as doubles. `INT64_MAX` rounds up to `2^63`, so a test against it would accept a value
  // one past the end. The bound is `2^63` itself, strictly.
  EXPECT_TRUE(IsRepresentableInt64(0.0));
  EXPECT_TRUE(IsRepresentableInt64(-1.0));
  EXPECT_TRUE(IsRepresentableInt64(1e18));
  EXPECT_TRUE(IsRepresentableInt64(-9223372036854775808.0));   // -2^63, exactly INT64_MIN

  EXPECT_FALSE(IsRepresentableInt64(std::numeric_limits<double>::quiet_NaN()));
  EXPECT_FALSE(IsRepresentableInt64(std::numeric_limits<double>::infinity()));
  EXPECT_FALSE(IsRepresentableInt64(-std::numeric_limits<double>::infinity()));
  EXPECT_FALSE(IsRepresentableInt64(0.5));
  EXPECT_FALSE(IsRepresentableInt64(1e300));
  EXPECT_FALSE(IsRepresentableInt64(9223372036854775808.0));   // 2^63, one past INT64_MAX
}

TEST(Wire, AnUnrepresentableTimestampFailsTheReaderRatherThanBeingCast) {
  for (const double raw : {std::numeric_limits<double>::quiet_NaN(),
                           std::numeric_limits<double>::infinity(), 1e300, 0.5}) {
    wire::Writer out;
    out.PutF64(raw);
    wire::Reader in(out.bytes().data(), out.bytes().size());
    const int64_t got = in.GetInt64();
    EXPECT_FALSE(in.ok()) << "a timestamp of " << raw << " was accepted";
    EXPECT_EQ(got, 0);
  }

  wire::Writer good;
  good.PutF64(1'700'000'000'000'000'000.0);
  wire::Reader in(good.bytes().data(), good.bytes().size());
  EXPECT_EQ(in.GetInt64(), 1'700'000'000'000'000'000);
  EXPECT_TRUE(in.ok());
}

}  // namespace
}  // namespace sphanorama
