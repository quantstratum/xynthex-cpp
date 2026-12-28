// SPDX-License-Identifier: MIT

#include "xynthex/types.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <limits>

namespace xynthex {
namespace {

// Divide a 128-bit unsigned value (hi, lo) by 10, returning remainder in [0, 9].
uint32_t divmod10_u128(uint64_t& hi, uint64_t& lo) noexcept {
  const uint64_t hi_q = hi / 10ULL;
  const uint64_t hi_r = hi % 10ULL;
  hi = hi_q;

  // Split lo into two 32-bit halves to divide ((hi_r << 64) + lo) by 10 without __uint128_t.
  const uint64_t lo_hi = lo >> 32U;
  const uint64_t lo_lo = lo & 0xFFFFFFFFULL;

  const uint64_t mid = (hi_r << 32U) | lo_hi;
  const uint64_t mid_q = mid / 10ULL;
  const uint64_t mid_r = mid % 10ULL;

  const uint64_t low = (mid_r << 32U) | lo_lo;
  const uint64_t low_q = low / 10ULL;
  const uint64_t low_r = low % 10ULL;

  lo = (mid_q << 32U) | low_q;
  return static_cast<uint32_t>(low_r);
}

// Multiply (hi, lo) by 10 and add digit; returns false on overflow.
bool mul10_add_u128(uint64_t& hi, uint64_t& lo, uint64_t digit) noexcept {
  // Multiply by 10 using (x * 8) + (x * 2) with explicit carry checks.
  auto shl_checked = [](uint64_t h, uint64_t l, unsigned shift, uint64_t& out_h,
                        uint64_t& out_l) noexcept -> bool {
    if ((h >> (64U - shift)) != 0ULL) {
      return false;
    }
    out_h = (h << shift) | (l >> (64U - shift));
    out_l = l << shift;
    return true;
  };

  uint64_t h8 = 0;
  uint64_t l8 = 0;
  uint64_t h2 = 0;
  uint64_t l2 = 0;
  if (!shl_checked(hi, lo, 3U, h8, l8) || !shl_checked(hi, lo, 1U, h2, l2)) {
    return false;
  }

  uint64_t sum_l = l8 + l2;
  uint64_t carry = (sum_l < l8) ? 1ULL : 0ULL;
  if (h8 > std::numeric_limits<uint64_t>::max() - h2) {
    return false;
  }
  uint64_t sum_h = h8 + h2;
  if (carry > 0ULL) {
    if (sum_h == std::numeric_limits<uint64_t>::max()) {
      return false;
    }
    sum_h += 1ULL;
  }

  uint64_t final_l = sum_l + digit;
  uint64_t carry2 = (final_l < sum_l) ? 1ULL : 0ULL;
  if (carry2 > 0ULL) {
    if (sum_h == std::numeric_limits<uint64_t>::max()) {
      return false;
    }
    sum_h += 1ULL;
  }

  hi = sum_h;
  lo = final_l;
  return true;
}

std::string u128_to_decimal(uint64_t hi, uint64_t lo) {
  if (hi == 0ULL && lo == 0ULL) {
    return "0";
  }
  std::string digits;
  digits.reserve(40);
  while (hi != 0ULL || lo != 0ULL) {
    const uint32_t rem = divmod10_u128(hi, lo);
    digits.push_back(static_cast<char>('0' + rem));
  }
  std::reverse(digits.begin(), digits.end());
  return digits;
}

// Compute two's complement magnitude of signed 128-bit integer (hi, lo).
Uint128 i128_magnitude(uint64_t lo, int64_t hi) noexcept {
  if (hi >= 0) {
    return Uint128{lo, static_cast<uint64_t>(hi)};
  }
  const uint64_t inv_lo = ~lo;
  const uint64_t inv_hi = ~static_cast<uint64_t>(hi);
  const uint64_t mag_lo = inv_lo + 1ULL;
  const uint64_t carry = (mag_lo == 0ULL) ? 1ULL : 0ULL;
  return Uint128{mag_lo, inv_hi + carry};
}

// Negate magnitude into two's complement signed 128-bit integer.
Int128 negate_u128_to_i128(Uint128 mag) noexcept {
  const uint64_t inv_lo = ~mag.lo;
  const uint64_t inv_hi = ~mag.hi;
  const uint64_t res_lo = inv_lo + 1ULL;
  const uint64_t carry = (res_lo == 0ULL) ? 1ULL : 0ULL;
  return Int128{res_lo, static_cast<int64_t>(inv_hi + carry)};
}

}  // namespace

std::string Uint128::to_string() const { return u128_to_decimal(hi, lo); }

Result<Uint128> Uint128::from_string(std::string_view text) {
  if (text.empty()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "empty uint128 string"));
  }
  uint64_t res_hi = 0;
  uint64_t res_lo = 0;
  for (char ch : text) {
    if (ch < '0' || ch > '9') {
      return std::unexpected(Error::make(ErrorCode::ParseError, "invalid digit in uint128"));
    }
    if (!mul10_add_u128(res_hi, res_lo, static_cast<uint64_t>(ch - '0'))) {
      return std::unexpected(Error::make(ErrorCode::Overflow, "uint128 overflow"));
    }
  }
  return Uint128{res_lo, res_hi};
}

std::string Int128::to_string() const {
  const Uint128 mag = i128_magnitude(lo, hi);
  std::string out = mag.to_string();
  if (is_negative()) {
    out.insert(out.begin(), '-');
  }
  return out;
}

Result<Int128> Int128::from_string(std::string_view text) {
  if (text.empty()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "empty int128 string"));
  }
  bool negative = false;
  if (text.front() == '-') {
    negative = true;
    text.remove_prefix(1);
  }
  auto mag = Uint128::from_string(text);
  if (!mag) {
    return std::unexpected(mag.error());
  }
  constexpr uint64_t kSignBit = 1ULL << 63U;
  if (!negative) {
    if ((mag->hi & kSignBit) != 0ULL) {
      return std::unexpected(Error::make(ErrorCode::Overflow, "int128 positive overflow"));
    }
    return Int128{mag->lo, static_cast<int64_t>(mag->hi)};
  }
  if (mag->hi > kSignBit || (mag->hi == kSignBit && mag->lo != 0ULL)) {
    return std::unexpected(Error::make(ErrorCode::Overflow, "int128 negative overflow"));
  }
  if (mag->hi == 0ULL && mag->lo == 0ULL) {
    return Int128{0, 0};
  }
  return negate_u128_to_i128(*mag);
}

std::string Dec128::to_string() const {
  const bool neg = hi < 0;
  const Uint128 mag = i128_magnitude(lo, hi);
  std::string digits = mag.to_string();

  std::string result;
  if (neg && !(mag.hi == 0ULL && mag.lo == 0ULL)) {
    result.push_back('-');
  }

  if (scale == 0U) {
    result.append(digits);
    return result;
  }

  const size_t sc = static_cast<size_t>(scale);
  if (digits.size() <= sc) {
    result.append("0.");
    result.append(sc - digits.size(), '0');
    result.append(digits);
  } else {
    const size_t split = digits.size() - sc;
    result.append(digits.substr(0, split));
    result.push_back('.');
    result.append(digits.substr(split));
  }
  return result;
}

Result<Dec128> Dec128::from_string(std::string_view text) {
  if (text.empty()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "empty dec128 string"));
  }
  bool negative = false;
  if (text.front() == '-') {
    negative = true;
    text.remove_prefix(1);
  }
  if (text.empty()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "missing digits in dec128"));
  }

  const size_t dot = text.find('.');
  std::string combined;
  uint8_t sc = 0;

  if (dot == std::string_view::npos) {
    combined.assign(text);
  } else {
    const std::string_view int_part = text.substr(0, dot);
    const std::string_view frac_part = text.substr(dot + 1);
    if (int_part.empty() || frac_part.empty()) {
      return std::unexpected(Error::make(ErrorCode::ParseError, "malformed decimal point"));
    }
    if (frac_part.find('.') != std::string_view::npos) {
      return std::unexpected(Error::make(ErrorCode::ParseError, "multiple decimal points"));
    }
    if (frac_part.size() > 38U) {
      return std::unexpected(Error::make(ErrorCode::Overflow, "dec128 scale exceeds 38"));
    }
    sc = static_cast<uint8_t>(frac_part.size());
    combined.reserve(int_part.size() + frac_part.size());
    combined.append(int_part);
    combined.append(frac_part);
  }

  std::string signed_str = negative ? ("-" + combined) : combined;
  auto mant = Int128::from_string(signed_str);
  if (!mant) {
    return std::unexpected(mant.error());
  }
  return Dec128{mant->lo, mant->hi, sc};
}

std::string_view reason_code_name(ReasonCode code) noexcept {
  static constexpr std::array<std::string_view, 37> kNames = {
      "UnknownInstrument",       "NotActive",              "DuplicateClOrdId",
      "QuantityOutOfRange",      "ZeroPrice",              "ZeroQuantity",
      "RateLimited",             "InsufficientCollateral", "AdmissionOther",
      "NoOppositePrice",         "CollarOverflow",         "OrderIdExhausted",
      "BookRefused",             "PriceBand",              "LeafRefused",
      "UnknownOrder",            "NotOwner",               "SessionNotOpen",
      "SessionAccountMismatch",  "IngressFull",            "SessionLimit",
      "InvalidClOrdId",          "InvalidPrice",           "InvalidQuantity",
      "UnknownOrderRef",         "Unsupported",            "RunEnded",
      "NotLoggedOn",             "NotAuthorized",          "UnknownAccount",
      "NotExternal",             "ReduceOnly",             "PostOnlyWouldCross",
      "ReduceOnlyWouldIncrease", "UnknownPosition",        "PositionSide",
      "InvalidDisplayQty",
  };
  const auto idx = static_cast<size_t>(code);
  if (idx < kNames.size()) {
    return kNames[idx];
  }
  return "Unknown";
}

std::optional<ReasonCode> reason_code_from_u16(uint16_t raw) noexcept {
  if (raw <= 36U) {
    return static_cast<ReasonCode>(raw);
  }
  return std::nullopt;
}

std::string_view trigger_reject_name(TriggerReject reason) noexcept {
  static constexpr std::array<std::string_view, 9> kNames = {
      "UnknownAccount",   "UnknownInstrument", "Invalid",
      "DuplicateClOrdId", "UnknownTrigger",    "NotOwner",
      "Session",          "QuantityOutOfRange", "PositionSide",
  };
  const auto idx = static_cast<size_t>(reason);
  if (idx < kNames.size()) {
    return kNames[idx];
  }
  return "Unknown";
}

std::optional<TriggerReject> trigger_reject_from_u8(uint8_t raw) noexcept {
  if (raw <= 8U) {
    return static_cast<TriggerReject>(raw);
  }
  return std::nullopt;
}

std::string_view to_string(PositionMode mode) noexcept {
  return mode == PositionMode::Hedge ? "hedge" : "oneWay";
}

Result<PositionMode> parse_position_mode(std::string_view s) {
  std::string lower;
  lower.reserve(s.size());
  for (char ch : s) {
    lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
  }
  if (lower == "oneway") {
    return PositionMode::OneWay;
  }
  if (lower == "hedge") {
    return PositionMode::Hedge;
  }
  return std::unexpected(Error::make(ErrorCode::ParseError, "invalid position mode string"));
}

std::string_view to_string(PositionSide side) noexcept {
  return side == PositionSide::Short ? "short" : "long";
}

Result<PositionSide> parse_position_side(std::string_view s) {
  std::string lower;
  lower.reserve(s.size());
  for (char ch : s) {
    lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
  }
  if (lower == "long") {
    return PositionSide::Long;
  }
  if (lower == "short") {
    return PositionSide::Short;
  }
  return std::unexpected(Error::make(ErrorCode::ParseError, "invalid positionSide string"));
}

std::string_view to_string(PositionModeRejectReason reason) noexcept {
  switch (reason) {
    case PositionModeRejectReason::OpenPosition:
      return "OpenPosition";
    case PositionModeRejectReason::LiveOrder:
      return "LiveOrder";
    case PositionModeRejectReason::OpenTrigger:
      return "OpenTrigger";
    case PositionModeRejectReason::UnknownAccount:
      return "UnknownAccount";
  }
  return "Unknown";
}

std::optional<PositionModeRejectReason> parse_position_mode_reject_reason(
    std::string_view s) noexcept {
  const size_t colon = s.find(':');
  if (colon != std::string_view::npos) {
    s = s.substr(0, colon);
  }
  if (s == "OpenPosition") {
    return PositionModeRejectReason::OpenPosition;
  }
  if (s == "LiveOrder") {
    return PositionModeRejectReason::LiveOrder;
  }
  if (s == "OpenTrigger") {
    return PositionModeRejectReason::OpenTrigger;
  }
  if (s == "UnknownAccount") {
    return PositionModeRejectReason::UnknownAccount;
  }
  return std::nullopt;
}

uint8_t position_side_to_sbe(std::optional<PositionSide> side) noexcept {
  if (!side.has_value()) {
    return 0U;
  }
  return static_cast<uint8_t>(*side);
}

Result<std::optional<PositionSide>> position_side_from_sbe(uint8_t raw) {
  switch (raw) {
    case 0U:
      return std::nullopt;
    case 1U:
      return PositionSide::Long;
    case 2U:
      return PositionSide::Short;
    default:
      return std::unexpected(Error::make(ErrorCode::ParseError, "invalid SBE positionSide value"));
  }
}

uint8_t position_side_to_exec_inst(std::optional<PositionSide> side) noexcept {
  if (!side.has_value()) {
    return 0U;
  }
  return *side == PositionSide::Long ? kExecInstLongLeg : kExecInstShortLeg;
}

Result<std::optional<PositionSide>> position_side_from_exec_inst(uint8_t exec_inst) {
  const bool is_long = (exec_inst & kExecInstLongLeg) != 0U;
  const bool is_short = (exec_inst & kExecInstShortLeg) != 0U;
  if (is_long && is_short) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "conflicting SBE execInst leg bits (long and short)"));
  }
  if (is_long) {
    return PositionSide::Long;
  }
  if (is_short) {
    return PositionSide::Short;
  }
  return std::nullopt;
}

std::string_view cancel_reason_name(CancelReason reason) noexcept {
  static constexpr std::array<std::string_view, 13> kNames = {
      "Requested",           "IocRemainder",  "EngineAbort",  "ResidualRefused",
      "SelfTradePrevention", "MassCancel",    "Liquidation",  "AutoDeleverage",
      "ReplaceRejected",     "SessionClose",  "ReduceOnly",   "Expired",
      "PriceBand",
  };
  const auto idx = static_cast<size_t>(reason);
  if (idx < kNames.size()) {
    return kNames[idx];
  }
  return "Unknown";
}

std::optional<CancelReason> cancel_reason_from_u8(uint8_t raw) noexcept {
  if (raw <= 12U) {
    return static_cast<CancelReason>(raw);
  }
  return std::nullopt;
}

std::string_view cancel_reason_to_ws(CancelReason reason) noexcept {
  static constexpr std::array<std::string_view, 13> kWsNames = {
      "requested",           "iocRemainder",  "engineAbort",  "residualRefused",
      "selfTradePrevention", "massCancel",    "liquidation",  "autoDeleverage",
      "replaceRejected",     "sessionClose",  "reduceOnly",   "expired",
      "priceBand",
  };
  const auto idx = static_cast<size_t>(reason);
  if (idx < kWsNames.size()) {
    return kWsNames[idx];
  }
  return "requested";
}

std::string_view side_to_ws(Side side) noexcept {
  return side == Side::Buy ? "buy" : "sell";
}

char side_to_fix(Side side) noexcept { return side == Side::Buy ? '1' : '2'; }

Result<Side> side_from_ws(std::string_view s) {
  if (s == "buy") {
    return Side::Buy;
  }
  if (s == "sell") {
    return Side::Sell;
  }
  return std::unexpected(Error::make(ErrorCode::ParseError, "invalid side string"));
}

char position_effect_to_fix(Side side, PositionSide position_side) noexcept {
  if (side == Side::Buy) {
    return position_side == PositionSide::Long ? 'O' : 'C';
  }
  return position_side == PositionSide::Long ? 'C' : 'O';
}

Result<PositionSide> position_side_from_fix(Side side, char position_effect) {
  if (position_effect == 'O') {
    return side == Side::Buy ? PositionSide::Long : PositionSide::Short;
  }
  if (position_effect == 'C') {
    return side == Side::Buy ? PositionSide::Short : PositionSide::Long;
  }
  return std::unexpected(Error::make(ErrorCode::ParseError, "invalid FIX PositionEffect value"));
}

std::string_view ord_type_to_ws(OrdType t) noexcept {
  return t == OrdType::Limit ? "limit" : "market";
}

Result<OrdType> ord_type_from_ws(std::string_view s) {
  if (s == "limit") {
    return OrdType::Limit;
  }
  if (s == "market") {
    return OrdType::Market;
  }
  return std::unexpected(Error::make(ErrorCode::ParseError, "invalid ordType string"));
}

std::string_view tif_to_ws(TimeInForce tif) noexcept {
  switch (tif) {
    case TimeInForce::None:
      return "";
    case TimeInForce::Gtc:
      return "gtc";
    case TimeInForce::Ioc:
      return "ioc";
    case TimeInForce::Fok:
      return "fok";
  }
  return "";
}

Result<TimeInForce> tif_from_ws(std::string_view s) {
  if (s.empty()) {
    return TimeInForce::None;
  }
  if (s == "gtc") {
    return TimeInForce::Gtc;
  }
  if (s == "ioc") {
    return TimeInForce::Ioc;
  }
  if (s == "fok") {
    return TimeInForce::Fok;
  }
  return std::unexpected(Error::make(ErrorCode::ParseError, "invalid tif string"));
}

std::string_view cod_to_ws(CancelOnDisconnect cod) noexcept {
  switch (cod) {
    case CancelOnDisconnect::AccountDefault:
      return "accountDefault";
    case CancelOnDisconnect::On:
      return "on";
    case CancelOnDisconnect::Off:
      return "off";
  }
  return "accountDefault";
}

std::string_view cancel_by_to_ws(CancelBy by) noexcept {
  return by == CancelBy::OrderId ? "orderId" : "clOrdId";
}

std::string_view trigger_source_to_ws(TriggerSource src) noexcept {
  switch (src) {
    case TriggerSource::Last:
      return "last";
    case TriggerSource::Mark:
      return "mark";
    case TriggerSource::Index:
      return "index";
  }
  return "last";
}

std::string_view trigger_op_to_ws(TriggerOp op) noexcept {
  return op == TriggerOp::AtOrAbove ? "atOrAbove" : "atOrBelow";
}

std::string_view sub_scope_to_ws(SubScope scope) noexcept {
  switch (scope) {
    case SubScope::Instruments:
      return "instruments";
    case SubScope::All:
      return "all";
    case SubScope::Reference:
      return "reference";
    case SubScope::Definitions:
      return "definitions";
    case SubScope::Account:
      return "account";
  }
  return "all";
}

Result<uint64_t> parse_u64(std::string_view text) {
  if (text.empty()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "empty u64 string"));
  }
  uint64_t value = 0;
  for (char ch : text) {
    if (ch < '0' || ch > '9') {
      return std::unexpected(Error::make(ErrorCode::ParseError, "invalid digit in u64"));
    }
    const auto digit = static_cast<uint64_t>(ch - '0');
    if (value > (std::numeric_limits<uint64_t>::max() - digit) / 10ULL) {
      return std::unexpected(Error::make(ErrorCode::Overflow, "u64 overflow"));
    }
    value = value * 10ULL + digit;
  }
  return value;
}

Result<int64_t> parse_i64(std::string_view text) {
  if (text.empty()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "empty i64 string"));
  }
  bool negative = false;
  if (text.front() == '-') {
    negative = true;
    text.remove_prefix(1);
  }
  auto mag = parse_u64(text);
  if (!mag) {
    return std::unexpected(mag.error());
  }
  constexpr uint64_t kMaxPos = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
  constexpr uint64_t kMaxNeg = kMaxPos + 1ULL;
  if (!negative) {
    if (*mag > kMaxPos) {
      return std::unexpected(Error::make(ErrorCode::Overflow, "i64 positive overflow"));
    }
    return static_cast<int64_t>(*mag);
  }
  if (*mag > kMaxNeg) {
    return std::unexpected(Error::make(ErrorCode::Overflow, "i64 negative overflow"));
  }
  if (*mag == kMaxNeg) {
    return std::numeric_limits<int64_t>::min();
  }
  return -static_cast<int64_t>(*mag);
}

}  // namespace xynthex
