// SPDX-License-Identifier: MIT

#include "xynthex/types.hpp"

#include "test_assert.hpp"
#include <limits>

using namespace xynthex;

int main() {
  // Uint128 round-trip
  {
    const auto zero = Uint128::from_string("0");
    CHECK(zero.has_value() && zero->lo == 0ULL && zero->hi == 0ULL);
    CHECK(zero->to_string() == "0");

    const auto big = Uint128::from_string("340282366920938463463374607431768211455");
    CHECK(big.has_value());
    CHECK(big->lo == std::numeric_limits<uint64_t>::max());
    CHECK(big->hi == std::numeric_limits<uint64_t>::max());
    CHECK(big->to_string() == "340282366920938463463374607431768211455");

    const auto overflow = Uint128::from_string("340282366920938463463374607431768211456");
    CHECK(!overflow.has_value() && overflow.error().code == ErrorCode::Overflow);

    const auto bad = Uint128::from_string("-1");
    CHECK(!bad.has_value() && bad.error().code == ErrorCode::ParseError);
  }

  // Int128 round-trip
  {
    const auto neg = Int128::from_string("-123456789012345678901234567890");
    CHECK(neg.has_value() && neg->is_negative());
    CHECK(neg->to_string() == "-123456789012345678901234567890");

    const auto min_i128 = Int128::from_string("-170141183460469231731687303715884105728");
    CHECK(min_i128.has_value());
    CHECK(min_i128->to_string() == "-170141183460469231731687303715884105728");

    const auto pos = Int128::from_i64(-42);
    CHECK(pos.to_string() == "-42");
  }

  // Dec128 round-trip
  {
    const auto d1 = Dec128::from_string("0.001");
    CHECK(d1.has_value() && d1->scale == 3U && d1->lo == 1ULL && d1->hi == 0LL);
    CHECK(d1->to_string() == "0.001");

    const auto d2 = Dec128::from_string("-100.25");
    CHECK(d2.has_value() && d2->scale == 2U);
    CHECK(d2->to_string() == "-100.25");

    const auto d3 = Dec128::from_string("42");
    CHECK(d3.has_value() && d3->scale == 0U && d3->to_string() == "42");

    const auto bad = Dec128::from_string("12.34.56");
    CHECK(!bad.has_value());
  }

  // Unified ReasonCodes 0..36
  {
    CHECK(kXynthexServerVersion == "1.2.83");
    for (uint16_t i = 0; i <= 36U; ++i) {
      const auto rc = reason_code_from_u16(i);
      CHECK(rc.has_value());
      CHECK(reason_code_name(*rc) != "Unknown");
      CHECK(to_string(*rc) == reason_code_name(*rc));
    }
    CHECK(!reason_code_from_u16(37U).has_value());
    CHECK(reason_code_name(ReasonCode::UnknownInstrument) == "UnknownInstrument");
    CHECK(reason_code_name(ReasonCode::ReduceOnly) == "ReduceOnly");
    CHECK(reason_code_name(ReasonCode::PostOnlyWouldCross) == "PostOnlyWouldCross");
    CHECK(reason_code_name(ReasonCode::ReduceOnlyWouldIncrease) == "ReduceOnlyWouldIncrease");
    CHECK(reason_code_name(ReasonCode::UnknownPosition) == "UnknownPosition");
    CHECK(reason_code_name(ReasonCode::PositionSide) == "PositionSide");
    CHECK(reason_code_name(ReasonCode::InvalidDisplayQty) == "InvalidDisplayQty");
    CHECK(static_cast<uint8_t>(ReasonCode::PostOnlyWouldCross) == 32U);
    CHECK(static_cast<uint8_t>(ReasonCode::ReduceOnlyWouldIncrease) == 33U);
    CHECK(static_cast<uint8_t>(ReasonCode::UnknownPosition) == 34U);
    CHECK(static_cast<uint8_t>(ReasonCode::PositionSide) == 35U);
    CHECK(static_cast<uint8_t>(ReasonCode::InvalidDisplayQty) == 36U);

    const auto err = Error::make(ErrorCode::HttpError, "UnknownPosition", 404U, "positionId",
                                 "no open position with id pos-99");
    CHECK(err.code == ErrorCode::HttpError);
    CHECK(err.message == "UnknownPosition");
    CHECK(err.detail_code == 404U);
    CHECK(err.param == "positionId");
    CHECK(err.detail == "no open position with id pos-99");
  }

  // CancelReason 0..12, execInst flags, and mass-cancel enums
  {
    for (uint8_t i = 0; i <= 12U; ++i) {
      const auto cr = cancel_reason_from_u8(i);
      CHECK(cr.has_value());
      CHECK(cancel_reason_name(*cr) != "Unknown");
      CHECK(to_string(*cr) == cancel_reason_name(*cr));
    }
    CHECK(!cancel_reason_from_u8(13U).has_value());
    CHECK(static_cast<uint8_t>(CancelReason::ReduceOnly) == 10U);
    CHECK(cancel_reason_name(CancelReason::ReduceOnly) == "ReduceOnly");
    CHECK(cancel_reason_to_ws(CancelReason::ReduceOnly) == "reduceOnly");
    CHECK(static_cast<uint8_t>(CancelReason::Expired) == 11U);
    CHECK(cancel_reason_name(CancelReason::Expired) == "Expired");
    CHECK(cancel_reason_to_ws(CancelReason::Expired) == "expired");
    CHECK(static_cast<uint8_t>(CancelReason::PriceBand) == 12U);
    CHECK(cancel_reason_name(CancelReason::PriceBand) == "PriceBand");
    CHECK(cancel_reason_to_ws(CancelReason::PriceBand) == "priceBand");

    CHECK(kExecInstPostOnly == 0x01U);
    CHECK(kExecInstReduceOnly == 0x02U);
    CHECK(kExecInstLongLeg == 0x04U);
    CHECK(kExecInstShortLeg == 0x08U);
    CHECK((kExecInstPostOnly | kExecInstReduceOnly) == 0x03U);
    CHECK(static_cast<uint8_t>(MassCancelScope::All) == 0U);
    CHECK(static_cast<uint8_t>(MassCancelScope::Instrument) == 1U);
    CHECK(static_cast<uint8_t>(MassCancelSide::Buy) == 0U);
    CHECK(static_cast<uint8_t>(MassCancelSide::Sell) == 1U);
    CHECK(static_cast<uint8_t>(MassCancelSide::Both) == 2U);
    CHECK(static_cast<uint8_t>(MassCancelOutcome::Applied) == 0U);
    CHECK(static_cast<uint8_t>(MassCancelOutcome::Rejected) == 1U);

    // TriggerReject 0..8
    for (uint8_t i = 0; i <= 8U; ++i) {
      const auto tr = trigger_reject_from_u8(i);
      CHECK(tr.has_value());
      CHECK(trigger_reject_name(*tr) != "Unknown");
      CHECK(to_string(*tr) == trigger_reject_name(*tr));
    }
    CHECK(!trigger_reject_from_u8(9U).has_value());
    CHECK(static_cast<uint8_t>(TriggerReject::PositionSide) == 8U);
    CHECK(trigger_reject_name(TriggerReject::PositionSide) == "PositionSide");

    // Hedge mode types & helpers (PositionMode, PositionSide, PositionModeRejectReason)
    CHECK(to_string(PositionMode::OneWay) == "oneWay");
    CHECK(to_string(PositionMode::Hedge) == "hedge");
    CHECK(parse_position_mode("oneWay").value() == PositionMode::OneWay);
    CHECK(parse_position_mode("ONEWAY").value() == PositionMode::OneWay);
    CHECK(parse_position_mode("hedge").value() == PositionMode::Hedge);
    CHECK(parse_position_mode("HEDGE").value() == PositionMode::Hedge);
    CHECK(!parse_position_mode("invalid").has_value());

    CHECK(to_string(PositionSide::Long) == "long");
    CHECK(to_string(PositionSide::Short) == "short");
    CHECK(parse_position_side("long").value() == PositionSide::Long);
    CHECK(parse_position_side("SHORT").value() == PositionSide::Short);
    CHECK(!parse_position_side("both").has_value());

    CHECK(to_string(PositionModeRejectReason::OpenPosition) == "OpenPosition");
    CHECK(to_string(PositionModeRejectReason::LiveOrder) == "LiveOrder");
    CHECK(to_string(PositionModeRejectReason::OpenTrigger) == "OpenTrigger");
    CHECK(to_string(PositionModeRejectReason::UnknownAccount) == "UnknownAccount");
    CHECK(parse_position_mode_reject_reason("OpenPosition") ==
          PositionModeRejectReason::OpenPosition);
    CHECK(parse_position_mode_reject_reason("LiveOrder:detail") ==
          PositionModeRejectReason::LiveOrder);
    CHECK(parse_position_mode_reject_reason("OpenTrigger") ==
          PositionModeRejectReason::OpenTrigger);
    CHECK(parse_position_mode_reject_reason("UnknownAccount") ==
          PositionModeRejectReason::UnknownAccount);
    CHECK(!parse_position_mode_reject_reason("SessionLimit").has_value());

    // SBE positionSide & execInst leg bit helpers
    CHECK(position_side_to_sbe(std::nullopt) == 0U);
    CHECK(position_side_to_sbe(PositionSide::Long) == 1U);
    CHECK(position_side_to_sbe(PositionSide::Short) == 2U);
    CHECK(!position_side_from_sbe(0U).value().has_value());
    CHECK(position_side_from_sbe(1U).value() == PositionSide::Long);
    CHECK(position_side_from_sbe(2U).value() == PositionSide::Short);
    CHECK(!position_side_from_sbe(3U).has_value());

    CHECK(position_side_to_exec_inst(std::nullopt) == 0U);
    CHECK(position_side_to_exec_inst(PositionSide::Long) == kExecInstLongLeg);
    CHECK(position_side_to_exec_inst(PositionSide::Short) == kExecInstShortLeg);
    CHECK(!position_side_from_exec_inst(0x03U).value().has_value());
    CHECK(position_side_from_exec_inst(static_cast<uint8_t>(kExecInstPostOnly | kExecInstLongLeg))
              .value() == PositionSide::Long);
    CHECK(position_side_from_exec_inst(static_cast<uint8_t>(kExecInstReduceOnly | kExecInstShortLeg))
              .value() == PositionSide::Short);
    CHECK(!position_side_from_exec_inst(static_cast<uint8_t>(kExecInstLongLeg | kExecInstShortLeg))
               .has_value());

    // FIX PositionEffect (77) helpers
    CHECK(position_effect_to_fix(Side::Buy, PositionSide::Long) == 'O');
    CHECK(position_effect_to_fix(Side::Buy, PositionSide::Short) == 'C');
    CHECK(position_effect_to_fix(Side::Sell, PositionSide::Long) == 'C');
    CHECK(position_effect_to_fix(Side::Sell, PositionSide::Short) == 'O');
    CHECK(position_side_from_fix(Side::Buy, 'O').value() == PositionSide::Long);
    CHECK(position_side_from_fix(Side::Buy, 'C').value() == PositionSide::Short);
    CHECK(position_side_from_fix(Side::Sell, 'C').value() == PositionSide::Long);
    CHECK(position_side_from_fix(Side::Sell, 'O').value() == PositionSide::Short);
    CHECK(!position_side_from_fix(Side::Buy, 'R').has_value());
  }

  // parse_u64 / parse_i64
  {
    CHECK(parse_u64("18446744073709551615").value() == std::numeric_limits<uint64_t>::max());
    CHECK(!parse_u64("18446744073709551616").has_value());
    CHECK(parse_i64("-9223372036854775808").value() == std::numeric_limits<int64_t>::min());
    CHECK(!parse_i64("-9223372036854775809").has_value());
  }

  return 0;
}
