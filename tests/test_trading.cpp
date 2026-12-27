// SPDX-License-Identifier: MIT

#include "mock_stream.hpp"
#include "test_assert.hpp"
#include "xynthex/trading.hpp"

#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

using namespace xynthex;
using xynthex::test::MockStream;

namespace {

struct CapturedHttpRequest {
  std::string method;
  std::string path;
  std::string raw_body;
  nlohmann::json body;
};

struct HttpReply {
  uint16_t status{200};
  std::string body;
};

class MockRestServer {
 public:
  using Handler = std::function<HttpReply(const CapturedHttpRequest&)>;

  explicit MockRestServer(Handler handler) : handler_(std::move(handler)) {}

  RestClient make_client() {
    return RestClient::with_stream_factory(
        "xynthex.quantstratum.com", 443, "test_token",
        [this]() -> Result<std::unique_ptr<ByteStream>> {
          return std::make_unique<DispatchStream>(*this);
        });
  }

  std::vector<CapturedHttpRequest> requests;

 private:
  class DispatchStream final : public ByteStream {
   public:
    explicit DispatchStream(MockRestServer& srv) : srv_(srv) {}

    Result<void> write_all(std::span<const uint8_t> buf) override {
      tx_.append(reinterpret_cast<const char*>(buf.data()), buf.size());
      return {};
    }

    Result<void> read_exact(std::span<uint8_t> buf) override {
      ensure_dispatched();
      return rx_.read_exact(buf);
    }

    Result<size_t> read_some(std::span<uint8_t> buf) override {
      ensure_dispatched();
      return rx_.read_some(buf);
    }

    void close() noexcept override { rx_.close(); }

   private:
    void ensure_dispatched() {
      if (dispatched_) {
        return;
      }
      dispatched_ = true;
      CapturedHttpRequest req;
      const size_t line_end = tx_.find("\r\n");
      if (line_end != std::string::npos) {
        const std::string line = tx_.substr(0, line_end);
        const size_t sp1 = line.find(' ');
        const size_t sp2 = sp1 != std::string::npos ? line.find(' ', sp1 + 1U) : std::string::npos;
        if (sp1 != std::string::npos && sp2 != std::string::npos) {
          req.method = line.substr(0, sp1);
          req.path = line.substr(sp1 + 1U, sp2 - sp1 - 1U);
        }
      }
      const size_t hdr_end = tx_.find("\r\n\r\n");
      if (hdr_end != std::string::npos) {
        req.raw_body = tx_.substr(hdr_end + 4U);
        if (!req.raw_body.empty()) {
          req.body = nlohmann::json::parse(req.raw_body);
        }
      }
      srv_.requests.push_back(req);
      const HttpReply rep = srv_.handler_(req);
      const std::string status_text =
          rep.status == 200 ? "OK" : (rep.status == 503 ? "Service Unavailable" : "Bad Request");
      const std::string http = "HTTP/1.1 " + std::to_string(rep.status) + " " + status_text +
                               "\r\nContent-Type: application/json\r\nContent-Length: " +
                               std::to_string(rep.body.size()) + "\r\n\r\n" + rep.body;
      rx_.push_rx_str(http);
    }

    MockRestServer& srv_;
    std::string tx_;
    MockStream rx_;
    bool dispatched_{false};
  };

  Handler handler_;
};

void push_ws_json(MockStream& s, const nlohmann::json& j) {
  const std::string text = j.dump();
  s.push_rx(encode_ws_frame(
      WsOpcode::Text,
      std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(text.data()), text.size()), false));
}

std::vector<nlohmann::json> decode_sent_ws_frames(const MockStream& s) {
  MockStream reader;
  reader.push_rx(s.tx_bytes());
  std::vector<nlohmann::json> out;
  while (true) {
    auto f = read_ws_frame(reader);
    if (!f) {
      break;
    }
    if (f->opcode == WsOpcode::Text) {
      out.push_back(nlohmann::json::parse(f->payload));
    }
  }
  return out;
}

InstrumentDefinition make_inst(uint32_t id, std::string symbol, std::string kind, uint64_t min_qty,
                               uint64_t max_qty) {
  InstrumentDefinition inst;
  inst.instrument = id;
  inst.symbol = std::move(symbol);
  inst.kind = std::move(kind);
  inst.min_qty = min_qty;
  inst.max_qty = max_qty;
  return inst;
}

PositionView make_pos(uint32_t id, int64_t lots) {
  PositionView p;
  p.instrument = id;
  p.lots = lots;
  return p;
}

void test_pure_planners() {
  const auto perp = make_inst(1U, "XYZ-PERP", "perp", 10ULL, 100ULL);
  const auto spot = make_inst(2U, "XYZ-USDC", "spot", 1ULL, 1000ULL);
  const auto fut = make_inst(3U, "XYZ-FUT", "future", 5ULL, 50ULL);

  // 1. Long close
  {
    auto plan = plan_close_position(make_pos(1U, 25), &perp);
    CHECK(!plan.skipped.has_value());
    CHECK(plan.tickets.size() == 1U);
    CHECK(plan.tickets[0].instrument == 1U);
    CHECK(plan.tickets[0].side == Side::Sell);
    CHECK(plan.tickets[0].qty == 25ULL);
    CHECK(plan.tickets[0].reduce_only);
  }

  // 2. Short close
  {
    auto plan = plan_close_position(make_pos(1U, -40), &perp);
    CHECK(!plan.skipped.has_value());
    CHECK(plan.tickets.size() == 1U);
    CHECK(plan.tickets[0].side == Side::Buy);
    CHECK(plan.tickets[0].qty == 40ULL);
    CHECK(plan.tickets[0].reduce_only);
  }

  // 3. Flat skipped
  {
    auto plan = plan_close_position(make_pos(1U, 0), &perp);
    CHECK(plan.tickets.empty());
    CHECK(plan.skipped.has_value());
    CHECK(plan.skipped->reason == CloseSkipReason::FlatPosition);
    CHECK(close_skip_reason_name(plan.skipped->reason) == "FlatPosition");
    CHECK(plan.skipped->symbol == "XYZ-PERP");
  }

  // 4. Unknown instrument skipped
  {
    auto plan = plan_close_position(make_pos(99U, 10), nullptr);
    CHECK(plan.tickets.empty());
    CHECK(plan.skipped.has_value());
    CHECK(plan.skipped->reason == CloseSkipReason::UnknownInstrument);
  }

  // 5. Spot skipped
  {
    auto plan = plan_close_position(make_pos(2U, 15), &spot);
    CHECK(plan.tickets.empty());
    CHECK(plan.skipped.has_value());
    CHECK(plan.skipped->reason == CloseSkipReason::SpotInstrument);
    CHECK(plan.skipped->symbol == "XYZ-USDC");
  }

  // 6. Dust close (< min_qty) is ALLOWED!
  {
    auto plan = plan_close_position(make_pos(1U, 3), &perp);
    CHECK(!plan.skipped.has_value());
    CHECK(plan.tickets.size() == 1U);
    CHECK(plan.tickets[0].side == Side::Sell);
    CHECK(plan.tickets[0].qty == 3ULL);
    CHECK(plan.tickets[0].reduce_only);
  }

  // 7. Oversize (> max_qty) skipped when split_oversize=false
  {
    auto plan = plan_close_position(make_pos(1U, 250), &perp, false);
    CHECK(plan.tickets.empty());
    CHECK(plan.skipped.has_value());
    CHECK(plan.skipped->reason == CloseSkipReason::ExceedsMaxQty);
    CHECK(plan.skipped->detail ==
          "position exceeds max order size; close from ticket or enable split_oversize");
  }

  // 8. Oversize (> max_qty) split into chunks + remainder when split_oversize=true
  {
    auto plan = plan_close_position(make_pos(1U, -250), &perp, true);
    CHECK(!plan.skipped.has_value());
    CHECK(plan.tickets.size() == 3U);
    CHECK(plan.tickets[0].side == Side::Buy && plan.tickets[0].qty == 100ULL);
    CHECK(plan.tickets[1].side == Side::Buy && plan.tickets[1].qty == 100ULL);
    CHECK(plan.tickets[2].side == Side::Buy && plan.tickets[2].qty == 50ULL);
    CHECK(plan.tickets[0].reduce_only && plan.tickets[1].reduce_only &&
          plan.tickets[2].reduce_only);
  }

  // 9. plan_close_all with mixed positions and instrument_filter
  {
    const std::vector<PositionView> positions = {
        make_pos(1U, 20),   // long perp -> ticket
        make_pos(2U, 50),   // spot -> skipped
        make_pos(3U, -75),  // oversize future -> skipped (when split=false)
        make_pos(99U, 5),   // unknown -> skipped
        make_pos(1U, 0),    // flat -> skipped
    };
    const std::vector<InstrumentDefinition> insts = {perp, spot, fut};

    auto all_no_split = plan_close_all(positions, insts, std::nullopt, false);
    CHECK(all_no_split.tickets.size() == 1U);
    CHECK(all_no_split.tickets[0].instrument == 1U && all_no_split.tickets[0].qty == 20ULL);
    CHECK(all_no_split.skipped.size() == 4U);

    auto filtered_split = plan_close_all(positions, insts, 3U, true);
    CHECK(filtered_split.skipped.empty());
    CHECK(filtered_split.tickets.size() == 2U);
    CHECK(filtered_split.tickets[0].qty == 50ULL && filtered_split.tickets[0].side == Side::Buy);
    CHECK(filtered_split.tickets[1].qty == 25ULL && filtered_split.tickets[1].side == Side::Buy);
  }

  // 10. build_tp_sl_tickets: long, short, single leg, validation errors
  {
    // Long TP + SL
    auto long_pair = build_tp_sl_tickets(TpSlRequest{
        .instrument = 1U,
        .position_lots = 10,
        .tp_level = Uint128::from_u64(11000ULL),
        .sl_level = Uint128::from_u64(9000ULL),
        .source = TriggerSource::Mark,
    });
    CHECK(long_pair.has_value());
    CHECK(long_pair->size() == 2U);
    CHECK((*long_pair)[0].side == Side::Sell && (*long_pair)[0].op == TriggerOp::AtOrAbove &&
          (*long_pair)[0].level == Uint128::from_u64(11000ULL) && (*long_pair)[0].qty == 10ULL &&
          (*long_pair)[0].ord_type == OrdType::Market && (*long_pair)[0].tif == TimeInForce::None &&
          (*long_pair)[0].reduce_only);
    CHECK((*long_pair)[1].side == Side::Sell && (*long_pair)[1].op == TriggerOp::AtOrBelow &&
          (*long_pair)[1].level == Uint128::from_u64(9000ULL) && (*long_pair)[1].qty == 10ULL);

    // Short TP + SL with partial qty
    auto short_pair = build_tp_sl_tickets(TpSlRequest{
        .instrument = 1U,
        .position_lots = -10,
        .tp_level = Uint128::from_u64(9000ULL),
        .sl_level = Uint128::from_u64(11000ULL),
        .source = TriggerSource::Last,
        .qty = 4ULL,
        .max_qty = 100ULL,
    });
    CHECK(short_pair.has_value());
    CHECK(short_pair->size() == 2U);
    CHECK((*short_pair)[0].side == Side::Buy && (*short_pair)[0].op == TriggerOp::AtOrBelow &&
          (*short_pair)[0].qty == 4ULL && (*short_pair)[0].source == TriggerSource::Last);
    CHECK((*short_pair)[1].side == Side::Buy && (*short_pair)[1].op == TriggerOp::AtOrAbove &&
          (*short_pair)[1].qty == 4ULL);

    // Single-leg SL only
    auto sl_only = build_tp_sl_tickets(TpSlRequest{
        .instrument = 1U,
        .position_lots = 5,
        .sl_level = Uint128::from_u64(9500ULL),
    });
    CHECK(sl_only.has_value() && sl_only->size() == 1U);
    CHECK((*sl_only)[0].op == TriggerOp::AtOrBelow);

    // Validation errors
    CHECK(!build_tp_sl_tickets(TpSlRequest{.instrument = 1U,
                                           .position_lots = 0,
                                           .tp_level = Uint128::from_u64(100ULL)})
               .has_value());
    CHECK(!build_tp_sl_tickets(TpSlRequest{.instrument = 1U, .position_lots = 5}).has_value());
    CHECK(!build_tp_sl_tickets(TpSlRequest{.instrument = 1U,
                                           .position_lots = 5,
                                           .tp_level = Uint128::from_u64(0ULL)})
               .has_value());
    CHECK(!build_tp_sl_tickets(TpSlRequest{.instrument = 1U,
                                           .position_lots = 5,
                                           .tp_level = Uint128::from_u64(100ULL),
                                           .qty = 6ULL})
               .has_value());
    CHECK(!build_tp_sl_tickets(TpSlRequest{.instrument = 1U,
                                           .position_lots = 50,
                                           .tp_level = Uint128::from_u64(100ULL),
                                           .qty = 20ULL,
                                           .max_qty = 10ULL})
               .has_value());
  }
}

void test_rest_close_and_cancel() {
  // 1. REST close_position & close_all_positions (verifying tif and price are OMITTED!)
  {
    MockRestServer srv([](const CapturedHttpRequest& req) -> HttpReply {
      if (req.method == "GET" && req.path.starts_with("/api/v1/positions")) {
        return {200,
                R"({"seq":"1","t":"100","positions":[)"
                R"({"positionId":"p1","instrument":1,"lots":"25","basis":"0","realised":"0","fees":"0","funding":"0"},)"
                R"({"positionId":"p2","instrument":2,"lots":"10","basis":"0","realised":"0","fees":"0","funding":"0"},)"
                R"({"positionId":"p3","instrument":3,"lots":"-8","basis":"0","realised":"0","fees":"0","funding":"0"}]})"};
      }
      if (req.method == "GET" && req.path == "/api/v1/instruments") {
        return {200,
                R"({"defSeq":"1","feedSeq":"1","releaseT":"100","instruments":[)"
                R"({"instrument":1,"symbol":"XYZ-PERP","kind":"perp","minQty":"1","maxQty":"100"},)"
                R"({"instrument":2,"symbol":"XYZ-USDC","kind":"spot","minQty":"1","maxQty":"100"},)"
                R"({"instrument":3,"symbol":"XYZ-FUT","kind":"future","minQty":"1","maxQty":"100"}]})"};
      }
      if (req.method == "POST" && req.path == "/api/v1/orders") {
        // Verify REST market order omits tif and price!
        CHECK(req.body["ordType"] == "market");
        CHECK(req.body["reduceOnly"] == true);
        CHECK(!req.body.contains("tif"));
        CHECK(!req.body.contains("price"));
        if (req.body["instrument"] == 3) {
          return {200, R"({"outcome":"rejected","reason":"NoOppositePrice"})"};
        }
        return {200, R"({"outcome":"accepted","orderId":"7001","status":"filled"})"};
      }
      return {404, R"({"reason":"not found"})"};
    });

    auto rest = srv.make_client();
    RestTrading trading(rest, 500ULL);

    auto res = trading.close_all_positions();
    CHECK(res.has_value());
    CHECK(res->sent.size() == 1U);
    CHECK(res->sent[0].cl_ord_id == 500ULL);
    CHECK(res->sent[0].order_id.has_value() && *res->sent[0].order_id == 7001ULL);
    CHECK(res->sent[0].side == Side::Sell && res->sent[0].qty == 25ULL);
    CHECK(res->skipped.size() == 1U && res->skipped[0].reason == CloseSkipReason::SpotInstrument);
    CHECK(res->failures.size() == 1U && res->failures[0].instrument == 3U &&
          res->failures[0].reason == "NoOppositePrice");

    // Also test single close_position(1U)
    auto single = trading.close_position(1U);
    CHECK(single.has_value());
    CHECK(single->sent.size() == 1U && single->sent[0].cl_ord_id == 502ULL);
    CHECK(!single->skipped.has_value() && single->failures.empty());
  }

  // 2. REST cancel_all_orders (own session mass cancel + other session individual cancels + failure)
  {
    MockRestServer srv([](const CapturedHttpRequest& req) -> HttpReply {
      if (req.method == "GET" && req.path == "/api/v1/orders") {
        return {200,
                R"({"orders":[)"
                R"({"orderId":"101","clOrdId":"1","session":10,"instrument":1,"side":"buy","price":"100","leaves":"5","cumQty":"0","status":"open"},)"
                R"({"orderId":"102","clOrdId":"2","session":10,"instrument":1,"side":"sell","price":"105","leaves":"5","cumQty":"0","status":"open"},)"
                R"({"orderId":"201","clOrdId":"3","session":20,"instrument":1,"side":"buy","price":"99","leaves":"3","cumQty":"0","status":"open"},)"
                R"({"orderId":"202","clOrdId":"4","session":20,"instrument":1,"side":"buy","price":"98","leaves":"3","cumQty":"0","status":"open"},)"
                R"({"orderId":"301","clOrdId":"5","session":20,"instrument":2,"side":"buy","price":"50","leaves":"1","cumQty":"0","status":"open"}]})"};
      }
      if (req.method == "GET" && req.path == "/api/v1/session") {
        return {200, R"({"session":10,"cod":"on"})"};
      }
      if (req.method == "DELETE" && req.path == "/api/v1/orders?instrument=1") {
        return {200, R"({"outcome":"applied","orders":2})"};
      }
      if (req.method == "DELETE" && req.path == "/api/v1/orders/201") {
        return {200, R"({"outcome":"accepted","orderId":"201","status":"cancelled"})"};
      }
      if (req.method == "DELETE" && req.path == "/api/v1/orders/202") {
        return {200, R"({"outcome":"rejected","reason":"UnknownOrder"})"};
      }
      return {404, R"({"reason":"unexpected"})"};
    });

    auto rest = srv.make_client();
    RestTrading trading(rest);
    auto res = trading.cancel_all_orders(1U);
    CHECK(res.has_value());
    CHECK(res->own_session_orders == 2U);
    CHECK(res->mass_cancelled_count == 2U);
    CHECK(res->individual_cancelled.size() == 1U && res->individual_cancelled[0] == 201ULL);
    CHECK(res->failures.size() == 1U && res->failures[0].order_id == 202ULL &&
          res->failures[0].reason == "UnknownOrder");
  }
}

void test_rest_triggers() {
  // 1. place_tp_sl: single leg (no oco), 2-leg OCO happy path, 2-leg OCO rollback on leg 2 reject
  {
    int mode = 0;  // 0=happy, 1=reject leg 2
    MockRestServer srv([&](const CapturedHttpRequest& req) -> HttpReply {
      if (req.method == "POST" && req.path == "/api/v1/triggers") {
        CHECK(req.body["ordType"] == "market");
        CHECK(!req.body.contains("tif"));
        CHECK(!req.body.contains("price"));
        if (mode == 1 && req.body["op"] == "atOrBelow") {
          return {200, R"({"outcome":"rejected","reason":"PriceBand"})"};
        }
        return {200, R"({"outcome":"accepted","triggerId":"9001"})"};
      }
      if (req.method == "DELETE" && req.path.starts_with("/api/v1/triggers/")) {
        return {200, R"({"outcome":"accepted"})"};
      }
      return {404, R"({"reason":"unexpected"})"};
    });

    auto rest = srv.make_client();
    RestTrading trading(rest, 1000ULL);

    // Single leg TP only -> oco omitted
    auto lone = trading.place_tp_sl(TpSlRequest{
        .instrument = 1U,
        .position_lots = 10,
        .tp_level = Uint128::from_u64(12000ULL),
    });
    CHECK(lone.has_value());
    CHECK(lone->oco_group == 0ULL);
    CHECK(lone->placed.size() == 1U && lone->placed[0].cl_ord_id == 1000ULL);
    CHECK(!lone->rejected_leg.has_value());
    CHECK(!srv.requests.back().body.contains("oco"));

    // 2-leg OCO happy path -> oco == cl_ord_id of leg 1 on BOTH legs
    auto pair = trading.place_tp_sl(TpSlRequest{
        .instrument = 1U,
        .position_lots = 10,
        .tp_level = Uint128::from_u64(12000ULL),
        .sl_level = Uint128::from_u64(9000ULL),
    });
    CHECK(pair.has_value());
    CHECK(pair->oco_group == 1001ULL);
    CHECK(pair->placed.size() == 2U);
    CHECK(pair->placed[0].cl_ord_id == 1001ULL && pair->placed[0].oco == 1001ULL);
    CHECK(pair->placed[1].cl_ord_id == 1002ULL && pair->placed[1].oco == 1001ULL);
    const size_t n = srv.requests.size();
    CHECK(srv.requests[n - 2U].body["oco"] == "1001");
    CHECK(srv.requests[n - 1U].body["oco"] == "1001");

    // 2-leg OCO rollback when leg 2 is rejected
    mode = 1;
    const size_t before_rb = srv.requests.size();
    auto rb = trading.place_tp_sl(TpSlRequest{
        .instrument = 1U,
        .position_lots = 10,
        .tp_level = Uint128::from_u64(12000ULL),
        .sl_level = Uint128::from_u64(9000ULL),
    });
    CHECK(rb.has_value());
    CHECK(rb->oco_group == 1003ULL);
    CHECK(rb->placed.empty());
    CHECK(rb->rolled_back.size() == 1U && rb->rolled_back[0] == 1003ULL);
    CHECK(rb->rejected_leg.has_value() && rb->rejected_leg->cl_ord_id == 1004ULL &&
          rb->rejected_leg->leg_index == 1U && rb->rejected_leg->reason == "PriceBand");
    CHECK(rb->rollback_errors.empty());
    // Verify DELETE /api/v1/triggers/1003 was sent!
    CHECK(srv.requests.size() == before_rb + 3U);
    CHECK(srv.requests.back().method == "DELETE");
    CHECK(srv.requests.back().path == "/api/v1/triggers/1003");
  }

  // 2. replace_triggers: happy path (new first, then cancel old), rejection preserves old, non-reduceOnly rejected
  {
    bool reject_leg2 = false;
    MockRestServer srv([&](const CapturedHttpRequest& req) -> HttpReply {
      if (req.method == "POST" && req.path == "/api/v1/triggers") {
        if (reject_leg2 && req.body["op"] == "atOrBelow") {
          return {200, R"({"outcome":"rejected","reason":"InsufficientCollateral"})"};
        }
        return {200, R"({"outcome":"accepted","triggerId":"8001"})"};
      }
      if (req.method == "DELETE" && req.path.starts_with("/api/v1/triggers/")) {
        return {200, R"({"outcome":"accepted"})"};
      }
      return {404, R"({"reason":"unexpected"})"};
    });

    auto rest = srv.make_client();
    RestTrading trading(rest, 2000ULL);

    auto tickets = build_tp_sl_tickets(TpSlRequest{
        .instrument = 1U,
        .position_lots = 10,
        .tp_level = Uint128::from_u64(13000ULL),
        .sl_level = Uint128::from_u64(8500ULL),
    });
    CHECK(tickets.has_value());

    // Non-reduceOnly rejected before any HTTP call
    auto bad_tickets = *tickets;
    bad_tickets[0].reduce_only = false;
    const std::vector<uint64_t> old_ids = {1001ULL, 1002ULL};
    auto bad_res = trading.replace_triggers(old_ids, bad_tickets);
    CHECK(!bad_res.has_value());
    CHECK(bad_res.error().code == ErrorCode::InvalidArgument);
    CHECK(srv.requests.empty());

    // Happy path: POST leg1, POST leg2, DELETE 1001, DELETE 1002
    auto ok = trading.replace_triggers(old_ids, *tickets);
    CHECK(ok.has_value());
    CHECK(!ok->old_kept);
    CHECK(ok->placed_new.size() == 2U);
    CHECK(ok->cancelled_old.size() == 2U && ok->cancelled_old[0] == 1001ULL &&
          ok->cancelled_old[1] == 1002ULL);
    CHECK(srv.requests.size() == 4U);
    CHECK(srv.requests[0].method == "POST" && srv.requests[1].method == "POST");
    CHECK(srv.requests[2].method == "DELETE" && srv.requests[2].path == "/api/v1/triggers/1001");
    CHECK(srv.requests[3].method == "DELETE" && srv.requests[3].path == "/api/v1/triggers/1002");

    // Rejection path: leg 2 rejected -> leg 1 rolled back, old triggers NOT cancelled!
    reject_leg2 = true;
    const size_t before = srv.requests.size();
    auto fail = trading.replace_triggers(old_ids, *tickets);
    CHECK(fail.has_value());
    CHECK(fail->old_kept);
    CHECK(fail->cancelled_old.empty());
    CHECK(fail->placed_new.empty());
    CHECK(fail->rolled_back_new.size() == 1U && fail->rolled_back_new[0] == 2002ULL);
    CHECK(fail->rejected_reason.has_value() && *fail->rejected_reason == "InsufficientCollateral");
    // Only POST 2002, POST 2003, DELETE 2002; no delete for 1001 or 1002.
    CHECK(srv.requests.size() == before + 3U);
    CHECK(srv.requests.back().method == "DELETE" &&
          srv.requests.back().path == "/api/v1/triggers/2002");
  }

  // 3. place_triggers_again: mix of 1-leg, 2-leg, invalid size, and 2-leg rollback
  {
    MockRestServer srv([](const CapturedHttpRequest& req) -> HttpReply {
      if (req.method == "POST" && req.path == "/api/v1/triggers") {
        if (req.body["level"] == "7777") {
          return {200, R"({"outcome":"rejected","reason":"PriceBand"})"};
        }
        return {200, R"({"outcome":"accepted","triggerId":"6001"})"};
      }
      if (req.method == "DELETE" && req.path.starts_with("/api/v1/triggers/")) {
        return {200, R"({"outcome":"accepted"})"};
      }
      return {404, R"({"reason":"unexpected"})"};
    });

    auto rest = srv.make_client();
    RestTrading trading(rest, 3000ULL);

    TriggerTicket t1{
        .instrument = 1U,
        .side = Side::Sell,
        .qty = 5ULL,
        .source = TriggerSource::Mark,
        .op = TriggerOp::AtOrAbove,
        .level = Uint128::from_u64(11000ULL),
    };
    TriggerTicket t2{
        .instrument = 1U,
        .side = Side::Sell,
        .qty = 5ULL,
        .source = TriggerSource::Mark,
        .op = TriggerOp::AtOrBelow,
        .level = Uint128::from_u64(9000ULL),
    };
    TriggerTicket t_bad_leg2 = t2;
    t_bad_leg2.level = Uint128::from_u64(7777ULL);

    const std::vector<std::vector<TriggerTicket>> groups = {
        {t1},                 // group 0: 1-leg OK
        {t1, t2},             // group 1: 2-leg OCO OK
        {},                   // group 2: empty -> invalid
        {t1, t2, t1},         // group 3: 3 legs -> invalid
        {t1, t_bad_leg2},     // group 4: 2-leg rollback
    };

    auto res = trading.place_triggers_again(groups);
    CHECK(res.has_value() && res->size() == 5U);
    CHECK(!(*res)[0].error.has_value() && (*res)[0].placed_cl_ord_ids.size() == 1U &&
          (*res)[0].placed_cl_ord_ids[0] == 3000ULL && (*res)[0].oco_group == 0ULL);
    CHECK(!(*res)[1].error.has_value() && (*res)[1].placed_cl_ord_ids.size() == 2U &&
          (*res)[1].oco_group == 3001ULL);
    CHECK((*res)[2].error.has_value() && *(*res)[2].error == "not a single trigger or a pair");
    CHECK((*res)[3].error.has_value() && *(*res)[3].error == "not a single trigger or a pair");
    CHECK((*res)[4].error.has_value() && *(*res)[4].error == "PriceBand");
    CHECK((*res)[4].placed_cl_ord_ids.empty());
    CHECK((*res)[4].rolled_back.size() == 1U && (*res)[4].rolled_back[0] == 3003ULL);
  }
}

void test_ws_trading() {
  // 1. WS close_all_positions (verifying tif="ioc", price="0", interleaved heartbeat)
  {
    auto mock = std::make_unique<MockStream>();
    auto* raw = mock.get();

    // Queue an interleaved heartbeat, then orderAccepted for reqRef=1, then orderRejected for reqRef=2
    push_ws_json(*raw, {{"type", "heartbeat"}, {"t", "12345"}});
    push_ws_json(*raw, {{"type", "orderAccepted"}, {"reqRef", "1"}, {"orderId", "8101"}, {"clOrdId", "100"}});
    push_ws_json(*raw, {{"type", "orderRejected"}, {"reqRef", "2"}, {"clOrdId", "101"}, {"reason", "NoOppositePrice"}});

    size_t unmatched_count = 0U;
    auto ws = WsClient::from_stream(std::move(mock));
    WsTrading trading(ws, 1ULL, 100ULL, [&](const WsServerFrame& f) {
      if (f.kind == WsServerFrameKind::Heartbeat) {
        ++unmatched_count;
      }
    });

    const std::vector<PositionView> positions = {
        make_pos(1U, 15),
        make_pos(2U, 20),  // spot -> skipped
        make_pos(3U, -5),
    };
    const std::vector<InstrumentDefinition> insts = {
        make_inst(1U, "XYZ-PERP", "perp", 1ULL, 100ULL),
        make_inst(2U, "XYZ-USDC", "spot", 1ULL, 100ULL),
        make_inst(3U, "XYZ-FUT", "future", 1ULL, 100ULL),
    };

    auto res = trading.close_all_positions(positions, insts);
    CHECK(res.has_value());
    CHECK(unmatched_count == 1U);
    CHECK(res->sent.size() == 1U && res->sent[0].order_id.has_value() &&
          *res->sent[0].order_id == 8101ULL);
    CHECK(res->skipped.size() == 1U && res->skipped[0].reason == CloseSkipReason::SpotInstrument);
    CHECK(res->failures.size() == 1U && res->failures[0].reason == "NoOppositePrice");

    auto frames = decode_sent_ws_frames(*raw);
    CHECK(frames.size() == 2U);
    CHECK(frames[0]["type"] == "newOrder");
    CHECK(frames[0]["ordType"] == "market");
    CHECK(frames[0]["price"] == "0");
    CHECK(frames[0]["tif"] == "ioc");
    CHECK(frames[0]["reduceOnly"] == true);
    CHECK(frames[0]["side"] == "sell");
    CHECK(frames[1]["side"] == "buy");
    CHECK(frames[1]["tif"] == "ioc");
  }

  // 2. WS cancel_all_orders (own session massCancel + other session cancelOrder)
  {
    auto mock = std::make_unique<MockStream>();
    auto* raw = mock.get();

    push_ws_json(*raw, {{"type", "massCancelReport"}, {"reqRef", "1"}, {"outcome", "applied"}, {"orders", 2}});
    push_ws_json(*raw, {{"type", "orderDone"}, {"reqRef", "2"}, {"orderId", "201"}});
    push_ws_json(*raw, {{"type", "cancelRejected"}, {"reqRef", "3"}, {"orderId", "202"}, {"reason", "NotOwner"}});

    auto ws = WsClient::from_stream(std::move(mock));
    WsTrading trading(ws, 1ULL, 100ULL);

    const std::vector<OpenOrder> open_orders = {
        OpenOrder{.order_id = 101ULL, .cl_ord_id = 1ULL, .session = 10U, .instrument = 1U},
        OpenOrder{.order_id = 102ULL, .cl_ord_id = 2ULL, .session = 10U, .instrument = 1U},
        OpenOrder{.order_id = 201ULL, .cl_ord_id = 3ULL, .session = 20U, .instrument = 1U},
        OpenOrder{.order_id = 202ULL, .cl_ord_id = 4ULL, .session = 20U, .instrument = 1U},
        OpenOrder{.order_id = 301ULL, .cl_ord_id = 5ULL, .session = 20U, .instrument = 2U},
    };

    auto res = trading.cancel_all_orders(open_orders, 10U, 1U);
    CHECK(res.has_value());
    CHECK(res->own_session_orders == 2U);
    CHECK(res->mass_cancelled_count == 2U);
    CHECK(res->individual_cancelled.size() == 1U && res->individual_cancelled[0] == 201ULL);
    CHECK(res->failures.size() == 1U && res->failures[0].order_id == 202ULL &&
          res->failures[0].reason == "NotOwner");

    auto frames = decode_sent_ws_frames(*raw);
    CHECK(frames.size() == 3U);
    CHECK(frames[0]["type"] == "massCancel" && frames[0]["instrument"] == 1);
    CHECK(frames[1]["type"] == "cancelOrder" && frames[1]["by"] == "orderId" &&
          frames[1]["orderId"] == "201");
    CHECK(frames[2]["type"] == "cancelOrder" && frames[2]["orderId"] == "202");
  }

  // 3. WS place_tp_sl: 2-leg OCO rollback + tif="" verification
  {
    auto mock = std::make_unique<MockStream>();
    auto* raw = mock.get();

    // leg 1 accepted (reqRef=1, clOrdId=500), leg 2 rejected (reqRef=2, clOrdId=501), rollback cancel (reqRef=3, clOrdId=500)
    push_ws_json(*raw, {{"type", "triggerAccepted"}, {"reqRef", "1"}, {"clOrdId", "500"}, {"triggerId", "77"}});
    push_ws_json(*raw, {{"type", "triggerRejected"}, {"reqRef", "2"}, {"clOrdId", "501"}, {"reason", "PriceBand"}});
    push_ws_json(*raw, {{"type", "triggerCancelled"}, {"reqRef", "3"}, {"clOrdId", "500"}});

    auto ws = WsClient::from_stream(std::move(mock));
    WsTrading trading(ws, 1ULL, 500ULL);

    auto res = trading.place_tp_sl(TpSlRequest{
        .instrument = 1U,
        .position_lots = -10,
        .tp_level = Uint128::from_u64(9000ULL),
        .sl_level = Uint128::from_u64(11000ULL),
    });
    CHECK(res.has_value());
    CHECK(res->oco_group == 500ULL);
    CHECK(res->placed.empty());
    CHECK(res->rolled_back.size() == 1U && res->rolled_back[0] == 500ULL);
    CHECK(res->rejected_leg.has_value() && res->rejected_leg->cl_ord_id == 501ULL &&
          res->rejected_leg->reason == "PriceBand");

    auto frames = decode_sent_ws_frames(*raw);
    CHECK(frames.size() == 3U);
    CHECK(frames[0]["type"] == "placeTrigger" && frames[0]["tif"] == "" &&
          frames[0]["price"] == "0" && frames[0]["oco"] == "500" && frames[0]["side"] == "buy" &&
          frames[0]["op"] == "atOrBelow");
    CHECK(frames[1]["type"] == "placeTrigger" && frames[1]["tif"] == "" &&
          frames[1]["oco"] == "500" && frames[1]["op"] == "atOrAbove");
    CHECK(frames[2]["type"] == "cancelTrigger" && frames[2]["clOrdId"] == "500");
  }

  // 4. WS replace_triggers: happy path + rejection path keeping old triggers
  {
    auto mock = std::make_unique<MockStream>();
    auto* raw = mock.get();

    // Happy path: new leg 1 (reqRef=1), new leg 2 (reqRef=2), cancel old 88 (reqRef=3), cancel old 89 (reqRef=4)
    push_ws_json(*raw, {{"type", "triggerAccepted"}, {"reqRef", "1"}, {"clOrdId", "600"}});
    push_ws_json(*raw, {{"type", "triggerAccepted"}, {"reqRef", "2"}, {"clOrdId", "601"}});
    push_ws_json(*raw, {{"type", "triggerCancelled"}, {"reqRef", "3"}, {"clOrdId", "88"}});
    push_ws_json(*raw, {{"type", "triggerCancelled"}, {"reqRef", "4"}, {"clOrdId", "89"}});

    // Rejection path: new leg 1 (reqRef=5), new leg 2 edgeReject (reqRef=6), rollback cancel 602 (reqRef=7)
    push_ws_json(*raw, {{"type", "triggerAccepted"}, {"reqRef", "5"}, {"clOrdId", "602"}});
    push_ws_json(*raw, {{"type", "edgeReject"}, {"reqRef", "6"}, {"reason", "RateLimited"}});
    push_ws_json(*raw, {{"type", "triggerCancelled"}, {"reqRef", "7"}, {"clOrdId", "602"}});

    auto ws = WsClient::from_stream(std::move(mock));
    WsTrading trading(ws, 1ULL, 600ULL);

    auto tickets = build_tp_sl_tickets(TpSlRequest{
        .instrument = 1U,
        .position_lots = 5,
        .tp_level = Uint128::from_u64(12000ULL),
        .sl_level = Uint128::from_u64(9000ULL),
    });
    CHECK(tickets.has_value());
    const std::vector<uint64_t> old_ids = {88ULL, 89ULL};

    auto ok = trading.replace_triggers(old_ids, *tickets);
    CHECK(ok.has_value());
    CHECK(!ok->old_kept);
    CHECK(ok->placed_new.size() == 2U);
    CHECK(ok->cancelled_old.size() == 2U && ok->cancelled_old[0] == 88ULL &&
          ok->cancelled_old[1] == 89ULL);

    auto fail = trading.replace_triggers(old_ids, *tickets);
    CHECK(fail.has_value());
    CHECK(fail->old_kept);
    CHECK(fail->cancelled_old.empty());
    CHECK(fail->rolled_back_new.size() == 1U && fail->rolled_back_new[0] == 602ULL);
    CHECK(fail->rejected_reason.has_value() && *fail->rejected_reason == "RateLimited");

    auto frames = decode_sent_ws_frames(*raw);
    CHECK(frames.size() == 7U);
    CHECK(frames[6]["type"] == "cancelTrigger" && frames[6]["clOrdId"] == "602");
  }

  // 5. WS place_triggers_again: mix of 1-leg, invalid size, and 2-leg OCO rollback
  {
    auto mock = std::make_unique<MockStream>();
    auto* raw = mock.get();

    // Group 0 (1-leg): reqRef=1 clOrdId=700 accepted
    push_ws_json(*raw, {{"type", "triggerAccepted"}, {"reqRef", "1"}, {"clOrdId", "700"}});
    // Group 2 (2-leg rollback): reqRef=2 clOrdId=701 accepted, reqRef=3 clOrdId=702 rejected, reqRef=4 cancel 701
    push_ws_json(*raw, {{"type", "triggerAccepted"}, {"reqRef", "2"}, {"clOrdId", "701"}});
    push_ws_json(*raw, {{"type", "triggerRejected"}, {"reqRef", "3"}, {"clOrdId", "702"}, {"reason", "Unsupported"}});
    push_ws_json(*raw, {{"type", "triggerCancelled"}, {"reqRef", "4"}, {"clOrdId", "701"}});

    auto ws = WsClient::from_stream(std::move(mock));
    WsTrading trading(ws, 1ULL, 700ULL);

    TriggerTicket t1{
        .instrument = 1U,
        .side = Side::Sell,
        .qty = 5ULL,
        .source = TriggerSource::Mark,
        .op = TriggerOp::AtOrAbove,
        .level = Uint128::from_u64(11000ULL),
    };
    TriggerTicket t2 = t1;
    t2.op = TriggerOp::AtOrBelow;
    t2.level = Uint128::from_u64(9000ULL);

    const std::vector<std::vector<TriggerTicket>> groups = {
        {t1},
        {},
        {t1, t2},
    };

    auto res = trading.place_triggers_again(groups);
    CHECK(res.has_value() && res->size() == 3U);
    CHECK(!(*res)[0].error.has_value() && (*res)[0].placed_cl_ord_ids.size() == 1U &&
          (*res)[0].placed_cl_ord_ids[0] == 700ULL && (*res)[0].oco_group == 0ULL);
    CHECK((*res)[1].error.has_value() && *(*res)[1].error == "not a single trigger or a pair");
    CHECK((*res)[2].error.has_value() && *(*res)[2].error == "Unsupported");
    CHECK((*res)[2].rolled_back.size() == 1U && (*res)[2].rolled_back[0] == 701ULL);
  }
}

void test_rest_read_retry() {
  // 1. 503 IngressFull:hub on GET /api/v1/positions followed by 200 succeeds.
  {
    size_t positions_calls = 0U;
    MockRestServer srv([&](const CapturedHttpRequest& req) -> HttpReply {
      if (req.method == "GET" && req.path.starts_with("/api/v1/positions")) {
        ++positions_calls;
        if (positions_calls <= 2U) {
          return {503, R"({"reason":"IngressFull:hub"})"};
        }
        return {200,
                R"({"seq":"1","t":"100","positions":[)"
                R"({"positionId":"p1","instrument":1,"lots":"10","basis":"0","realised":"0","fees":"0","funding":"0"}]})"};
      }
      if (req.method == "GET" && req.path == "/api/v1/instruments") {
        return {200,
                R"({"defSeq":"1","feedSeq":"1","releaseT":"100","instruments":[)"
                R"({"instrument":1,"symbol":"XYZ-PERP","kind":"perp","minQty":"1","maxQty":"100"}]})"};
      }
      if (req.method == "POST" && req.path == "/api/v1/orders") {
        return {200, R"({"outcome":"accepted","orderId":"7701","status":"filled"})"};
      }
      return {404, R"({"reason":"unexpected"})"};
    });

    auto rest = srv.make_client();
    RestTrading trading(rest, 100ULL,
                        ReadRetryConfig{.max_wait_ms = 500U, .initial_delay_ms = 5U, .max_delay_ms = 20U});
    auto res = trading.close_all_positions();
    CHECK(res.has_value());
    CHECK(positions_calls == 3U);
    CHECK(res->sent.size() == 1U);
    CHECK(res->sent[0].order_id.has_value() && *res->sent[0].order_id == 7701ULL);
  }

  // 2. Persistent 503 IngressFull:hub exhausts retries and preserves status 503 and reason.
  {
    size_t positions_calls = 0U;
    MockRestServer srv([&](const CapturedHttpRequest& req) -> HttpReply {
      if (req.method == "GET" && req.path.starts_with("/api/v1/positions")) {
        ++positions_calls;
        return {503, R"({"reason":"IngressFull:hub"})"};
      }
      return {404, R"({"reason":"unexpected"})"};
    });

    auto rest = srv.make_client();
    RestTrading trading(rest);
    trading.set_read_retry(
        ReadRetryConfig{.max_wait_ms = 35U, .initial_delay_ms = 5U, .max_delay_ms = 15U});
    CHECK(trading.read_retry().max_wait_ms == 35U);

    auto res = trading.close_all_positions();
    CHECK(!res.has_value());
    CHECK(positions_calls >= 2U);
    CHECK(res.error().code == ErrorCode::HttpError);
    CHECK(res.error().detail_code.has_value() && *res.error().detail_code == 503U);
    CHECK(res.error().message.find("IngressFull:hub") != std::string::npos);
  }

  // 3. 503 IngressFull:hub on POST /api/v1/orders is NEVER retried (request count == 1).
  {
    size_t post_order_calls = 0U;
    MockRestServer srv([&](const CapturedHttpRequest& req) -> HttpReply {
      if (req.method == "POST" && req.path == "/api/v1/orders") {
        ++post_order_calls;
        return {503, R"({"reason":"IngressFull:hub"})"};
      }
      return {404, R"({"reason":"unexpected"})"};
    });

    auto rest = srv.make_client();
    RestTrading trading(rest, 200ULL,
                        ReadRetryConfig{.max_wait_ms = 500U, .initial_delay_ms = 5U, .max_delay_ms = 20U});
    const auto perp = make_inst(1U, "XYZ-PERP", "perp", 1ULL, 100ULL);
    auto res = trading.close_position(make_pos(1U, 10), &perp);
    CHECK(res.has_value());
    CHECK(post_order_calls == 1U);
    CHECK(res->sent.empty());
    CHECK(res->failures.size() == 1U);
    CHECK(res->failures[0].reason.find("IngressFull:hub") != std::string::npos);
  }
}

void test_hedge_mode_trading() {
  const auto perp = make_inst(2U, "XYZ-PERP", "perpetual", 1ULL, 100ULL);
  const std::vector<InstrumentDefinition> insts = {perp};

  PositionView long_leg = make_pos(2U, 5);
  long_leg.position_id = "2:long";
  long_leg.position_side = PositionSide::Long;

  PositionView short_leg = make_pos(2U, -3);
  short_leg.position_id = "2:short";
  short_leg.position_side = PositionSide::Short;

  CHECK(position_key(long_leg) != position_key(short_leg));
  CHECK(position_id_for(2U, PositionSide::Long) == "2:long");
  CHECK(position_id_for(2U, PositionSide::Short) == "2:short");
  CHECK(position_id_for(2U) == "2");

  // 1. plan_close_all handles both hedged legs on the same instrument
  const std::vector<PositionView> both_legs = {long_leg, short_leg};
  auto close_all = plan_close_all(both_legs, insts);
  CHECK(close_all.skipped.empty());
  CHECK(close_all.tickets.size() == 2U);
  CHECK(close_all.tickets[0].instrument == 2U && close_all.tickets[0].side == Side::Sell &&
        close_all.tickets[0].qty == 5ULL && close_all.tickets[0].position_side == PositionSide::Long);
  CHECK(close_all.tickets[1].instrument == 2U && close_all.tickets[1].side == Side::Buy &&
        close_all.tickets[1].qty == 3ULL && close_all.tickets[1].position_side == PositionSide::Short);

  // 2. build_tp_sl_tickets propagates position_side and validates sign mismatch
  auto tp_sl_long = build_tp_sl_tickets(TpSlRequest{
      .instrument = 2U,
      .position_lots = 5,
      .tp_level = Uint128::from_u64(11000ULL),
      .sl_level = Uint128::from_u64(9000ULL),
      .source = TriggerSource::Mark,
      .position_side = PositionSide::Long,
  });
  CHECK(tp_sl_long.has_value() && tp_sl_long->size() == 2U);
  CHECK((*tp_sl_long)[0].position_side == PositionSide::Long && (*tp_sl_long)[0].side == Side::Sell);
  CHECK((*tp_sl_long)[1].position_side == PositionSide::Long && (*tp_sl_long)[1].side == Side::Sell);

  auto bad_sign = build_tp_sl_tickets(TpSlRequest{
      .instrument = 2U,
      .position_lots = -5,
      .tp_level = Uint128::from_u64(9000ULL),
      .position_side = PositionSide::Long,
  });
  CHECK(!bad_sign.has_value() && bad_sign.error().code == ErrorCode::InvalidArgument);

  // 3. RestTrading close_position with both legs: ambiguous without position_side, works with it
  {
    MockRestServer srv([](const CapturedHttpRequest& req) -> HttpReply {
      if (req.method == "GET" && req.path.starts_with("/api/v1/positions")) {
        return HttpReply{
            200U,
            R"({"seq":"1","t":"10","positions":[)"
            R"({"positionId":"2:long","instrument":2,"positionSide":"long","lots":"5","basis":"0","realised":"0","fees":"0","funding":"0"},)"
            R"({"positionId":"2:short","instrument":2,"positionSide":"short","lots":"-3","basis":"0","realised":"0","fees":"0","funding":"0"}]})",
        };
      }
      if (req.method == "GET" && req.path.starts_with("/api/v1/instruments")) {
        return HttpReply{
            200U,
            R"({"defSeq":"1","feedSeq":"1","releaseT":"1","instruments":[)"
            R"({"instrument":2,"symbol":"XYZ-PERP","kind":"perpetual","minQty":"1","maxQty":"100"}]})",
        };
      }
      if (req.method == "POST" && req.path == "/api/v1/orders") {
        return HttpReply{200U, R"({"outcome":"accepted","orderId":"801","status":"filled"})"};
      }
      if (req.method == "POST" && req.path == "/api/v1/triggers") {
        return HttpReply{200U, R"({"outcome":"accepted","triggerId":"901"})"};
      }
      return HttpReply{404U, R"({"reason":"NotFound"})"};
    });

    auto rest = srv.make_client();
    RestTrading trading(rest, 500ULL);
    // Ambiguous when both legs open and no position_side specified
    auto ambig = trading.close_position(2U);
    CHECK(!ambig.has_value() && ambig.error().code == ErrorCode::InvalidArgument);

    // Close short leg explicitly
    auto closed_short = trading.close_position(2U, false, PositionSide::Short);
    CHECK(closed_short.has_value() && closed_short->sent.size() == 1U);
    CHECK(closed_short->sent[0].side == Side::Buy && closed_short->sent[0].qty == 3ULL &&
          closed_short->sent[0].position_side == PositionSide::Short);
    CHECK(srv.requests.back().body["positionSide"] == "short");

    // Place TP/SL for short leg
    auto placed_tp = trading.place_tp_sl(TpSlRequest{
        .instrument = 2U,
        .position_lots = -3,
        .tp_level = Uint128::from_u64(9000ULL),
        .position_side = PositionSide::Short,
    });
    CHECK(placed_tp.has_value() && placed_tp->placed.size() == 1U &&
          placed_tp->placed[0].position_side == PositionSide::Short);
    CHECK(srv.requests.back().body["positionSide"] == "short");
  }
}

}  // namespace

int main() {
  test_pure_planners();
  test_rest_close_and_cancel();
  test_rest_read_retry();
  test_rest_triggers();
  test_ws_trading();
  test_hedge_mode_trading();
  return 0;
}
