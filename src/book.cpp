// SPDX-License-Identifier: MIT

#include "xynthex/book.hpp"

#include <map>

namespace xynthex {
namespace {

Result<Side> sbe_book_side(uint8_t raw) {
  if (raw == 0U) {
    return Side::Buy;
  }
  if (raw == 1U) {
    return Side::Sell;
  }
  return std::unexpected(Error::make(ErrorCode::ParseError, "invalid SBE book side value"));
}

}  // namespace

LocalBook::LocalBook(uint32_t instrument) noexcept : instrument_(instrument) {}

void LocalBook::clear() noexcept {
  inst_seq_ = 0ULL;
  initialized_ = false;
  last_update_was_snapshot_ = false;
  bids_.clear();
  asks_.clear();
  last_delta_touched_.clear();
  staging_snap_active_ = false;
  staging_snap_seq_ = 0ULL;
  staging_snap_bids_.clear();
  staging_snap_asks_.clear();
  staging_delta_active_ = false;
  staging_delta_seq_ = 0ULL;
  staging_delta_levels_.clear();
  staging_orders_active_ = false;
  staging_orders_seq_ = 0ULL;
  staging_orders_.clear();
}

Result<void> LocalBook::check_instrument(uint32_t inst) {
  if (instrument_ == 0U) {
    instrument_ = inst;
    return {};
  }
  if (inst != instrument_) {
    return std::unexpected(Error::make(ErrorCode::InvalidArgument,
                                       "book update instrument does not match LocalBook"));
  }
  return {};
}

Result<void> LocalBook::apply_rest_book(const BookAnswer& answer) {
  if (auto ok = check_instrument(answer.instrument); !ok) {
    return std::unexpected(ok.error());
  }
  bids_.clear();
  asks_.clear();
  for (const auto& lvl : answer.bids) {
    if (lvl.qty > 0ULL) {
      bids_[lvl.price] = lvl;
    }
  }
  for (const auto& lvl : answer.asks) {
    if (lvl.qty > 0ULL) {
      asks_[lvl.price] = lvl;
    }
  }
  inst_seq_ = answer.inst_seq;
  initialized_ = true;
  last_update_was_snapshot_ = true;
  last_delta_touched_.clear();
  staging_snap_active_ = false;
  staging_delta_active_ = false;
  staging_orders_active_ = false;
  return {};
}

Result<void> LocalBook::apply_ws_frame(const WsServerFrame& frame) {
  if (!frame.book.has_value()) {
    return std::unexpected(
        Error::make(ErrorCode::InvalidArgument, "ws frame does not contain decoded book data"));
  }
  if (frame.kind == WsServerFrameKind::BookSnapshot) {
    return apply_ws_snapshot(*frame.book);
  }
  if (frame.kind == WsServerFrameKind::BookDelta) {
    return apply_ws_delta(*frame.book);
  }
  return std::unexpected(
      Error::make(ErrorCode::InvalidArgument, "expected bookSnapshot or bookDelta ws frame"));
}

Result<void> LocalBook::apply_ws_snapshot(const WsBookMessage& snap) {
  if (auto ok = check_instrument(snap.instrument); !ok) {
    return std::unexpected(ok.error());
  }
  if (snap.part == 0U || !staging_snap_active_ || staging_snap_seq_ != snap.inst_seq) {
    staging_snap_active_ = true;
    staging_snap_seq_ = snap.inst_seq;
    staging_snap_bids_.clear();
    staging_snap_asks_.clear();
  }
  for (const auto& lvl : snap.levels) {
    if (lvl.qty == 0ULL) {
      continue;
    }
    BookLevel bl{};
    bl.price = lvl.price;
    bl.qty = lvl.qty;
    if (lvl.orders.has_value()) {
      bl.orders = *lvl.orders;
    }
    if (lvl.side == Side::Buy) {
      staging_snap_bids_[lvl.price] = std::move(bl);
    } else {
      staging_snap_asks_[lvl.price] = std::move(bl);
    }
  }
  if (snap.last_part) {
    bids_ = std::move(staging_snap_bids_);
    asks_ = std::move(staging_snap_asks_);
    staging_snap_bids_.clear();
    staging_snap_asks_.clear();
    staging_snap_active_ = false;
    inst_seq_ = snap.inst_seq;
    initialized_ = true;
    last_update_was_snapshot_ = true;
    last_delta_touched_.clear();
    staging_delta_active_ = false;
    staging_orders_active_ = false;
  }
  return {};
}

Result<void> LocalBook::apply_ws_delta(const WsBookMessage& delta) {
  if (auto ok = check_instrument(delta.instrument); !ok) {
    return std::unexpected(ok.error());
  }
  if (!initialized_ || delta.inst_seq <= inst_seq_) {
    return {};
  }
  if (delta.part == 0U || !staging_delta_active_ || staging_delta_seq_ != delta.inst_seq) {
    staging_delta_active_ = true;
    staging_delta_seq_ = delta.inst_seq;
    staging_delta_levels_.clear();
  }
  for (const auto& lvl : delta.levels) {
    staging_delta_levels_.push_back(StagedDeltaLevel{
        .side = lvl.side,
        .price = lvl.price,
        .qty = lvl.qty,
        .orders = lvl.orders,
    });
  }
  if (delta.last_part) {
    last_delta_touched_.clear();
    for (auto& lvl : staging_delta_levels_) {
      if (lvl.side == Side::Buy) {
        if (lvl.qty == 0ULL) {
          bids_.erase(lvl.price);
        } else {
          auto& entry = bids_[lvl.price];
          entry.price = lvl.price;
          entry.qty = lvl.qty;
          if (lvl.orders.has_value()) {
            entry.orders = std::move(*lvl.orders);
          }
          last_delta_touched_.emplace_back(Side::Buy, lvl.price);
        }
      } else {
        if (lvl.qty == 0ULL) {
          asks_.erase(lvl.price);
        } else {
          auto& entry = asks_[lvl.price];
          entry.price = lvl.price;
          entry.qty = lvl.qty;
          if (lvl.orders.has_value()) {
            entry.orders = std::move(*lvl.orders);
          }
          last_delta_touched_.emplace_back(Side::Sell, lvl.price);
        }
      }
    }
    staging_delta_levels_.clear();
    staging_delta_active_ = false;
    inst_seq_ = delta.inst_seq;
    last_update_was_snapshot_ = false;
    staging_orders_active_ = false;
  }
  return {};
}

Result<void> LocalBook::apply_sbe_snapshot(const SbeBookSnapshot& snap) {
  if (auto ok = check_instrument(snap.instrument); !ok) {
    return std::unexpected(ok.error());
  }
  if (snap.part == 0U || !staging_snap_active_ || staging_snap_seq_ != snap.inst_seq) {
    staging_snap_active_ = true;
    staging_snap_seq_ = snap.inst_seq;
    staging_snap_bids_.clear();
    staging_snap_asks_.clear();
  }
  for (const auto& lvl : snap.levels) {
    auto side = sbe_book_side(lvl.side);
    if (!side) {
      return std::unexpected(side.error());
    }
    if (lvl.qty == 0ULL) {
      continue;
    }
    BookLevel bl{};
    bl.price = lvl.price;
    bl.qty = lvl.qty;
    if (*side == Side::Buy) {
      staging_snap_bids_[lvl.price] = std::move(bl);
    } else {
      staging_snap_asks_[lvl.price] = std::move(bl);
    }
  }
  if (snap.last_part) {
    bids_ = std::move(staging_snap_bids_);
    asks_ = std::move(staging_snap_asks_);
    staging_snap_bids_.clear();
    staging_snap_asks_.clear();
    staging_snap_active_ = false;
    inst_seq_ = snap.inst_seq;
    initialized_ = true;
    last_update_was_snapshot_ = true;
    last_delta_touched_.clear();
    staging_delta_active_ = false;
    staging_orders_active_ = false;
  }
  return {};
}

Result<void> LocalBook::apply_sbe_delta(const SbeBookDelta& delta) {
  if (auto ok = check_instrument(delta.instrument); !ok) {
    return std::unexpected(ok.error());
  }
  if (!initialized_ || delta.inst_seq <= inst_seq_) {
    return {};
  }
  if (delta.part == 0U || !staging_delta_active_ || staging_delta_seq_ != delta.inst_seq) {
    staging_delta_active_ = true;
    staging_delta_seq_ = delta.inst_seq;
    staging_delta_levels_.clear();
  }
  for (const auto& lvl : delta.levels) {
    auto side = sbe_book_side(lvl.side);
    if (!side) {
      return std::unexpected(side.error());
    }
    staging_delta_levels_.push_back(StagedDeltaLevel{
        .side = *side,
        .price = lvl.price,
        .qty = lvl.qty,
        .orders = std::nullopt,
    });
  }
  if (delta.last_part) {
    last_delta_touched_.clear();
    for (const auto& lvl : staging_delta_levels_) {
      if (lvl.side == Side::Buy) {
        if (lvl.qty == 0ULL) {
          bids_.erase(lvl.price);
        } else {
          auto& entry = bids_[lvl.price];
          entry.price = lvl.price;
          entry.qty = lvl.qty;
          last_delta_touched_.emplace_back(Side::Buy, lvl.price);
        }
      } else {
        if (lvl.qty == 0ULL) {
          asks_.erase(lvl.price);
        } else {
          auto& entry = asks_[lvl.price];
          entry.price = lvl.price;
          entry.qty = lvl.qty;
          last_delta_touched_.emplace_back(Side::Sell, lvl.price);
        }
      }
    }
    staging_delta_levels_.clear();
    staging_delta_active_ = false;
    inst_seq_ = delta.inst_seq;
    last_update_was_snapshot_ = false;
    staging_orders_active_ = false;
  }
  return {};
}

Result<void> LocalBook::apply_sbe_orders(const SbeBookOrders& orders) {
  if (auto ok = check_instrument(orders.instrument); !ok) {
    return std::unexpected(ok.error());
  }
  if (!initialized_ || orders.inst_seq != inst_seq_) {
    return {};
  }
  if (orders.part == 0U || !staging_orders_active_ || staging_orders_seq_ != orders.inst_seq) {
    staging_orders_active_ = true;
    staging_orders_seq_ = orders.inst_seq;
    staging_orders_.clear();
  }
  staging_orders_.insert(staging_orders_.end(), orders.orders.begin(), orders.orders.end());
  if (!orders.last_part) {
    return {};
  }

  // Group staged orders by (side, price) while preserving queue order.
  std::map<std::pair<Side, Uint128>, std::vector<LevelOrder>> grouped;
  for (const auto& ord : staging_orders_) {
    auto side = sbe_book_side(ord.side);
    if (!side) {
      return std::unexpected(side.error());
    }
    grouped[{*side, ord.price}].push_back(LevelOrder{ord.order_id, ord.qty});
  }
  staging_orders_.clear();
  staging_orders_active_ = false;

  if (last_update_was_snapshot_) {
    for (auto& [px, lvl] : bids_) {
      lvl.orders.clear();
    }
    for (auto& [px, lvl] : asks_) {
      lvl.orders.clear();
    }
  } else {
    for (const auto& [side, px] : last_delta_touched_) {
      if (side == Side::Buy) {
        if (auto it = bids_.find(px); it != bids_.end()) {
          it->second.orders.clear();
        }
      } else {
        if (auto it = asks_.find(px); it != asks_.end()) {
          it->second.orders.clear();
        }
      }
    }
  }

  for (auto& [key, queue] : grouped) {
    const Side side = key.first;
    const Uint128 px = key.second;
    if (side == Side::Buy) {
      if (auto it = bids_.find(px); it != bids_.end()) {
        it->second.orders = std::move(queue);
      }
    } else {
      if (auto it = asks_.find(px); it != asks_.end()) {
        it->second.orders = std::move(queue);
      }
    }
  }
  return {};
}

std::vector<BookLevel> LocalBook::bids() const {
  std::vector<BookLevel> out;
  out.reserve(bids_.size());
  for (const auto& [px, lvl] : bids_) {
    out.push_back(lvl);
  }
  return out;
}

std::vector<BookLevel> LocalBook::asks() const {
  std::vector<BookLevel> out;
  out.reserve(asks_.size());
  for (const auto& [px, lvl] : asks_) {
    out.push_back(lvl);
  }
  return out;
}

std::optional<BookLevel> LocalBook::best_bid() const {
  if (bids_.empty()) {
    return std::nullopt;
  }
  return bids_.begin()->second;
}

std::optional<BookLevel> LocalBook::best_ask() const {
  if (asks_.empty()) {
    return std::nullopt;
  }
  return asks_.begin()->second;
}

std::optional<BookLevel> LocalBook::level(Side side, Uint128 price) const {
  if (side == Side::Buy) {
    if (auto it = bids_.find(price); it != bids_.end()) {
      return it->second;
    }
    return std::nullopt;
  }
  if (auto it = asks_.find(price); it != asks_.end()) {
    return it->second;
  }
  return std::nullopt;
}

std::optional<OrderPlacement> LocalBook::find_order(uint64_t order_id) const {
  for (const auto& [px, lvl] : bids_) {
    uint64_t ahead = 0ULL;
    for (size_t i = 0; i < lvl.orders.size(); ++i) {
      if (lvl.orders[i].order_id == order_id) {
        return OrderPlacement{
            .side = Side::Buy,
            .price = px,
            .position = i,
            .qty = lvl.orders[i].qty,
            .lots_ahead = ahead,
        };
      }
      ahead += lvl.orders[i].qty;
    }
  }
  for (const auto& [px, lvl] : asks_) {
    uint64_t ahead = 0ULL;
    for (size_t i = 0; i < lvl.orders.size(); ++i) {
      if (lvl.orders[i].order_id == order_id) {
        return OrderPlacement{
            .side = Side::Sell,
            .price = px,
            .position = i,
            .qty = lvl.orders[i].qty,
            .lots_ahead = ahead,
        };
      }
      ahead += lvl.orders[i].qty;
    }
  }
  return std::nullopt;
}

}  // namespace xynthex
