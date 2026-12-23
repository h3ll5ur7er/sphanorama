// The motion-sensor contract. Sensor absence is a supported outcome rather than an error path,
// because on iOS it is one tap away at all times.
#include <gtest/gtest.h>

#include <memory>
#include <tuple>
#include <vector>

#include "sphanorama/resource_access/motion_sensor_access.h"
#include "support/fake_motion_sensor_access.h"
#if defined(PLATFORM_PORTS)
#include PLATFORM_PORTS
#endif

namespace sphanorama {
namespace {

// A `Factory` makes a sensor with a few readings waiting. `Feed` adds one, as the device does while
// a session runs or between two, and `CreateWithoutSensor` is a device that has none to give.
template <typename Factory>
class MotionSensorAccessContract : public ::testing::Test {
 protected:
  std::unique_ptr<IMotionSensorAccess> sensor = Factory::Create();
};

// A build for one platform adds that platform's port (`bridge/test/browser_ports.h`), which compiles
// nowhere else.
#if defined(PLATFORM_PORTS)
using Implementations =
    ::testing::Types<FakeMotionSensorAccessFactory, platform::MotionSensorAccessFactory>;
#else
using Implementations = ::testing::Types<FakeMotionSensorAccessFactory>;
#endif
TYPED_TEST_SUITE(MotionSensorAccessContract, Implementations);

TYPED_TEST(MotionSensorAccessContract, ReportsWhatItCanMeasure) {
  auto caps = this->sensor->Capabilities();
  ASSERT_TRUE(caps.ok());
  EXPECT_NE(caps.value, MotionCapability::None);
}

TYPED_TEST(MotionSensorAccessContract, DrainBeforeStartIsRefused) {
  std::vector<ImuSample> out(4);
  EXPECT_EQ(this->sensor->Drain(out).status.code, StatusCode::FailedPrecondition);
}

TYPED_TEST(MotionSensorAccessContract, DrainAfterStopIsRefused) {
  ASSERT_TRUE(this->sensor->Start(100).ok());
  ASSERT_TRUE(this->sensor->Stop().ok());
  std::vector<ImuSample> out(4);
  EXPECT_EQ(this->sensor->Drain(out).status.code, StatusCode::FailedPrecondition);
}

TYPED_TEST(MotionSensorAccessContract, DrainNeverWritesPastTheCallersBuffer) {
  ASSERT_TRUE(this->sensor->Start(100).ok());
  std::vector<ImuSample> out(2);
  auto drained = this->sensor->Drain(out);
  ASSERT_TRUE(drained.ok());
  EXPECT_LE(drained.value, 2);
}

TYPED_TEST(MotionSensorAccessContract, SamplesArriveInTimestampOrder) {
  // Pose integration assumes monotonic time; out-of-order samples would silently corrupt the
  // orientation estimate rather than fail.
  ASSERT_TRUE(this->sensor->Start(100).ok());
  std::vector<ImuSample> out(8);
  auto drained = this->sensor->Drain(out);
  ASSERT_TRUE(drained.ok());
  ASSERT_GT(drained.value, 1);
  for (int32_t i = 1; i < drained.value; ++i) {
    EXPECT_GE(out[static_cast<size_t>(i)].timestampNs, out[static_cast<size_t>(i - 1)].timestampNs);
  }
}

TYPED_TEST(MotionSensorAccessContract, DrainConsumesRatherThanRepeats) {
  ASSERT_TRUE(this->sensor->Start(100).ok());
  std::vector<ImuSample> first(4), second(4);
  auto a = this->sensor->Drain(first);
  auto b = this->sensor->Drain(second);
  ASSERT_TRUE(a.ok());
  ASSERT_TRUE(b.ok());
  ASSERT_GT(a.value, 0);
  ASSERT_GT(b.value, 0);
  EXPECT_NE(first[0].timestampNs, second[0].timestampNs);
}

TYPED_TEST(MotionSensorAccessContract, DrainingAnEmptyQueueIsNotAnError) {
  ASSERT_TRUE(this->sensor->Start(100).ok());
  std::vector<ImuSample> out(64);
  ASSERT_TRUE(this->sensor->Drain(out).ok());
  auto again = this->sensor->Drain(out);
  ASSERT_TRUE(again.ok());
  EXPECT_EQ(again.value, 0);
}

TYPED_TEST(MotionSensorAccessContract, RejectsANonsenseSampleRate) {
  EXPECT_EQ(this->sensor->Start(0).code, StatusCode::InvalidArgument);
}

TYPED_TEST(MotionSensorAccessContract, StoppingDropsWhatNobodyRead) {
  // Handed to the next session, readings from before the stop would start it looking the wrong way.
  ASSERT_TRUE(this->sensor->Start(100).ok());
  ASSERT_TRUE(this->sensor->Stop().ok());
  ASSERT_TRUE(this->sensor->Start(100).ok());
  std::vector<ImuSample> out(64);
  auto drained = this->sensor->Drain(out);
  ASSERT_TRUE(drained.ok());
  EXPECT_EQ(drained.value, 0);
}

TYPED_TEST(MotionSensorAccessContract, AReadingArrivesAsItWasMeasured) {
  // Different numbers throughout, since two that traded places would still look like readings.
  ImuSample measured;
  measured.timestampNs = 1'234'567'890'123;
  measured.hasAngularVelocity = true;
  measured.angularVelocity = Vec3{0.1, 0.2, 0.3};
  measured.acceleration = Vec3{1.1, 1.2, 1.3};
  measured.hasMagnetometer = false;
  measured.magneticField = Vec3{21.0, 22.0, 23.0};
  measured.hasOrientation = true;
  measured.orientation = Quat{0.5, -0.5, 0.25, 0.75};
  measured.screenAngleDeg = 90.0;

  ASSERT_TRUE(this->sensor->Stop().ok());
  ASSERT_TRUE(this->sensor->Start(100).ok());
  TypeParam::Feed(*this->sensor, measured);
  std::vector<ImuSample> out(4);
  auto drained = this->sensor->Drain(out);
  ASSERT_TRUE(drained.ok());
  ASSERT_EQ(drained.value, 1);
  const ImuSample& read = out[0];
  EXPECT_EQ(read.timestampNs, measured.timestampNs);
  EXPECT_EQ(read.hasAngularVelocity, measured.hasAngularVelocity);
  EXPECT_EQ(read.hasMagnetometer, measured.hasMagnetometer);
  EXPECT_EQ(read.hasOrientation, measured.hasOrientation);
  EXPECT_EQ(read.screenAngleDeg, measured.screenAngleDeg);
  const auto expectSame = [](const Vec3& a, const Vec3& b, const char* which) {
    EXPECT_EQ(std::tie(a.x, a.y, a.z), std::tie(b.x, b.y, b.z)) << which;
  };
  expectSame(read.angularVelocity, measured.angularVelocity, "the rate");
  expectSame(read.acceleration, measured.acceleration, "the acceleration");
  expectSame(read.magneticField, measured.magneticField, "the magnetic field");
  const Quat& a = read.orientation;
  const Quat& b = measured.orientation;
  EXPECT_EQ(std::tie(a.w, a.x, a.y, a.z), std::tie(b.w, b.x, b.y, b.z));
}

TYPED_TEST(MotionSensorAccessContract, WithoutASensorItSaysSoAndWillNotStart) {
  // Declined on iOS, or never there: no port tells the two apart (`Capabilities`).
  auto sensor = TypeParam::CreateWithoutSensor();
  EXPECT_EQ(sensor->Capabilities().value, MotionCapability::None);
  EXPECT_EQ(sensor->Start(100).code, StatusCode::SensorUnavailable);
  std::vector<ImuSample> out(4);
  EXPECT_EQ(sensor->Drain(out).status.code, StatusCode::FailedPrecondition);
}

}  // namespace
}  // namespace sphanorama
