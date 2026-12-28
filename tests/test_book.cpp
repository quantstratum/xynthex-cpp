// SPDX-License-Identifier: MIT

#include "xynthex/book.hpp"

#include "test_assert.hpp"

using namespace xynthex;

int main() {
  // 1. REST L3 book snapshot + find_order (queue position & lots ahead)
  {
    BookAnswer rest_ans{};
    rest_ans.instrument = 42U;
    rest_ans.inst_seq = 10ULL;
    rest_ans.bids = {
        BookLevel{Uint128::from_u64(3001ULL), 9ULL,
                  {LevelOrder{101ULL, 2ULL}, LevelOrder{102ULL, 5ULL}, LevelOrder{103ULL, 2ULL}}},
        BookLevel{Uint128::from_u64(3000ULL), 4ULL, {LevelOrder{104ULL, 4ULL}}},
    };
    rest_ans.asks = {
        BookLevel{Uint128::from_u64(3002ULL), 7ULL,
                  {LevelOrder{201ULL, 3ULL}, LevelOrder{202ULL, 4ULL}}},
    };

    LocalBook book(42U);
    CHECK(!book.initialized());
    CHECK(book.apply_rest_book(rest_ans).has_value());
    CHECK(book.initialized() && book.inst_seq() == 10ULL);
    CHECK(book.best_bid().has_value() && book.best_bid()->price == Uint128::from_u64(3001ULL));
    CHECK(book.best_ask().has_value() && book.best_ask()->price == Uint128::from_u64(3002ULL));

    auto p101 = book.find_order(101ULL);
    CHECK(p101.has_value());
    CHECK((*p101 == OrderPlacement{Side::Buy, Uint128::from_u64(3001ULL), 0U, 2ULL, 0ULL}));

    auto p102 = book.find_order(102ULL);
    CHECK(p102.has_value());
    CHECK((*p102 == OrderPlacement{Side::Buy, Uint128::from_u64(3001ULL), 1U, 5ULL, 2ULL}));

    auto p103 = book.find_order(103ULL);
    CHECK(p103.has_value());
    CHECK((*p103 == OrderPlacement{Side::Buy, Uint128::from_u64(3001ULL), 2U, 2ULL, 7ULL}));

    auto p202 = book.find_order(202ULL);
    CHECK(p202.has_value());
    CHECK((*p202 == OrderPlacement{Side::Sell, Uint128::from_u64(3002ULL), 1U, 4ULL, 3ULL}));

    CHECK(!book.find_order(9999ULL).has_value());
  }

  // 2. WebSocket multi-part bookSnapshot + bookDelta + stale instSeq ignored + level removal
  {
    LocalBook book(42U);

    WsBookMessage snap_p0{};
    snap_p0.instrument = 42U;
    snap_p0.inst_seq = 20ULL;
    snap_p0.part = 0U;
    snap_p0.last_part = false;
    snap_p0.levels = {
        WsBookLevel{Side::Buy, Uint128::from_u64(5000ULL), 6ULL,
                    std::vector<LevelOrder>{{10ULL, 2ULL}, {11ULL, 4ULL}}},
    };
    CHECK(book.apply_ws_snapshot(snap_p0).has_value());
    CHECK(!book.initialized());  // Not committed until last_part == true

    WsBookMessage snap_p1{};
    snap_p1.instrument = 42U;
    snap_p1.inst_seq = 20ULL;
    snap_p1.part = 1U;
    snap_p1.last_part = true;
    snap_p1.levels = {
        WsBookLevel{Side::Sell, Uint128::from_u64(5005ULL), 3ULL,
                    std::vector<LevelOrder>{{20ULL, 3ULL}}},
    };
    CHECK(book.apply_ws_snapshot(snap_p1).has_value());
    CHECK(book.initialized() && book.inst_seq() == 20ULL);
    CHECK(book.bids().size() == 1U && book.asks().size() == 1U);
    CHECK((book.find_order(11ULL) ==
           OrderPlacement{Side::Buy, Uint128::from_u64(5000ULL), 1U, 4ULL, 2ULL}));

    // Stale delta (inst_seq <= 20) must be ignored
    WsBookMessage stale{};
    stale.instrument = 42U;
    stale.inst_seq = 20ULL;
    stale.part = 0U;
    stale.last_part = true;
    stale.levels = {WsBookLevel{Side::Buy, Uint128::from_u64(5000ULL), 0ULL,
                                std::vector<LevelOrder>{}}};
    CHECK(book.apply_ws_delta(stale).has_value());
    CHECK(book.bids().size() == 1U);

    // Valid delta (inst_seq = 21): iceberg refill moves order 10 to back of queue, ask emptied
    WsBookMessage delta{};
    delta.instrument = 42U;
    delta.inst_seq = 21ULL;
    delta.part = 0U;
    delta.last_part = true;
    delta.levels = {
        WsBookLevel{Side::Buy, Uint128::from_u64(5000ULL), 6ULL,
                    std::vector<LevelOrder>{{11ULL, 4ULL}, {10ULL, 2ULL}}},
        WsBookLevel{Side::Sell, Uint128::from_u64(5005ULL), 0ULL, std::vector<LevelOrder>{}},
    };
    CHECK(book.apply_ws_delta(delta).has_value());
    CHECK(book.inst_seq() == 21ULL);
    CHECK(book.asks().empty());
    CHECK(!book.find_order(20ULL).has_value());
    CHECK((book.find_order(11ULL) ==
           OrderPlacement{Side::Buy, Uint128::from_u64(5000ULL), 0U, 4ULL, 0ULL}));
    CHECK((book.find_order(10ULL) ==
           OrderPlacement{Side::Buy, Uint128::from_u64(5000ULL), 1U, 2ULL, 4ULL}));
  }

  // 3. SBE BookSnapshot (10) + multi-part BookOrders (25) + BookDelta (11) + BookOrders (25)
  {
    LocalBook book{};  // Adopts instrument id 7 from first snapshot

    SbeBookSnapshot snap{};
    snap.instrument = 7U;
    snap.inst_seq = 100ULL;
    snap.part = 0U;
    snap.last_part = true;
    snap.levels = {
        SbeBookLevel{0U, Uint128::from_u64(1000ULL), 5ULL},
        SbeBookLevel{0U, Uint128::from_u64(999ULL), 8ULL},
        SbeBookLevel{1U, Uint128::from_u64(1001ULL), 3ULL},
    };
    CHECK(book.apply_sbe_snapshot(snap).has_value());
    CHECK(book.instrument() == 7U && book.inst_seq() == 100ULL);

    // Multi-part BookOrders (part 0 + part 1) for inst_seq 100
    SbeBookOrders ord_p0{};
    ord_p0.instrument = 7U;
    ord_p0.inst_seq = 100ULL;
    ord_p0.part = 0U;
    ord_p0.last_part = false;
    ord_p0.orders = {
        SbeBookOrder{0U, Uint128::from_u64(1000ULL), 501ULL, 2ULL},
        SbeBookOrder{0U, Uint128::from_u64(1000ULL), 502ULL, 3ULL},
    };
    CHECK(book.apply_sbe_orders(ord_p0).has_value());
    CHECK(!book.find_order(501ULL).has_value());  // Waiting for last_part

    SbeBookOrders ord_p1{};
    ord_p1.instrument = 7U;
    ord_p1.inst_seq = 100ULL;
    ord_p1.part = 1U;
    ord_p1.last_part = true;
    ord_p1.orders = {
        SbeBookOrder{0U, Uint128::from_u64(999ULL), 503ULL, 8ULL},
        SbeBookOrder{1U, Uint128::from_u64(1001ULL), 601ULL, 3ULL},
    };
    CHECK(book.apply_sbe_orders(ord_p1).has_value());
    CHECK((book.find_order(502ULL) ==
           OrderPlacement{Side::Buy, Uint128::from_u64(1000ULL), 1U, 3ULL, 2ULL}));
    CHECK((book.find_order(503ULL) ==
           OrderPlacement{Side::Buy, Uint128::from_u64(999ULL), 0U, 8ULL, 0ULL}));
    CHECK((book.find_order(601ULL) ==
           OrderPlacement{Side::Sell, Uint128::from_u64(1001ULL), 0U, 3ULL, 0ULL}));

    // Delta at inst_seq 101 updates only bid 1000; untouched level 999 must preserve its queue!
    SbeBookDelta delta{};
    delta.instrument = 7U;
    delta.inst_seq = 101ULL;
    delta.part = 0U;
    delta.last_part = true;
    delta.levels = {
        SbeBookLevel{0U, Uint128::from_u64(1000ULL), 4ULL},
    };
    CHECK(book.apply_sbe_delta(delta).has_value());

    SbeBookOrders delta_ords{};
    delta_ords.instrument = 7U;
    delta_ords.inst_seq = 101ULL;
    delta_ords.part = 0U;
    delta_ords.last_part = true;
    delta_ords.orders = {
        SbeBookOrder{0U, Uint128::from_u64(1000ULL), 502ULL, 3ULL},
        SbeBookOrder{0U, Uint128::from_u64(1000ULL), 504ULL, 1ULL},
    };
    CHECK(book.apply_sbe_orders(delta_ords).has_value());
    CHECK(!book.find_order(501ULL).has_value());
    CHECK((book.find_order(502ULL) ==
           OrderPlacement{Side::Buy, Uint128::from_u64(1000ULL), 0U, 3ULL, 0ULL}));
    CHECK((book.find_order(504ULL) ==
           OrderPlacement{Side::Buy, Uint128::from_u64(1000ULL), 1U, 1ULL, 3ULL}));
    // Untouched level 999 still has order 503
    CHECK((book.find_order(503ULL) ==
           OrderPlacement{Side::Buy, Uint128::from_u64(999ULL), 0U, 8ULL, 0ULL}));

    // Wrong instrument id rejected
    SbeBookDelta wrong_inst{};
    wrong_inst.instrument = 99U;
    wrong_inst.inst_seq = 102ULL;
    wrong_inst.last_part = true;
    auto bad = book.apply_sbe_delta(wrong_inst);
    CHECK(!bad.has_value() && bad.error().code == ErrorCode::InvalidArgument);
  }

  return 0;
}
