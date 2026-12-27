// SPDX-License-Identifier: MIT

#pragma once

#include "xynthex/rest.hpp"
#include "xynthex/types.hpp"
#include "xynthex/ws.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace xynthex {

/// Reason a position was skipped by `plan_close_position` or `plan_close_all`.
enum class CloseSkipReason : uint8_t {
  FlatPosition = 0,
  UnknownInstrument = 1,
  SpotInstrument = 2,
  ExceedsMaxQty = 3,
};

[[nodiscard]] std::string_view close_skip_reason_name(CloseSkipReason reason) noexcept;

/// Unique position key supporting both one-way (`position_side == std::nullopt`) and hedge mode.
struct PositionKey {
  uint32_t instrument{0};
  std::optional<PositionSide> position_side{};

  constexpr bool operator==(const PositionKey&) const = default;
};

/// Build the canonical PositionKey for a PositionView.
[[nodiscard]] constexpr PositionKey position_key(const PositionView& pos) noexcept {
  return PositionKey{pos.instrument, pos.position_side};
}

/// Format the canonical Xynthex positionId (`"<id>"`, `"<id>:long"`, or `"<id>:short"`).
[[nodiscard]] std::string position_id_for(uint32_t instrument,
                                          std::optional<PositionSide> position_side = std::nullopt);

/// Planned reduce-only market order ticket to close a position (or chunk of one).
struct CloseOrderTicket {
  uint32_t instrument{0};
  Side side{Side::Sell};
  uint64_t qty{0};
  bool reduce_only{true};
  std::optional<PositionSide> position_side{};
};

/// Record of a position skipped during close planning.
struct SkippedPosition {
  uint32_t instrument{0};
  std::string symbol;
  int64_t lots{0};
  CloseSkipReason reason{CloseSkipReason::FlatPosition};
  std::string detail;
  std::optional<PositionSide> position_side{};
};

/// Result of planning a single position close.
struct ClosePositionPlan {
  std::vector<CloseOrderTicket> tickets;
  std::optional<SkippedPosition> skipped;
};

/// Result of planning a close-all sweep across multiple positions.
struct CloseAllPlan {
  std::vector<CloseOrderTicket> tickets;
  std::vector<SkippedPosition> skipped;
};

/// Protocol-agnostic trigger order specification produced by `build_tp_sl_tickets`
/// or supplied directly to `replace_triggers` and `place_triggers_again`.
struct TriggerTicket {
  uint32_t instrument{0};
  Side side{Side::Sell};
  uint64_t qty{0};
  TriggerSource source{TriggerSource::Mark};
  TriggerOp op{TriggerOp::AtOrAbove};
  Uint128 level{};
  OrdType ord_type{OrdType::Market};
  Uint128 price{};
  /// Time in force for the child order. For `OrdType::Market`, REST omits `tif`
  /// and WebSocket sends `""` (`TimeInForce::None`).
  TimeInForce tif{TimeInForce::None};
  bool reduce_only{true};
  std::optional<PositionSide> position_side{};
};

/// Input for `build_tp_sl_tickets` and `place_tp_sl`.
struct TpSlRequest {
  uint32_t instrument{0};
  /// Signed position size in lots (> 0 for long, < 0 for short; must be non-zero).
  int64_t position_lots{0};
  /// Optional take-profit trigger level in ticks (> 0 when present).
  std::optional<Uint128> tp_level{};
  /// Optional stop-loss trigger level in ticks (> 0 when present).
  std::optional<Uint128> sl_level{};
  /// Trigger reference price source (defaults to `TriggerSource::Mark`).
  TriggerSource source{TriggerSource::Mark};
  /// Optional trigger lot quantity (defaults to `|position_lots|`; must be in `1..=|position_lots|`).
  std::optional<uint64_t> qty{};
  /// Optional instrument max order quantity validation.
  std::optional<uint64_t> max_qty{};
  /// Optional hedged leg (`Long` for long leg, `Short` for short leg; omit in one-way mode).
  std::optional<PositionSide> position_side{};
};

/// Pure deterministic planner for closing a single position at market.
///
/// Rules:
/// - `lots == 0`: skipped (`FlatPosition`).
/// - `instrument_meta == nullptr`: skipped (`UnknownInstrument`).
/// - `instrument_meta->kind == "spot"`: skipped (`SpotInstrument`).
/// - `|lots| < min_qty`: allowed (venue admits dust closes at market).
/// - `max_qty > 0 && |lots| > max_qty`: skipped (`ExceedsMaxQty`) unless `split_oversize`
///   is `true`, in which case the position is split into `max_qty` chunks plus remainder.
[[nodiscard]] ClosePositionPlan plan_close_position(const PositionView& position,
                                                    const InstrumentDefinition* instrument_meta,
                                                    bool split_oversize = false);

/// Pure deterministic planner for closing all open derivative positions.
[[nodiscard]] CloseAllPlan plan_close_all(std::span<const PositionView> positions,
                                          std::span<const InstrumentDefinition> instruments,
                                          std::optional<uint32_t> instrument_filter = std::nullopt,
                                          bool split_oversize = false);

/// Pure deterministic builder for 1 or 2 reduce-only market TP/SL trigger tickets.
///
/// Returns TP first (if present), then SL (if present):
/// - Long (`position_lots > 0`): `Side::Sell`, TP `AtOrAbove`, SL `AtOrBelow`.
/// - Short (`position_lots < 0`): `Side::Buy`, TP `AtOrBelow`, SL `AtOrAbove`.
[[nodiscard]] Result<std::vector<TriggerTicket>> build_tp_sl_tickets(const TpSlRequest& req);

/// Record of an accepted market close order.
struct SentOrder {
  uint64_t cl_ord_id{0};
  std::optional<uint64_t> order_id;
  uint32_t instrument{0};
  Side side{Side::Sell};
  uint64_t qty{0};
  std::string status;
  std::optional<PositionSide> position_side{};
};

/// Record of a rejected or failed order submission.
struct OrderFailure {
  uint64_t cl_ord_id{0};
  uint32_t instrument{0};
  Side side{Side::Sell};
  uint64_t qty{0};
  std::string reason;
  std::optional<PositionSide> position_side{};
};

/// Structured result of `close_position`.
struct ClosePositionResult {
  std::vector<SentOrder> sent;
  std::optional<SkippedPosition> skipped;
  std::vector<OrderFailure> failures;
};

/// Structured result of `close_all_positions`.
struct CloseAllResult {
  std::vector<SentOrder> sent;
  std::vector<SkippedPosition> skipped;
  std::vector<OrderFailure> failures;
};

/// Record of a per-order cancellation failure in `cancel_all_orders`.
struct CancelFailure {
  uint64_t order_id{0};
  std::string reason;
};

/// Structured result of `cancel_all_orders`.
struct CancelAllResult {
  uint32_t mass_cancelled_count{0};
  uint32_t own_session_orders{0};
  std::vector<uint64_t> individual_cancelled;
  std::vector<CancelFailure> failures;
};

/// Record of an accepted trigger leg.
struct PlacedTrigger {
  uint64_t cl_ord_id{0};
  std::optional<uint64_t> trigger_id;
  uint32_t instrument{0};
  Side side{Side::Sell};
  uint64_t qty{0};
  TriggerSource source{TriggerSource::Mark};
  TriggerOp op{TriggerOp::AtOrAbove};
  Uint128 level{};
  /// Shared OCO group identifier across sibling legs (0 if none).
  uint64_t oco{0};
  std::optional<PositionSide> position_side{};
};

/// Record of a rejected or failed trigger leg.
struct RejectedTrigger {
  uint64_t cl_ord_id{0};
  size_t leg_index{0};
  std::string reason;
};

/// Record of a failed trigger cancellation (during OCO rollback or old-trigger cleanup).
struct TriggerCancelFailure {
  uint64_t cl_ord_id{0};
  std::string reason;
};

/// Structured result of `place_tp_sl`.
struct TpSlResult {
  /// Shared OCO group identifier (equals leg 1 `cl_ord_id` for 2-leg pairs; 0 for single leg).
  uint64_t oco_group{0};
  std::vector<PlacedTrigger> placed;
  std::vector<uint64_t> rolled_back;
  std::optional<RejectedTrigger> rejected_leg;
  std::vector<TriggerCancelFailure> rollback_errors;
};

/// Structured result of `replace_triggers`.
struct ReplaceTriggersResult {
  uint64_t oco_group{0};
  std::vector<PlacedTrigger> placed_new;
  std::vector<uint64_t> cancelled_old;
  /// `true` when any new leg was rejected and all old triggers were left untouched.
  bool old_kept{false};
  std::optional<std::string> rejected_reason;
  std::vector<uint64_t> rolled_back_new;
  std::vector<TriggerCancelFailure> rollback_errors;
  std::vector<TriggerCancelFailure> cancel_old_errors;
};

/// Per-group structured result for `place_triggers_again`.
struct PlaceAgainGroupResult {
  size_t group_index{0};
  uint64_t oco_group{0};
  std::vector<uint64_t> placed_cl_ord_ids;
  std::vector<uint64_t> rolled_back;
  std::optional<std::string> error;
  std::vector<TriggerCancelFailure> rollback_errors;
};

/// Retry configuration for transient `503 IngressFull:hub` responses on `RestTrading` read calls.
struct ReadRetryConfig {
  uint32_t max_wait_ms{5000U};
  uint32_t initial_delay_ms{200U};
  uint32_t max_delay_ms{1000U};
};

/// Composite trading actions over the Xynthex REST gateway (`RestClient`).
///
/// Maintains a monotonic `cl_ord_id` counter for orders and triggers submitted through
/// this wrapper. Important venue rules:
/// - Market orders on REST omit `tif` and `price` (required by the OpenAPI schema).
/// - Market child triggers on REST omit `tif` and `price`.
/// - A trigger can only be cancelled from the same session that placed it.
/// - Manually cancelling one leg of an OCO pair does not cancel the other leg.
/// - `place_triggers_again` is strictly opt-in and never runs automatically.
/// - Read requests (`positions`, `instruments`, `orders`, `session`) retry transient
///   `503 IngressFull:hub` responses with exponential backoff; writes are never retried.
class RestTrading {
 public:
  explicit RestTrading(RestClient& client, uint64_t initial_cl_ord_id = 1ULL,
                       ReadRetryConfig read_retry = {}) noexcept;

  void set_read_retry(ReadRetryConfig config) noexcept;
  [[nodiscard]] ReadRetryConfig read_retry() const noexcept;

  [[nodiscard]] uint64_t next_cl_ord_id() noexcept;
  [[nodiscard]] uint64_t peek_cl_ord_id() const noexcept;

  /// Close a single position at market by fetching current positions and instruments.
  /// In hedge mode when both legs are open for `instrument_id`, pass `position_side`.
  [[nodiscard]] Result<ClosePositionResult> close_position(
      uint32_t instrument_id, bool split_oversize = false,
      std::optional<PositionSide> position_side = std::nullopt);

  /// Close a single position at market using caller-provided position and instrument metadata.
  [[nodiscard]] Result<ClosePositionResult> close_position(
      const PositionView& position, const InstrumentDefinition* instrument_meta,
      bool split_oversize = false);

  /// Close all open derivative positions at market (skips flat and spot positions).
  [[nodiscard]] Result<CloseAllResult> close_all_positions(
      std::optional<uint32_t> instrument_filter = std::nullopt, bool split_oversize = false);

  /// Cancel all open account orders: mass-cancels own session orders in one request and
  /// cancels orders owned by other sessions individually by `order_id`.
  [[nodiscard]] Result<CancelAllResult> cancel_all_orders(
      std::optional<uint32_t> instrument_filter = std::nullopt, bool triggers = false);

  /// Place 1 or 2 TP/SL triggers. For 2-leg OCO pairs, sets `oco = leg1_cl_ord_id` on both
  /// legs and automatically cancels leg 1 if leg 2 is rejected.
  ///
  /// Note: a trigger can only be cancelled from the same session that placed it, and
  /// manually cancelling one OCO leg does not cancel the other leg.
  [[nodiscard]] Result<TpSlResult> place_tp_sl(const TpSlRequest& req);

  /// Replace resting triggers safely: validates all `new_tickets` have `reduce_only == true`,
  /// places the new trigger(s) first, and cancels `old_cl_ord_ids` only if all new legs are
  /// accepted. If any new leg is rejected, rolls back any accepted sibling new leg and leaves
  /// all old triggers intact.
  ///
  /// Note: old triggers can only be cancelled from the same session that placed them.
  [[nodiscard]] Result<ReplaceTriggersResult> replace_triggers(
      std::span<const uint64_t> old_cl_ord_ids, std::span<const TriggerTicket> new_tickets);

  /// Opt-in explicit re-placement of trigger groups (each group must contain 1 or 2 triggers).
  /// Strictly opt-in: never called automatically. Allocates fresh `cl_ord_id` values and
  /// performs OCO rollback if leg 2 of a 2-leg group is rejected.
  [[nodiscard]] Result<std::vector<PlaceAgainGroupResult>> place_triggers_again(
      std::span<const std::vector<TriggerTicket>> groups);

 private:
  [[nodiscard]] TpSlResult place_trigger_group(std::span<const TriggerTicket> tickets);

  RestClient* client_;
  uint64_t next_cl_ord_id_{1ULL};
  ReadRetryConfig read_retry_{};
};

/// Composite trading actions over the Xynthex WebSocket gateway (`WsClient`).
///
/// Maintains monotonic `req_id` and `cl_ord_id` counters and correlates asynchronous server
/// reports (`orderAccepted`, `orderRejected`, `orderDone`, `massCancelReport`,
/// `triggerAccepted`, `triggerRejected`, `triggerCancelled`, `cancelRejected`, `edgeReject`).
/// Important venue rules:
/// - Market orders on WebSocket send `price = "0"` and `tif = "ioc"`.
/// - Market child triggers on WebSocket send `price = "0"` and `tif = ""`.
/// - A trigger can only be cancelled from the same session that placed it.
/// - Manually cancelling one leg of an OCO pair does not cancel the other leg.
/// - `place_triggers_again` is strictly opt-in and never runs automatically.
class WsTrading {
 public:
  using FrameCallback = std::function<void(const WsServerFrame&)>;

  explicit WsTrading(WsClient& client, uint64_t initial_req_id = 1ULL,
                     uint64_t initial_cl_ord_id = 1ULL,
                     FrameCallback on_unmatched_frame = {}) noexcept;

  [[nodiscard]] uint64_t next_req_id() noexcept;
  [[nodiscard]] uint64_t next_cl_ord_id() noexcept;
  [[nodiscard]] uint64_t peek_req_id() const noexcept;
  [[nodiscard]] uint64_t peek_cl_ord_id() const noexcept;

  /// Close a single position at market (`ordType="market"`, `price="0"`, `tif="ioc"`, `reduceOnly=true`).
  [[nodiscard]] Result<ClosePositionResult> close_position(
      const PositionView& position, const InstrumentDefinition* instrument_meta,
      bool split_oversize = false);

  /// Close all open derivative positions at market (skips flat and spot positions).
  [[nodiscard]] Result<CloseAllResult> close_all_positions(
      std::span<const PositionView> positions, std::span<const InstrumentDefinition> instruments,
      std::optional<uint32_t> instrument_filter = std::nullopt, bool split_oversize = false);

  /// Cancel all open account orders: sends one `massCancel` for `own_session_id` orders and
  /// individual `cancelOrder` by `order_id` for orders owned by other sessions.
  [[nodiscard]] Result<CancelAllResult> cancel_all_orders(
      std::span<const OpenOrder> open_orders, uint32_t own_session_id,
      std::optional<uint32_t> instrument_filter = std::nullopt, bool triggers = false);

  /// Place 1 or 2 TP/SL triggers over WebSocket. For 2-leg OCO pairs, sets
  /// `oco = leg1_cl_ord_id` on both legs and automatically cancels leg 1 if leg 2 is rejected.
  ///
  /// Note: a trigger can only be cancelled from the same session that placed it, and
  /// manually cancelling one OCO leg does not cancel the other leg.
  [[nodiscard]] Result<TpSlResult> place_tp_sl(const TpSlRequest& req);

  /// Replace resting triggers safely over WebSocket: validates all `new_tickets` have
  /// `reduce_only == true`, places the new trigger(s) first, and cancels `old_cl_ord_ids`
  /// only if all new legs are accepted. If any new leg is rejected, rolls back any accepted
  /// sibling new leg and leaves all old triggers intact.
  ///
  /// Note: old triggers can only be cancelled from the same session that placed them.
  [[nodiscard]] Result<ReplaceTriggersResult> replace_triggers(
      std::span<const uint64_t> old_cl_ord_ids, std::span<const TriggerTicket> new_tickets);

  /// Opt-in explicit re-placement of trigger groups over WebSocket (each group must contain
  /// 1 or 2 triggers). Strictly opt-in: never called automatically. Allocates fresh
  /// `cl_ord_id` values and performs OCO rollback if leg 2 of a 2-leg group is rejected.
  [[nodiscard]] Result<std::vector<PlaceAgainGroupResult>> place_triggers_again(
      std::span<const std::vector<TriggerTicket>> groups);

 private:
  struct WsTriggerLegOutcome {
    bool accepted{false};
    std::optional<uint64_t> trigger_id;
    std::string reason;
  };

  struct WsCancelOutcome {
    bool cancelled{false};
    std::string reason;
  };

  [[nodiscard]] WsTriggerLegOutcome submit_ws_trigger(const TriggerTicket& ticket,
                                                      uint64_t cl_ord_id, uint64_t oco);
  [[nodiscard]] WsCancelOutcome cancel_ws_trigger(uint64_t cl_ord_id);
  [[nodiscard]] TpSlResult place_trigger_group(std::span<const TriggerTicket> tickets);

  WsClient* client_;
  uint64_t next_req_id_{1ULL};
  uint64_t next_cl_ord_id_{1ULL};
  FrameCallback on_unmatched_frame_;
};

}  // namespace xynthex
