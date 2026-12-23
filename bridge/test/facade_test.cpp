// The generated dispatch, run natively, where a mistake at the boundary is much easier to find than in a
// browser. It is the same switch that the WebAssembly build compiles.
#include <gtest/gtest.h>

#include <limits>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "facade.h"
#include "sphanorama/codec.h"

namespace sphanorama {
namespace {

int32_t MethodId(const std::string& wireName) {
  for (int32_t id = 0; id < sph_facade_method_count(); ++id) {
    const char* name = sph_facade_method_name(id);
    if (name != nullptr && wireName == name) return id;
  }
  return -1;
}

struct Response {
  Status status;
  std::vector<uint8_t> bytes;
  wire::Reader reader() const { return wire::Reader(bytes.data(), bytes.size()); }
};

Response Call(const std::string& wireName, const std::vector<uint8_t>& args = {}) {
  const int32_t id = MethodId(wireName);
  EXPECT_GE(id, 0) << "no such method: " << wireName;
  const int32_t length = sph_facade_call(id, args.data(), static_cast<int32_t>(args.size()));
  Response response;
  response.bytes.assign(sph_facade_result(), sph_facade_result() + length);
  return response;
}

Status ReadStatus(wire::Reader& in) {
  Status status;
  status.code = static_cast<StatusCode>(in.GetI32());
  in.GetString();                     // component, not asserted on here
  status.detail = in.GetString();
  return status;
}

TEST(Facade, PublishesEveryMethodByName) {
  // A client looks the names up when it starts, because the ids shift when a method is put in above them.
  ASSERT_GT(sph_facade_method_count(), 0);
  std::set<std::string> names;
  for (int32_t id = 0; id < sph_facade_method_count(); ++id) {
    const char* name = sph_facade_method_name(id);
    ASSERT_NE(name, nullptr) << "method " << id;
    names.insert(name);
  }
  EXPECT_EQ(static_cast<int32_t>(names.size()), sph_facade_method_count());
  EXPECT_TRUE(names.count("ProjectManager.create"));
  EXPECT_TRUE(names.count("CaptureSessionManager.onMotion"));
}

TEST(Facade, OnlyManagersAreDispatched) {
  // The core calls the resource accesses, and nobody calls them from the page.
  for (int32_t id = 0; id < sph_facade_method_count(); ++id) {
    const std::string name = sph_facade_method_name(id);
    EXPECT_NE(name.find("Manager."), std::string::npos) << name;
  }
}

TEST(Facade, AnOutOfRangeNameIsNull) {
  EXPECT_EQ(sph_facade_method_name(-1), nullptr);
  EXPECT_EQ(sph_facade_method_name(sph_facade_method_count()), nullptr);
}

TEST(Facade, AnUnknownMethodIdIsReportedRatherThanCrashing) {
  // The page can be from another build than the core. That is something to report, and not a trap.
  const int32_t length = sph_facade_call(9999, nullptr, 0);
  ASSERT_GT(length, 0);
  std::vector<uint8_t> bytes(sph_facade_result(), sph_facade_result() + length);
  wire::Reader in(bytes.data(), bytes.size());
  EXPECT_EQ(ReadStatus(in).code, StatusCode::NotFound);
}

TEST(Facade, CreatesAProjectAndReadsItBack) {
  wire::Writer args;
  args.PutString("kitchen");
  Response created = Call("ProjectManager.create", args.bytes());

  wire::Reader in = created.reader();
  ASSERT_EQ(ReadStatus(in).code, StatusCode::Ok);
  const auto id = static_cast<uint64_t>(in.GetF64());
  EXPECT_GT(id, 0u);

  Response listed = Call("ProjectManager.list");
  wire::Reader listing = listed.reader();
  ASSERT_EQ(ReadStatus(listing).code, StatusCode::Ok);
  const size_t count = listing.GetCount(1);
  ASSERT_GE(count, 1u);

  bool found = false;
  for (size_t i = 0; i < count; ++i) {
    ProjectSummary summary;
    ASSERT_TRUE(codec::Decode(listing, summary));
    if (summary.id.value == id) {
      EXPECT_EQ(summary.title, "kitchen");
      found = true;
    }
  }
  EXPECT_TRUE(found);
}

TEST(Facade, ASelectionCrossesTheBoundaryBothWays) {
  // What crosses here is the refusal and the zero: a pick has to name a candidate that a capture made (ADR
  // 0070), and there is no camera here. The browser tests have one that is recorded.
  //
  // Each `Response` has a name because `reader()` points into its buffer.
  wire::Writer named;
  named.PutString("kitchen");
  Response opened = Call("ProjectManager.create", named.bytes());
  wire::Reader created = opened.reader();
  ASSERT_EQ(ReadStatus(created).code, StatusCode::Ok);
  const double project = created.GetF64();

  // Nobody has chosen for this cell, which is a success that answers zero (ADR 0040).
  wire::Writer cell;
  cell.PutF64(project);
  cell.PutF64(3.0);
  Response never = Call("ProjectManager.getSelection", cell.bytes());
  wire::Reader absent = never.reader();
  ASSERT_EQ(ReadStatus(absent).code, StatusCode::Ok);
  EXPECT_EQ(absent.GetF64(), 0.0);
  // `Ok` is zero, and a reader that failed answers zero to everything, so an empty response would pass both
  // lines above.
  EXPECT_TRUE(absent.ok()) << "a zero read out of a failed reader is not an answer of zero";

  // Nothing was captured here, so there is nothing to pick, and the refusal crosses as a status.
  wire::Writer pick;
  pick.PutF64(project);
  pick.PutF64(3.0);
  pick.PutF64(7.0);
  Response wrote = Call("ProjectManager.setSelection", pick.bytes());
  wire::Reader recorded = wrote.reader();
  EXPECT_EQ(ReadStatus(recorded).code, StatusCode::FailedPrecondition);

  // The candidate arrives as the number that was sent. The bound on it is checked before the document is
  // read, so the two answers on either side of it differ, and a candidate that changed places with the cell
  // answers the other way.
  for (const auto& [value, expected] : {std::pair{4503599627370496.0, StatusCode::InvalidArgument},
                                        std::pair{4503599627370495.0,
                                                  StatusCode::FailedPrecondition}}) {
    wire::Writer edge;
    edge.PutF64(project);
    edge.PutF64(3.0);
    edge.PutF64(value);
    Response answered = Call("ProjectManager.setSelection", edge.bytes());
    wire::Reader status = answered.reader();
    EXPECT_EQ(ReadStatus(status).code, expected) << value;
  }

  Response asked = Call("ProjectManager.getSelection", cell.bytes());
  wire::Reader read = asked.reader();
  ASSERT_EQ(ReadStatus(read).code, StatusCode::Ok);
  EXPECT_EQ(read.GetF64(), 0.0);
  EXPECT_TRUE(read.ok());

  // A cell that the writer refuses is refused here too.
  wire::Writer unset;
  unset.PutF64(project);
  unset.PutF64(0.0);
  Response denied = Call("ProjectManager.getSelection", unset.bytes());
  wire::Reader refused = denied.reader();
  EXPECT_EQ(ReadStatus(refused).code, StatusCode::InvalidArgument);
}

TEST(Facade, ADomainFailureCrossesAsAStatusNotAsATrap) {
  wire::Writer args;
  args.PutString("");                 // an untitled project is refused by the manager
  Response response = Call("ProjectManager.create", args.bytes());
  wire::Reader in = response.reader();
  EXPECT_EQ(ReadStatus(in).code, StatusCode::InvalidArgument);
}

TEST(Facade, MalformedArgumentsAreRejectedRatherThanDecodedAsGarbage) {
  // What a truncated postMessage looks like from the receiving side.
  const std::vector<uint8_t> truncated{0x40, 0x00};
  Response response = Call("ProjectManager.create", truncated);
  wire::Reader in = response.reader();
  EXPECT_EQ(ReadStatus(in).code, StatusCode::InvalidArgument);
}

TEST(Facade, TheDetailExplainsWhyRatherThanRepeatingTheCode) {
  wire::Writer args;
  args.PutString("");
  Response response = Call("ProjectManager.create", args.bytes());
  wire::Reader in = response.reader();
  EXPECT_FALSE(ReadStatus(in).detail.empty());
}

TEST(Facade, StartingACaptureSessionFailsHonestlyWithoutASensor) {
  // There is no browser here, so the runtime has a sensor that answers `None` and no camera. `Begin` asks
  // for the sensor first (ADR 0044). `CaptureSession`'s tests have the camera that refuses.
  wire::Writer titled;
  titled.PutString("a project to capture into");
  Response created = Call("ProjectManager.create", titled.bytes());
  wire::Reader out = created.reader();
  ASSERT_EQ(ReadStatus(out).code, StatusCode::Ok);
  const double project = out.GetF64();

  wire::Writer args;
  args.PutF64(project);
  CapturePlanSpec spec;
  spec.acceptanceConeDeg = 4.0;
  codec::Encode(args, spec);

  Response response = Call("CaptureSessionManager.begin", args.bytes());
  wire::Reader in = response.reader();
  const Status status = ReadStatus(in);
  EXPECT_EQ(status.code, StatusCode::SensorUnavailable);
}

TEST(Facade, ATruncatedStructArgumentIsReportedAsAStatusNotAnEmptyBuffer) {
  // Whatever sent this, the answer is a status. An empty buffer would be reported as a malformed response.
  wire::Writer args;
  args.PutF64(1.0);          // node id
  args.PutF64(5.0);          // frameCount, then the BurstSpec simply stops
  Response response = Call("CaptureSessionManager.armBurst", args.bytes());
  ASSERT_FALSE(response.bytes.empty()) << "the facade returned nothing at all";
  wire::Reader in = response.reader();
  EXPECT_EQ(ReadStatus(in).code, StatusCode::InvalidArgument);
}

TEST(Facade, APreviewRequestReachesTheManagerRatherThanStoppingAtTheArguments) {
  // Three arguments, one of them an `int32_t`, in the order of the contract. `FailedPrecondition` is the
  // manager's answer, for want of a session. Read in the wrong order, they would end in the facade's own
  // `InvalidArgument`.
  wire::Writer args;
  args.PutF64(1.0);          // node
  args.PutF64(1.0);          // candidate
  args.PutF64(128.0);        // maxEdge
  Response response = Call("CaptureSessionManager.candidatePreview", args.bytes());
  ASSERT_FALSE(response.bytes.empty()) << "the facade returned nothing at all";
  wire::Reader in = response.reader();
  EXPECT_EQ(ReadStatus(in).code, StatusCode::FailedPrecondition);
}

TEST(Facade, ATruncatedPreviewRequestIsReportedAsAStatus) {
  wire::Writer args;
  args.PutF64(1.0);          // a node, and then the request simply stops
  Response response = Call("CaptureSessionManager.candidatePreview", args.bytes());
  ASSERT_FALSE(response.bytes.empty());
  wire::Reader in = response.reader();
  EXPECT_EQ(ReadStatus(in).code, StatusCode::InvalidArgument);
}

TEST(Facade, AnIntegerArgumentThatIsNotOneIsRefusedRatherThanCast) {
  // Every number crosses as a double, and to cast a NaN, or one outside the range, to an integer is
  // undefined. So the reader refuses the message.
  for (const double raw : {std::numeric_limits<double>::quiet_NaN(),
                           std::numeric_limits<double>::infinity(),
                           1e300, -1e300, 2147483648.0, -2147483649.0, 12.5}) {
    wire::Writer args;
    args.PutF64(1.0);          // node
    args.PutF64(1.0);          // candidate
    args.PutF64(raw);          // maxEdge, which is an int32_t on the other side
    Response response = Call("CaptureSessionManager.candidatePreview", args.bytes());
    ASSERT_FALSE(response.bytes.empty()) << "the facade returned nothing at all for " << raw;
    wire::Reader in = response.reader();
    EXPECT_EQ(ReadStatus(in).code, StatusCode::InvalidArgument) << "for " << raw;
  }
}

TEST(Facade, AnIntegerArgumentAtTheEdgeOfItsRangeStillCrosses) {
  // The bounds are inclusive.
  for (const double raw : {2147483647.0, -2147483648.0}) {
    wire::Writer args;
    args.PutF64(1.0);
    args.PutF64(1.0);
    args.PutF64(raw);
    Response response = Call("CaptureSessionManager.candidatePreview", args.bytes());
    ASSERT_FALSE(response.bytes.empty());
    wire::Reader in = response.reader();
    // The manager refuses, for want of a session, so the argument was read.
    EXPECT_EQ(ReadStatus(in).code, StatusCode::FailedPrecondition) << "for " << raw;
  }
}

TEST(Facade, AListCountIsRefusedWhenThePayloadCouldNotPossiblyHoldThatMany) {
  // The vector is sized from the count, so a bound of one byte an element would let a small message ask for
  // a very large allocation.
  constexpr int32_t kClaimed = 100000;
  wire::Writer args;
  args.PutCount(kClaimed);
  std::vector<uint8_t> payload = args.bytes();
  payload.resize(payload.size() + kClaimed, 0);   // one byte per element promised

  Response response = Call("CaptureSessionManager.fillGaps", payload);
  ASSERT_FALSE(response.bytes.empty());
  wire::Reader in = response.reader();
  const Status refused = ReadStatus(in);
  EXPECT_EQ(refused.code, StatusCode::InvalidArgument);
  EXPECT_EQ(refused.detail, "malformed arguments") << "before the manager was asked";
}

TEST(Facade, ATruncatedListArgumentIsReportedAsAStatus) {
  wire::Writer args;
  args.PutCount(4);          // four gaps promised, none supplied
  Response response = Call("CaptureSessionManager.fillGaps", args.bytes());
  ASSERT_FALSE(response.bytes.empty());
  wire::Reader in = response.reader();
  const Status refused = ReadStatus(in);
  EXPECT_EQ(refused.code, StatusCode::InvalidArgument);
  EXPECT_EQ(refused.detail, "malformed arguments") << "before the manager was asked";
}

TEST(Facade, AnIdThatIsNotAWholeNumberIsRefused) {
  // Ids cross as doubles, and a client can send any. To convert one of these to `uint64_t` is undefined.
  for (const double bad : {std::numeric_limits<double>::quiet_NaN(),
                           -1.0, 0.5, 1e300}) {
    wire::Writer args;
    args.PutF64(bad);
    Response response = Call("ProjectManager.delete", args.bytes());
    ASSERT_FALSE(response.bytes.empty());
    wire::Reader in = response.reader();
    EXPECT_EQ(ReadStatus(in).code, StatusCode::InvalidArgument) << "for " << bad;
  }
}

TEST(Facade, ACaptureSessionForAProjectThatDoesNotExistIsRefused) {
  // Checked before the camera, so this is the answer even though no camera is open either.
  wire::Writer args;
  args.PutF64(4040.0);
  CapturePlanSpec spec;
  spec.acceptanceConeDeg = 4.0;
  codec::Encode(args, spec);

  Response response = Call("CaptureSessionManager.begin", args.bytes());
  wire::Reader in = response.reader();
  EXPECT_EQ(ReadStatus(in).code, StatusCode::NotFound);
}

// A build is of a project and not of a session (ADR 0070). Both answers are `NotFound`, so it is the
// detail, which names the project, that shows that the id arrived as it was sent.
TEST(Facade, ABuildIsStartedForTheProjectItNames) {
  const auto start = [](double project) {
    wire::Writer args;
    args.PutF64(project);
    BuildSpec spec;
    codec::Encode(args, spec);
    Response response = Call("PanoramaBuildManager.start", args.bytes());
    wire::Reader in = response.reader();
    return ReadStatus(in);
  };
  const Status nowhere = start(4041.0);
  EXPECT_EQ(nowhere.code, StatusCode::NotFound);
  EXPECT_EQ(nowhere.detail, "project 4041 does not exist");

  wire::Writer named;
  named.PutString("empty");
  Response opened = Call("ProjectManager.create", named.bytes());
  wire::Reader created = opened.reader();
  ASSERT_EQ(ReadStatus(created).code, StatusCode::Ok);
  const double id = created.GetF64();
  const Status empty = start(id);
  EXPECT_EQ(empty.code, StatusCode::NotFound);
  EXPECT_EQ(empty.detail, "project " + std::to_string(static_cast<uint64_t>(id))
                              + " holds no capture");
}

TEST(Facade, TheResultBufferSurvivesUntilTheNextCall) {
  wire::Writer args;
  args.PutString("first");
  Response first = Call("ProjectManager.create", args.bytes());
  ASSERT_FALSE(first.bytes.empty());

  Call("ProjectManager.list");
  // `first` copied its bytes, as the TypeScript side copies out of HEAPU8 before it makes another call.
  wire::Reader in = first.reader();
  EXPECT_EQ(ReadStatus(in).code, StatusCode::Ok);
}

}  // namespace
}  // namespace sphanorama
