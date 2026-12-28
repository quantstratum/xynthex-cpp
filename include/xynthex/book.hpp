// SPDX-License-Identifier: MIT

#pragma once

#include "xynthex/rest.hpp"
#include "xynthex/sbe.hpp"
#include "xynthex/types.hpp"
#include "xynthex/ws.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace xynthex {

/// Queue placement of a resting order in a `LocalBook` (ADR 0032).
struct OrderPlacement {
  Side side{Side::Buy};
  Uint128 price{};
  /// 0-based queue index at this price level (0 = front of queue, first to trade).
  size_t position{0};
  /// Visible lots of this order currently shown in the book.
  uint64_t qty{0};
  /// Total visible lots of all orders strictly ahead of this order at the same price level.
  uint64_t lots_ahead{0};

  constexpr bool operator==(const OrderPlacement&) const = default;
};

/// Local L2/L3 order book state tracker supporting REST `BookAnswer`, WebSocket
/// `bookSnapshot`/`bookDelta`, and SBE `BookSnapshot`/`BookDelta`/`BookOrders` (25).
///
/// Handles multi-part snapshots, deltas, and `BookOrders` messages, enforces monotonic
/// `inst_seq` ordering, maintains per-level order queues when L3 data is enabled, and
/// provides `find_order(order_id)` for queue position and lots-ahead queries.
class LocalBook {
 public:
  /// Construct an empty book. Pass `instrument == 0` to adopt the instrument ID of the
  /// first applied snapshot or REST book.
  explicit LocalBook(uint32_t instrument = 0) noexcept;

  [[nodiscard]] uint32_t instrument() const noexcept { return instrument_; }
  [[nodiscard]] uint64_t inst_seq() const noexcept { return inst_seq_; }
  [[nodiscard]] bool initialized() const noexcept { return initialized_; }

  /// Reset book state and any in-progress multi-part staging buffers.
  void clear() noexcept;

  /// Replace the book state from a REST `GET /api/v1/book/{id}[?orders=true]` response.
  [[nodiscard]] Result<void> apply_rest_book(const BookAnswer& answer);

  /// Apply a WebSocket `bookSnapshot` or `bookDelta` server frame.
  [[nodiscard]] Result<void> apply_ws_frame(const WsServerFrame& frame);

  /// Apply a decoded WebSocket `bookSnapshot` (single-part or multi-part).
  [[nodiscard]] Result<void> apply_ws_snapshot(const WsBookMessage& snap);

  /// Apply a decoded WebSocket `bookDelta` (single-part or multi-part).
  [[nodiscard]] Result<void> apply_ws_delta(const WsBookMessage& delta);

  /// Apply an SBE `BookSnapshot` (template 10, single-part or multi-part).
  [[nodiscard]] Result<void> apply_sbe_snapshot(const SbeBookSnapshot& snap);

  /// Apply an SBE `BookDelta` (template 11, single-part or multi-part).
  [[nodiscard]] Result<void> apply_sbe_delta(const SbeBookDelta& delta);

  /// Apply an SBE `BookOrders` (template 25, single-part or multi-part) matching the
  /// current `inst_seq()` of the preceding `BookSnapshot` or `BookDelta`.
  [[nodiscard]] Result<void> apply_sbe_orders(const SbeBookOrders& orders);

  /// Bid levels sorted best (highest price) first.
  [[nodiscard]] std::vector<BookLevel> bids() const;

  /// Ask levels sorted best (lowest price) first.
  [[nodiscard]] std::vector<BookLevel> asks() const;

  [[nodiscard]] std::optional<BookLevel> best_bid() const;
  [[nodiscard]] std::optional<BookLevel> best_ask() const;
  [[nodiscard]] std::optional<BookLevel> level(Side side, Uint128 price) const;

  /// Locate a resting order by venue `order_id` and compute its queue position and lots ahead.
  [[nodiscard]] std::optional<OrderPlacement> find_order(uint64_t order_id) const;

 private:
  struct StagedDeltaLevel {
    Side side{Side::Buy};
    Uint128 price{};
    uint64_t qty{0};
    std::optional<std::vector<LevelOrder>> orders{};
  };

  using BidMap = std::map<Uint128, BookLevel, std::greater<Uint128>>;
  using AskMap = std::map<Uint128, BookLevel, std::less<Uint128>>;

  [[nodiscard]] Result<void> check_instrument(uint32_t inst);

  uint32_t instrument_{0};
  uint64_t inst_seq_{0};
  bool initialized_{false};
  bool last_update_was_snapshot_{false};

  BidMap bids_{};
  AskMap asks_{};
  std::vector<std::pair<Side, Uint128>> last_delta_touched_{};

  // Multi-part staging buffers
  bool staging_snap_active_{false};
  uint64_t staging_snap_seq_{0};
  BidMap staging_snap_bids_{};
  AskMap staging_snap_asks_{};

  bool staging_delta_active_{false};
  uint64_t staging_delta_seq_{0};
  std::vector<StagedDeltaLevel> staging_delta_levels_{};

  bool staging_orders_active_{false};
  uint64_t staging_orders_seq_{0};
  std::vector<SbeBookOrder> staging_orders_{};
};

}  // namespace xynthex
