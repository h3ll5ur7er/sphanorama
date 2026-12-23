#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

// Wire primitives for the generated boundary codec. Written by hand, because the bounds checks are
// here, and everything above them is generated from the contracts so that the two sides cannot
// disagree.
//
// Little-endian, as every platform this runs on is; the page reads through a DataView that says so.
//
// Reader never throws and never reads past the end. A payload cut short or made up sets `failed`,
// every read after it answers zero, and callers ask ok() once at the end (ADR 0006).
namespace sphanorama::wire {

class Writer {
 public:
  void PutBool(bool v) { bytes_.push_back(v ? 1u : 0u); }

  void PutI32(int32_t v) { Raw(&v, sizeof(v)); }
  void PutU64(uint64_t v) { Raw(&v, sizeof(v)); }
  void PutF64(double v) { Raw(&v, sizeof(v)); }

  void PutString(std::string_view v) {
    PutI32(static_cast<int32_t>(v.size()));
    bytes_.insert(bytes_.end(), v.begin(), v.end());
  }

  void PutBytes(const std::vector<uint8_t>& v) {
    PutI32(static_cast<int32_t>(v.size()));
    bytes_.insert(bytes_.end(), v.begin(), v.end());
  }

  void PutCount(size_t count) { PutI32(static_cast<int32_t>(count)); }

  const std::vector<uint8_t>& bytes() const { return bytes_; }

  // For a holder that outlives the writer, as the facade's result does: a copy would keep the
  // capacity of the largest answer it ever held, an 8 MB panorama preview, for the rest of the
  // session.
  std::vector<uint8_t> Take() && { return std::move(bytes_); }

 private:
  void Raw(const void* source, size_t size) {
    const size_t at = bytes_.size();
    bytes_.resize(at + size);
    std::memcpy(bytes_.data() + at, source, size);
  }

  std::vector<uint8_t> bytes_;
};

// Whether a double can become a uint64_t identifier without undefined behaviour.
//
// Every number from JavaScript is a double, and an id comes in by more than one door: off the wire,
// and from the keys IndexedDB happens to hold, which may be older than this build. The upper bound
// is the largest double below 2^64.
inline bool IsRepresentableId(double raw) {
  return raw >= 0.0 && raw <= 18446744073709549568.0 && raw == std::trunc(raw);
}

// Whether a double can become an integer of type T without undefined behaviour, which NaN, an
// infinity, a fraction and anything outside T's range would be.
//
// Up to four bytes only, since both bounds are then doubles exactly. 2^63 - 1 is not one, and a
// bound that rounds up lets through the one value it is there to stop.
template <typename T>
inline bool IsRepresentableInteger(double raw) {
  static_assert(std::is_integral_v<T>, "this is for integers");
  static_assert(sizeof(T) <= 4, "a wider integer needs GetId's treatment: its bounds are not "
                                "exactly representable as doubles");
  return raw == std::trunc(raw) &&
         raw >= static_cast<double>(std::numeric_limits<T>::lowest()) &&
         raw <= static_cast<double>(std::numeric_limits<T>::max());
}

// Whether a double can become an int64_t without undefined behaviour. The largest int64_t rounds up
// to 2^63 as a double, so the comparison is with 2^63 itself, strictly; the smallest is exactly
// -2^63.
inline bool IsRepresentableInt64(double raw) {
  constexpr double kTwoToThe63 = 9223372036854775808.0;
  return raw == std::trunc(raw) && raw >= -kTwoToThe63 && raw < kTwoToThe63;
}

class Reader {
 public:
  Reader(const uint8_t* data, size_t size) : data_(data), size_(size) {}

  bool ok() const { return !failed_; }

  bool GetBool() {
    const uint8_t byte = RawByte();
    return byte != 0u;
  }

  int32_t GetI32() { return Raw<int32_t>(); }
  uint64_t GetU64() { return Raw<uint64_t>(); }
  double GetF64() { return Raw<double>(); }

  std::string GetString() {
    const int32_t length = GetI32();
    if (failed_ || length < 0 || static_cast<size_t>(length) > size_ - at_) {
      failed_ = true;
      return {};
    }
    std::string out(reinterpret_cast<const char*>(data_ + at_), static_cast<size_t>(length));
    at_ += static_cast<size_t>(length);
    return out;
  }

  std::vector<uint8_t> GetBytes() {
    const int32_t length = GetI32();
    if (failed_ || length < 0 || static_cast<size_t>(length) > size_ - at_) {
      failed_ = true;
      return {};
    }
    std::vector<uint8_t> out(data_ + at_, data_ + at_ + static_cast<size_t>(length));
    at_ += static_cast<size_t>(length);
    return out;
  }

  // A number that has to become an integer. One that the conversion is not defined for fails the
  // reader, and the facade answers "malformed arguments".
  template <typename T>
  T GetInteger() {
    const double raw = GetF64();
    if (failed_) return 0;
    if (!IsRepresentableInteger<T>(raw)) {
      failed_ = true;
      return 0;
    }
    return static_cast<T>(raw);
  }

  int64_t GetInt64() {
    const double raw = GetF64();
    if (failed_) return 0;
    if (!IsRepresentableInt64(raw)) {
      failed_ = true;
      return 0;
    }
    return static_cast<int64_t>(raw);
  }

  uint64_t GetId() {
    const double raw = GetF64();
    if (failed_) return 0;
    if (!IsRepresentableId(raw)) {
      failed_ = true;
      return 0;
    }
    return static_cast<uint64_t>(raw);
  }

  // How many elements follow, checked against the bytes that are left before anybody reserves room
  // for them.
  size_t GetCount(size_t minimumBytesPerElement) {
    const int32_t count = GetI32();
    if (failed_ || count < 0) {
      failed_ = true;
      return 0;
    }
    // Divided and not multiplied: `size_t` is 32 bits on wasm32, so 37675152 elements of 114 bytes
    // multiply to 2^32 + 32, and a payload of 40 bytes would get a vector of 37 million.
    const size_t minimum = minimumBytesPerElement ? minimumBytesPerElement : 1u;
    if (static_cast<size_t>(count) > (size_ - at_) / minimum) {
      failed_ = true;
      return 0;
    }
    return static_cast<size_t>(count);
  }

 private:
  uint8_t RawByte() {
    if (failed_ || at_ + 1 > size_) {
      failed_ = true;
      return 0;
    }
    return data_[at_++];
  }

  template <typename T>
  T Raw() {
    if (failed_ || at_ + sizeof(T) > size_) {
      failed_ = true;
      return T{};
    }
    T value{};
    std::memcpy(&value, data_ + at_, sizeof(T));
    at_ += sizeof(T);
    return value;
  }

  const uint8_t* data_;
  size_t size_;
  size_t at_ = 0;
  bool failed_ = false;
};

}  // namespace sphanorama::wire
