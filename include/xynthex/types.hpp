// SPDX-License-Identifier: MIT

#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

namespace xynthex {

/// Target Xynthex server release that this client version is built and verified against.
inline constexpr std::string_view kXynthexServerVersion = "1.2.83";

/// Categorized error codes returned by all xynthex-cpp operations.
enum class ErrorCode : uint16_t {
  InvalidArgument = 1,
  ParseError = 2,
  Overflow = 3,
  BufferTooShort = 4,
  FrameTooLarge = 5,
  ProtocolError = 6,
  ChecksumMismatch = 7,
  IoError = 8,
  TlsError = 9,
  ConnectionClosed = 10,
  HttpError = 11,
  AuthRejected = 12,
  ServerRejected = 13,
  Unsupported = 14,
  Timeout = 15,
  SlowConsumer = 16,
};

/// Typed error value carried by Result<T>.
struct Error {
  ErrorCode code{ErrorCode::ProtocolError};
  std::string message;
  std::optional<uint16_t> detail_code;
  std::optional<std::string> param;
  std::optional<std::string> detail;
  std::optional<uint64_t> retry_after;
  std::optional<std::string> text{};
  std::optional<uint16_t> sub_code{};

  [[nodiscard]] static Error make(ErrorCode c, std::string msg,
                                  std::optional<uint16_t> detail_code_val = std::nullopt,
                                  std::optional<std::string> param_val = std::nullopt,
                                  std::optional<std::string> detail_val = std::nullopt,
                                  std::optional<uint64_t> retry_after_val = std::nullopt,
                                  std::optional<std::string> text_val = std::nullopt,
                                  std::optional<uint16_t> sub_code_val = std::nullopt) {
    return Error{c,
                 std::move(msg),
                 detail_code_val,
                 std::move(param_val),
                 std::move(detail_val),
                 retry_after_val,
                 std::move(text_val),
                 sub_code_val};
  }
};

template <typename T>
using Result = std::expected<T, Error>;

/// Unsigned 128-bit integer (Ticks128 on wire: lo:u64, hi:u64).
struct Uint128 {
  uint64_t lo{0};
  uint64_t hi{0};

  constexpr bool operator==(const Uint128&) const = default;
  constexpr auto operator<=>(const Uint128& rhs) const {
    if (hi != rhs.hi) {
      return hi <=> rhs.hi;
    }
    return lo <=> rhs.lo;
  }

  [[nodiscard]] static constexpr Uint128 from_u64(uint64_t v) noexcept {
    return Uint128{v, 0};
  }

  [[nodiscard]] std::string to_string() const;
  [[nodiscard]] static Result<Uint128> from_string(std::string_view text);
};

/// Signed 128-bit integer (Quanta128 on wire: lo:u64, hi:i64, two's complement).
struct Int128 {
  uint64_t lo{0};
  int64_t hi{0};

  constexpr bool operator==(const Int128&) const = default;
  constexpr auto operator<=>(const Int128& rhs) const {
    if (hi != rhs.hi) {
      return hi <=> rhs.hi;
    }
    return lo <=> rhs.lo;
  }

  [[nodiscard]] static constexpr Int128 from_i64(int64_t v) noexcept {
    return Int128{static_cast<uint64_t>(v), v < 0 ? -1 : 0};
  }

  [[nodiscard]] constexpr bool is_negative() const noexcept { return hi < 0; }

  [[nodiscard]] std::string to_string() const;
  [[nodiscard]] static Result<Int128> from_string(std::string_view text);
};

/// Fixed-point 128-bit signed decimal (Dec128 on wire: lo:u64, hi:i64, scale:u8).
/// Value equals mantissa * 10^(-scale).
struct Dec128 {
  uint64_t lo{0};
  int64_t hi{0};
  uint8_t scale{0};

  constexpr bool operator==(const Dec128&) const = default;

  [[nodiscard]] static constexpr Dec128 from_parts(uint64_t lo_val, int64_t hi_val,
                                                   uint8_t scale_val) noexcept {
    return Dec128{lo_val, hi_val, scale_val};
  }

  [[nodiscard]] Int128 mantissa() const noexcept { return Int128{lo, hi}; }
  [[nodiscard]] std::string to_string() const;
  [[nodiscard]] static Result<Dec128> from_string(std::string_view text);
};

/// Unified Xynthex reason codes (S1, 0..36).
enum class ReasonCode : uint8_t {
  UnknownInstrument = 0,
  NotActive = 1,
  DuplicateClOrdId = 2,
  QuantityOutOfRange = 3,
  ZeroPrice = 4,
  ZeroQuantity = 5,
  RateLimited = 6,
  InsufficientCollateral = 7,
  AdmissionOther = 8,
  NoOppositePrice = 9,
  CollarOverflow = 10,
  OrderIdExhausted = 11,
  BookRefused = 12,
  PriceBand = 13,
  LeafRefused = 14,
  UnknownOrder = 15,
  NotOwner = 16,
  SessionNotOpen = 17,
  SessionAccountMismatch = 18,
  IngressFull = 19,
  SessionLimit = 20,
  InvalidClOrdId = 21,
  InvalidPrice = 22,
  InvalidQuantity = 23,
  UnknownOrderRef = 24,
  Unsupported = 25,
  RunEnded = 26,
  NotLoggedOn = 27,
  NotAuthorized = 28,
  UnknownAccount = 29,
  NotExternal = 30,
  ReduceOnly = 31,
  PostOnlyWouldCross = 32,
  ReduceOnlyWouldIncrease = 33,
  UnknownPosition = 34,
  PositionSide = 35,
  InvalidDisplayQty = 36,
};

[[nodiscard]] std::string_view reason_code_name(ReasonCode code) noexcept;
[[nodiscard]] inline std::string_view to_string(ReasonCode code) noexcept {
  return reason_code_name(code);
}
[[nodiscard]] std::optional<ReasonCode> reason_code_from_u16(uint16_t raw) noexcept;

/// Why an order ended cancelled (matches SBE OrderDone.cancelReason 0..12).
enum class CancelReason : uint8_t {
  Requested = 0,
  IocRemainder = 1,
  EngineAbort = 2,
  ResidualRefused = 3,
  SelfTradePrevention = 4,
  MassCancel = 5,
  Liquidation = 6,
  AutoDeleverage = 7,
  ReplaceRejected = 8,
  SessionClose = 9,
  ReduceOnly = 10,
  Expired = 11,
  PriceBand = 12,
};

[[nodiscard]] std::string_view cancel_reason_name(CancelReason reason) noexcept;
[[nodiscard]] inline std::string_view to_string(CancelReason reason) noexcept {
  return cancel_reason_name(reason);
}
[[nodiscard]] std::optional<CancelReason> cancel_reason_from_u8(uint8_t raw) noexcept;
[[nodiscard]] std::string_view cancel_reason_to_ws(CancelReason reason) noexcept;

/// Why a trigger request was rejected (matches SBE TriggerRejected.reason 0..8).
enum class TriggerReject : uint8_t {
  UnknownAccount = 0,
  UnknownInstrument = 1,
  Invalid = 2,
  DuplicateClOrdId = 3,
  UnknownTrigger = 4,
  NotOwner = 5,
  Session = 6,
  QuantityOutOfRange = 7,
  PositionSide = 8,
};

[[nodiscard]] std::string_view trigger_reject_name(TriggerReject reason) noexcept;
[[nodiscard]] inline std::string_view to_string(TriggerReject reason) noexcept {
  return trigger_reject_name(reason);
}
[[nodiscard]] std::optional<TriggerReject> trigger_reject_from_u8(uint8_t raw) noexcept;

/// Execution instruction bitmask flags for SBE NewOrder (101) execInst.
inline constexpr uint8_t kExecInstPostOnly = 0x01U;
inline constexpr uint8_t kExecInstReduceOnly = 0x02U;
inline constexpr uint8_t kExecInstLongLeg = 0x04U;
inline constexpr uint8_t kExecInstShortLeg = 0x08U;

/// Account position mode (ADR 0028).
enum class PositionMode : uint8_t {
  OneWay = 0,
  Hedge = 1,
};

/// Derivative position leg in hedge mode (ADR 0028).
enum class PositionSide : uint8_t {
  Long = 1,
  Short = 2,
};

/// Reason a position mode change was rejected (HTTP 409 / WS positionModeRejected).
enum class PositionModeRejectReason : uint8_t {
  OpenPosition = 0,
  LiveOrder = 1,
  OpenTrigger = 2,
  UnknownAccount = 3,
};

[[nodiscard]] std::string_view to_string(PositionMode mode) noexcept;
[[nodiscard]] Result<PositionMode> parse_position_mode(std::string_view s);

[[nodiscard]] std::string_view to_string(PositionSide side) noexcept;
[[nodiscard]] Result<PositionSide> parse_position_side(std::string_view s);

[[nodiscard]] std::string_view to_string(PositionModeRejectReason reason) noexcept;
[[nodiscard]] std::optional<PositionModeRejectReason> parse_position_mode_reject_reason(
    std::string_view s) noexcept;

/// SBE uint8_t wire conversion for positionSide (0 = none, 1 = long, 2 = short).
[[nodiscard]] uint8_t position_side_to_sbe(std::optional<PositionSide> side) noexcept;
[[nodiscard]] Result<std::optional<PositionSide>> position_side_from_sbe(uint8_t raw);

/// SBE NewOrder (101) execInst bitmask conversion for positionSide (0 = none, 4 = long, 8 = short).
[[nodiscard]] uint8_t position_side_to_exec_inst(std::optional<PositionSide> side) noexcept;
[[nodiscard]] Result<std::optional<PositionSide>> position_side_from_exec_inst(uint8_t exec_inst);

/// Scope for mass cancel requests and reports.
enum class MassCancelScope : uint8_t {
  All = 0,
  Instrument = 1,
};

/// Side filter for mass cancel requests and reports.
enum class MassCancelSide : uint8_t {
  Buy = 0,
  Sell = 1,
  Both = 2,
};

/// Outcome of a mass cancel request.
enum class MassCancelOutcome : uint8_t {
  Applied = 0,
  Rejected = 1,
};

/// Order side.
enum class Side : uint8_t {
  Buy = 1,
  Sell = 2,
};

[[nodiscard]] std::string_view side_to_ws(Side side) noexcept;
[[nodiscard]] char side_to_fix(Side side) noexcept;
[[nodiscard]] Result<Side> side_from_ws(std::string_view s);

/// FIX 4.4 PositionEffect (tag 77) helpers (Buy+Long='O', Buy+Short='C', Sell+Long='C', Sell+Short='O').
[[nodiscard]] char position_effect_to_fix(Side side, PositionSide position_side) noexcept;
[[nodiscard]] Result<PositionSide> position_side_from_fix(Side side, char position_effect);

/// Order type.
enum class OrdType : uint8_t {
  Limit = 1,
  Market = 2,
};

[[nodiscard]] std::string_view ord_type_to_ws(OrdType t) noexcept;
[[nodiscard]] Result<OrdType> ord_type_from_ws(std::string_view s);

/// Time in force.
enum class TimeInForce : uint8_t {
  None = 0,
  Gtc = 1,
  Ioc = 2,
  Fok = 3,
};

[[nodiscard]] std::string_view tif_to_ws(TimeInForce tif) noexcept;
[[nodiscard]] Result<TimeInForce> tif_from_ws(std::string_view s);

/// Cancel-on-disconnect policy.
enum class CancelOnDisconnect : uint8_t {
  AccountDefault = 0,
  On = 1,
  Off = 2,
};

[[nodiscard]] std::string_view cod_to_ws(CancelOnDisconnect cod) noexcept;

/// Identifier selector for cancel/replace requests.
enum class CancelBy : uint8_t {
  OrderId = 1,
  ClOrdId = 2,
};

[[nodiscard]] std::string_view cancel_by_to_ws(CancelBy by) noexcept;

/// Trigger price source.
enum class TriggerSource : uint8_t {
  Last = 1,
  Mark = 2,
  Index = 3,
};

[[nodiscard]] std::string_view trigger_source_to_ws(TriggerSource src) noexcept;

/// Trigger comparison operator.
enum class TriggerOp : uint8_t {
  AtOrAbove = 1,
  AtOrBelow = 2,
};

[[nodiscard]] std::string_view trigger_op_to_ws(TriggerOp op) noexcept;

/// Market data and account subscription scopes.
enum class SubScope : uint8_t {
  Instruments = 1,
  All = 2,
  Reference = 3,
  Definitions = 4,
  Account = 5,
};

[[nodiscard]] std::string_view sub_scope_to_ws(SubScope scope) noexcept;

/// Exact unsigned 64-bit integer parser (no sign, no leading whitespace).
[[nodiscard]] Result<uint64_t> parse_u64(std::string_view text);

/// Exact signed 64-bit integer parser.
[[nodiscard]] Result<int64_t> parse_i64(std::string_view text);

}  // namespace xynthex
