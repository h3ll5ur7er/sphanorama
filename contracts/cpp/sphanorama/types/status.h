#pragma once

#include <cstdint>
#include <string>
#include <utility>

namespace sphanorama {

// No exceptions cross a layer boundary; every fallible call returns Result<T>.
enum class StatusCode : uint16_t {
  Ok = 0,
  InvalidArgument,
  NotFound,
  FailedPrecondition,
  Cancelled,
  Unsupported,
  SensorPermissionDenied,
  SensorUnavailable,
  CameraUnavailable,
  FrameStoreExhausted,
  StorageQuotaExceeded,
  Busy,                         // something this needs is in use: the same call works later
  RegistrationFailed,
  InsufficientCoverage,
  CodecFailure,
  Internal,
  NotAimed,                     // the sensor gives no direction, or the camera points off the cell
};

// Neither can be dropped without a cast to void, which says that it was meant. Marked here and not
// where they are defined, because the generator that mirrors them reads a bare `struct Status {`.
struct [[nodiscard]] Status;
template <typename T>
struct [[nodiscard]] Result;

struct Status {
  StatusCode code = StatusCode::Ok;
  std::string component;        // which service reported it
  std::string detail;           // human-readable, never parsed
  bool ok() const { return code == StatusCode::Ok; }
  static Status Ok() { return {}; }
};

template <typename T>
struct Result {
  Status status;
  T value{};

  // Not a success, and nor is one made from an Ok status: the value would be a zero that reads like
  // an answer.
  Result() : Result(Status::Ok()) {}
  // Implicit on purpose: `return someFailedStatus;` from a Result-returning function is the
  // single most common line in error handling here, and spelling it out adds nothing.
  Result(Status s) : status(std::move(s)) {
    if (status.ok()) status = Status{StatusCode::Internal, "Result", "no value was given"};
  }
  Result(Status s, T v) : status(std::move(s)), value(std::move(v)) {}

  bool ok() const { return status.ok(); }
};


// Constructing results. `Ok(v)` and `Err<T>(...)` keep call sites readable; SPH_TRY unwraps a
// Result or propagates its Status, which is what makes a chain of fallible calls tolerable
// without exceptions.
template <typename T>
inline Result<T> Ok(T value) { return Result<T>{Status::Ok(), std::move(value)}; }

template <typename T>
inline Result<T> Err(StatusCode code, const char* component, std::string detail = {}) {
  return Result<T>{Status{code, component, std::move(detail)}};
}

inline Status Fail(StatusCode code, const char* component, std::string detail = {}) {
  return Status{code, component, std::move(detail)};
}

#define SPH_CONCAT_INNER(a, b) a##b
#define SPH_CONCAT(a, b) SPH_CONCAT_INNER(a, b)

// Usage: SPH_TRY(auto plan, planner.Plan(spec, lens));
// Works in any function returning Status or Result<U>.
#define SPH_TRY(decl, expr)                                             \
  auto SPH_CONCAT(sph_try_, __LINE__) = (expr);                         \
  if (!SPH_CONCAT(sph_try_, __LINE__).ok())                             \
    return SPH_CONCAT(sph_try_, __LINE__).status;                       \
  decl = std::move(SPH_CONCAT(sph_try_, __LINE__).value)

}  // namespace sphanorama
