#pragma once

#include <utility>
#include <variant>

namespace aegis {

// Minimal typed-result type: operations that can fail return Result<T, E>
// with an explicit error code and message. No exceptions are used for
// expected market-state failures; the only throw sites in OrderBook are
// internal lifecycle-invariant violations, which are programming errors.
template <typename E>
struct Fail {
  E code;
  const char* message;
};

template <typename T, typename E>
class Result {
 public:
  Result(T value) : v_(std::move(value)) {}
  Result(Fail<E> failure) : v_(failure) {}

  bool is_ok() const { return std::holds_alternative<T>(v_); }
  const T& value() const { return std::get<T>(v_); }
  E error() const { return std::get<Fail<E>>(v_).code; }
  const char* error_message() const { return std::get<Fail<E>>(v_).message; }

 private:
  std::variant<T, Fail<E>> v_;
};

enum class SubmitError {
  DuplicateOrderId,  // id active, or previously used while history retained
  InvalidPrice,       // price below instrument minimum
  InvalidQuantity,    // quantity below instrument minimum
};

enum class CancelError {
  NotFound,        // unknown id, or order already terminal
  ZeroRemaining,   // defensive: resting order with no remaining quantity
};

enum class MutationError {
  NotFound,         // unknown id, or order already terminal
  Overfill,         // requested quantity exceeds remaining
  InvalidQuantity,  // non-positive quantity
};

}  // namespace aegis
