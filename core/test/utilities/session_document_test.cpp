// The one document a capture survives in. Written by one build and read by the next, so the text
// itself is pinned here, and not only that this build reads what it wrote.
#include <gtest/gtest.h>

#include <cmath>
#include <functional>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include "utilities/session_document.h"

namespace sphanorama {
namespace {

// Four numbers that differ and still make a unit rotation, which a cell's target has to be.
constexpr double k1 = 1.0 / 11.0, k2 = 2.0 / 11.0, k4 = 4.0 / 11.0, k10 = 10.0 / 11.0;

// Every field that is kept, at a value nothing else in its line has.
SessionDocument Full() {
  SessionDocument document;
  document.session = 41;
  document.nextCandidate = 53;
  document.generation = 67;
  document.lens.width = 4000;
  document.lens.height = 3000;
  document.spec.strategy = TessellationStrategy::Adaptive;
  document.spec.horizontalFovDeg = 65.5;
  document.spec.verticalFovDeg = 51.25;
  document.spec.overlapTarget = 0.375;
  document.spec.acceptanceConeDeg = 7.5;
  document.spec.coverPoles = false;
  document.spec.motion = MotionCapability::GyroAccelMag;

  CoverageNode cell;
  cell.id = NodeId{11};
  cell.ringIndex = 2;
  cell.targetOrientation = Quat{k10, k1, k2, k4};
  cell.acceptanceConeDeg = 6.25;
  document.nodes.push_back(cell);
  cell.id = NodeId{12};
  cell.ringIndex = 3;
  cell.targetOrientation = Quat{k4, -k10, k1, -k2};
  cell.acceptanceConeDeg = 5.5;
  document.nodes.push_back(cell);

  Candidate candidate;
  candidate.id = CandidateId{31};
  candidate.node = NodeId{12};
  candidate.frame.id = FrameId{101};
  candidate.frame.buffer = BufferId{202};
  candidate.frame.format = PixelFormat::I420;
  candidate.frame.width = 1280;
  candidate.frame.height = 960;
  candidate.frame.stride = 5120;
  candidate.frame.timestampNs = -7000000001;
  candidate.frame.contentHash = 18446744073709551615u;
  candidate.pose.timestampNs = 9000000002;
  candidate.pose.orientation = Quat{k2, k4, -k1, k10};
  candidate.pose.angularVelocity = Vec3{-0.5, 0.25, 0.125};
  candidate.pose.confidence = 0.75;
  candidate.quality.sharpness = 1145.5;
  candidate.quality.meanLuma = 117.25;
  candidate.quality.exposureAgreement = 0.625;
  document.candidates.push_back(candidate);
  candidate.id = CandidateId{29};
  candidate.node = NodeId{11};
  candidate.frame.id = FrameId{103};
  candidate.pose.confidence = 0.0;
  document.candidates.push_back(candidate);
  return document;
}

constexpr const char* kText =
    "sphanorama-session 3\n"
    "session 41 53\n"
    "tier 67\n"
    "lens 4000 3000\n"
    "spec 2 65.5 51.25 0.375 7.5 0 3\n"
    "cell 11 2 0.90909090909090906 0.090909090909090912 0.18181818181818182 0.36363636363636365 6.25\n"
    "cell 12 3 0.36363636363636365 -0.90909090909090906 0.090909090909090912 -0.18181818181818182 5.5\n"
    "candidate 31 12 101 202 4 1280 960 5120 -7000000001 18446744073709551615 9000000002"
    " 0.18181818181818182 0.36363636363636365 -0.090909090909090912 0.90909090909090906"
    " -0.5 0.25 0.125 0.75 0 1145.5 117.25 0.625 0 0 0\n"
    "candidate 29 11 103 202 4 1280 960 5120 -7000000001 18446744073709551615 9000000002"
    " 0.18181818181818182 0.36363636363636365 -0.090909090909090912 0.90909090909090906"
    " -0.5 0.25 0.125 0 0 1145.5 117.25 0.625 0 0 0\n";

void ExpectSame(const Quat& read, const Quat& written) {
  EXPECT_EQ(read.w, written.w);
  EXPECT_EQ(read.x, written.x);
  EXPECT_EQ(read.y, written.y);
  EXPECT_EQ(read.z, written.z);
}

void ExpectSame(const SessionDocument& read, const SessionDocument& written) {
  EXPECT_EQ(read.session, written.session);
  EXPECT_EQ(read.nextCandidate, written.nextCandidate);
  EXPECT_EQ(read.generation, written.generation);
  EXPECT_EQ(read.lens.width, written.lens.width);
  EXPECT_EQ(read.lens.height, written.lens.height);
  EXPECT_EQ(read.spec.strategy, written.spec.strategy);
  EXPECT_EQ(read.spec.horizontalFovDeg, written.spec.horizontalFovDeg);
  EXPECT_EQ(read.spec.verticalFovDeg, written.spec.verticalFovDeg);
  EXPECT_EQ(read.spec.overlapTarget, written.spec.overlapTarget);
  EXPECT_EQ(read.spec.acceptanceConeDeg, written.spec.acceptanceConeDeg);
  EXPECT_EQ(read.spec.coverPoles, written.spec.coverPoles);
  EXPECT_EQ(read.spec.motion, written.spec.motion);
  ASSERT_EQ(read.nodes.size(), written.nodes.size());
  for (size_t i = 0; i < read.nodes.size(); ++i) {
    EXPECT_EQ(read.nodes[i].id, written.nodes[i].id) << i;
    EXPECT_EQ(read.nodes[i].ringIndex, written.nodes[i].ringIndex) << i;
    ExpectSame(read.nodes[i].targetOrientation, written.nodes[i].targetOrientation);
    EXPECT_EQ(read.nodes[i].acceptanceConeDeg, written.nodes[i].acceptanceConeDeg) << i;
  }
  ASSERT_EQ(read.candidates.size(), written.candidates.size());
  for (size_t i = 0; i < read.candidates.size(); ++i) {
    const Candidate& back = read.candidates[i];
    const Candidate& was = written.candidates[i];
    EXPECT_EQ(back.id, was.id) << i;
    EXPECT_EQ(back.node, was.node) << i;
    EXPECT_EQ(back.frame.id, was.frame.id) << i;
    EXPECT_EQ(back.frame.buffer, was.frame.buffer) << i;
    EXPECT_EQ(back.frame.format, was.frame.format) << i;
    EXPECT_EQ(back.frame.width, was.frame.width) << i;
    EXPECT_EQ(back.frame.height, was.frame.height) << i;
    EXPECT_EQ(back.frame.stride, was.frame.stride) << i;
    EXPECT_EQ(back.frame.timestampNs, was.frame.timestampNs) << i;
    EXPECT_EQ(back.frame.contentHash, was.frame.contentHash) << i;
    EXPECT_EQ(back.pose.timestampNs, was.pose.timestampNs) << i;
    ExpectSame(back.pose.orientation, was.pose.orientation);
    EXPECT_EQ(back.pose.angularVelocity.x, was.pose.angularVelocity.x) << i;
    EXPECT_EQ(back.pose.angularVelocity.y, was.pose.angularVelocity.y) << i;
    EXPECT_EQ(back.pose.angularVelocity.z, was.pose.angularVelocity.z) << i;
    EXPECT_EQ(back.pose.confidence, was.pose.confidence) << i;
    EXPECT_EQ(back.quality.sharpness, was.quality.sharpness) << i;
    EXPECT_EQ(back.quality.meanLuma, was.quality.meanLuma) << i;
    EXPECT_EQ(back.quality.exposureAgreement, was.quality.exposureAgreement) << i;
  }
}

std::string Replaced(std::string text, const std::string& from, const std::string& to) {
  const size_t at = text.find(from);
  EXPECT_NE(at, std::string::npos) << from;
  if (at != std::string::npos) text.replace(at, from.size(), to);
  return text;
}

bool Reads(const std::string& text) {
  SessionDocument document;
  return DecodeSessionDocument(text, document);
}

TEST(SessionDocument, IsWrittenAsThisText) { EXPECT_EQ(EncodeSessionDocument(Full()), kText); }

TEST(SessionDocument, GivesBackEveryFieldItKeeps) {
  SessionDocument read;
  ASSERT_TRUE(DecodeSessionDocument(kText, read));
  ExpectSame(read, Full());
}

TEST(SessionDocument, GivesADoubleBackBitForBit) {
  SessionDocument written = Full();
  written.candidates[0].quality.sharpness = 0.1 + 0.2;
  written.candidates[0].quality.meanLuma = 1.0 / 3.0;
  written.candidates[0].quality.exposureAgreement = std::numeric_limits<double>::denorm_min();
  SessionDocument read;
  ASSERT_TRUE(DecodeSessionDocument(EncodeSessionDocument(written), read));
  ExpectSame(read, written);
}

// What a build before this one wrote, with a value in every place: four of them are read by
// nothing, and the one after the sharpness was a blur no build measured. That is where the
// brightness goes, so an older photo reads as zero, which is "nobody measured it".
TEST(SessionDocument, ReadsAnEarlierBuildsDocument) {
  const std::string older = Replaced(
      Replaced(kText, " 0.75 0 1145.5 117.25 0.625 0 0 0\n", " 0.75 1 1145.5 0 0.625 4.5 5.5 6.5\n"),
      " 0 0 1145.5 117.25 0.625 0 0 0\n", " 0 1 1145.5 0 0.625 nan inf -inf\n");
  SessionDocument read;
  ASSERT_TRUE(DecodeSessionDocument(older, read));
  SessionDocument expected = Full();
  expected.candidates[0].quality.meanLuma = expected.candidates[1].quality.meanLuma = 0.0;
  ExpectSame(read, expected);
}

TEST(SessionDocument, ReadsAVersionTwoDocumentWithoutCells) {
  SessionDocument expected = Full();
  expected.nodes.clear();
  const std::string planless =
      Replaced(EncodeSessionDocument(expected), "sphanorama-session 3", "sphanorama-session 2");
  SessionDocument read;
  ASSERT_TRUE(DecodeSessionDocument(planless, read));
  ExpectSame(read, expected);
}

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kInfinity = std::numeric_limits<double>::infinity();

// A document is all or nothing, so one photo's pose must not be what makes it nothing. The frame is
// kept, and what the pose claimed is not.
TEST(SessionDocument, APoseThatIsNotOneKeepsItsFrame) {
  const std::vector<std::function<double&(Candidate&)>> places = {
      [](Candidate& c) -> double& { return c.pose.orientation.w; },
      [](Candidate& c) -> double& { return c.pose.orientation.x; },
      [](Candidate& c) -> double& { return c.pose.orientation.y; },
      [](Candidate& c) -> double& { return c.pose.orientation.z; },
      [](Candidate& c) -> double& { return c.pose.confidence; },
  };
  for (size_t i = 0; i < places.size(); ++i) {
    for (const double value : {kNaN, kInfinity, -kInfinity}) {
      SessionDocument written = Full();
      places[i](written.candidates[0]) = value;
      SessionDocument read;
      ASSERT_TRUE(DecodeSessionDocument(EncodeSessionDocument(written), read))
          << "place " << i << ", " << value;
      ASSERT_EQ(read.candidates.size(), 2u);
      EXPECT_EQ(read.candidates[0].frame.id, FrameId{101});
      EXPECT_EQ(read.candidates[0].pose.confidence, 0.0) << "place " << i << ", " << value;
      EXPECT_EQ(read.candidates[0].quality.sharpness, 1145.5);
    }
  }
}

// What a burst is ranked by. A NaN there leaves the ranking with no order, so a document that holds
// one is refused, and for that reason none is written: it goes down as a zero, which is "not
// measured".
TEST(SessionDocument, AMeasurementThatIsNotANumberIsNeitherWrittenNorRead) {
  const std::vector<std::pair<const char*, std::function<double&(Candidate&)>>> places = {
      {" -0.5 ", [](Candidate& c) -> double& { return c.pose.angularVelocity.x; }},
      {" 0.25 ", [](Candidate& c) -> double& { return c.pose.angularVelocity.y; }},
      {" 0.125 ", [](Candidate& c) -> double& { return c.pose.angularVelocity.z; }},
      {" 1145.5 ", [](Candidate& c) -> double& { return c.quality.sharpness; }},
      {" 117.25 ", [](Candidate& c) -> double& { return c.quality.meanLuma; }},
      {" 0.625 ", [](Candidate& c) -> double& { return c.quality.exposureAgreement; }},
  };
  for (const auto& [text, place] : places) {
    for (const double value : {kNaN, kInfinity, -kInfinity}) {
      SessionDocument written = Full();
      place(written.candidates[0]) = value;
      SessionDocument expected = Full();
      place(expected.candidates[0]) = 0.0;
      SessionDocument read;
      ASSERT_TRUE(DecodeSessionDocument(EncodeSessionDocument(written), read)) << text << value;
      ExpectSame(read, expected);
    }
    for (const char* damage : {" nan ", " -nan ", " inf ", " -inf ", " infinity ", " 1e999 "}) {
      EXPECT_FALSE(Reads(Replaced(kText, text, damage))) << text << "as" << damage;
    }
  }
}

TEST(SessionDocument, RaisesACounterThatFellBehindItsCandidates) {
  SessionDocument read;
  ASSERT_TRUE(DecodeSessionDocument(Replaced(kText, "session 41 53", "session 41 2"), read));
  EXPECT_EQ(read.nextCandidate, 32u);
}

TEST(SessionDocument, StartsFromNothingWhateverItIsHanded) {
  SessionDocument read = Full();
  ASSERT_TRUE(DecodeSessionDocument(kText, read));
  EXPECT_EQ(read.nodes.size(), 2u);
  EXPECT_EQ(read.candidates.size(), 2u);
}

// ------------------------------------------------------------------ what it refuses

TEST(SessionDocument, RefusesAShapeItDoesNotKnow) {
  EXPECT_FALSE(Reads(""));
  for (const char* stamp : {"sphanorama-session 1", "sphanorama-session 4", "sphanorama-session",
                            "sphanorama-session three", "panorama-session 3"}) {
    EXPECT_FALSE(Reads(Replaced(kText, "sphanorama-session 3", stamp))) << stamp;
  }
  EXPECT_FALSE(Reads(std::string(kText) + "gains 1 2 3\n")) << "a line of a kind it does not have";
  EXPECT_FALSE(Reads(Replaced(kText, "sphanorama-session 3", "sphanorama-session 2")))
      << "cells under the version that had none";
}

TEST(SessionDocument, RefusesADocumentMissingALine) {
  for (const char* line : {"session 41 53\n", "tier 67\n", "lens 4000 3000\n",
                           "spec 2 65.5 51.25 0.375 7.5 0 3\n"}) {
    EXPECT_FALSE(Reads(Replaced(kText, line, ""))) << line;
  }
  std::string noCells = kText;
  const size_t from = noCells.find("cell 11");
  noCells.erase(from, noCells.find("candidate 31") - from);
  EXPECT_FALSE(Reads(noCells));
}

// All or nothing: the part that fits is a capture missing whatever the rest was there to say.
TEST(SessionDocument, RefusesALineTooLongOrTooShort) {
  const std::string text = kText;
  for (size_t begin = text.find('\n') + 1; begin < text.size();) {
    const size_t end = text.find('\n', begin);
    const std::string line = text.substr(begin, end - begin);
    EXPECT_FALSE(Reads(Replaced(text, line + "\n", line + " 1\n"))) << line;
    EXPECT_FALSE(Reads(Replaced(text, line + "\n", line.substr(0, line.rfind(' ')) + "\n"))) << line;
    begin = end + 1;
  }
  EXPECT_FALSE(Reads(Replaced(kText, "1145.5", "1145.5x")));
  EXPECT_FALSE(Reads(Replaced(kText, "1145.5", "sharp")));
}

TEST(SessionDocument, RefusesAValueNoEnumerationHas) {
  EXPECT_FALSE(Reads(Replaced(kText, "spec 2 ", "spec 3 ")));
  EXPECT_FALSE(Reads(Replaced(kText, "spec 2 ", "spec -1 ")));
  EXPECT_FALSE(Reads(Replaced(kText, "7.5 0 3\n", "7.5 0 4\n")));
  EXPECT_FALSE(Reads(Replaced(kText, " 202 4 1280", " 202 7 1280")));
}

TEST(SessionDocument, RefusesAnIdentityNoCounterIssues) {
  const std::string past = std::to_string(uint64_t{1} << 53);
  for (const std::string& id : {std::string("0"), past}) {
    EXPECT_FALSE(Reads(Replaced(kText, "session 41 ", "session " + id + " "))) << id;
    EXPECT_FALSE(Reads(Replaced(kText, "cell 11 ", "cell " + id + " "))) << id;
    EXPECT_FALSE(Reads(Replaced(kText, "candidate 31 ", "candidate " + id + " "))) << id;
    EXPECT_FALSE(Reads(Replaced(kText, " 101 202 ", " " + id + " 202 "))) << id;
  }
  EXPECT_FALSE(Reads(Replaced(kText, "session 41 53", "session 41 0")));
  EXPECT_FALSE(Reads(Replaced(kText, "candidate 31 12 ", "candidate 31 0 ")));
  EXPECT_FALSE(Reads(Replaced(kText, " 101 202 ", " 101 0 ")));
}

// Two candidates under one identity are one to every reader: a ranking drops the other and nothing
// gives its frame back. One frame under two is let go by either, from under the other.
TEST(SessionDocument, RefusesAnIdentityNamedTwice) {
  EXPECT_FALSE(Reads(Replaced(kText, "candidate 29 ", "candidate 31 ")));
  EXPECT_FALSE(Reads(Replaced(kText, " 103 202 ", " 101 202 ")));
  EXPECT_FALSE(Reads(Replaced(kText, "cell 12 ", "cell 11 ")));
}

}  // namespace
}  // namespace sphanorama
