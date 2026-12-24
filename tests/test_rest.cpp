// SPDX-License-Identifier: MIT

#include "mock_stream.hpp"
#include "xynthex/rest.hpp"

#include "test_assert.hpp"
#include <memory>
#include <string>

using namespace xynthex;
using xynthex::test::MockStream;

int main() {
  // 1. Public /auth/config (Content-Length)
  {
    std::string captured_req;
    auto client = RestClient::with_stream_factory(
        "xynthex.quantstratum.com", 443, "",
        [&]() -> Result<std::unique_ptr<ByteStream>> {
          auto s = std::make_unique<MockStream>();
          const std::string body =
              R"({"apiOrigin":"","fixEndpoint":"xynthex.quantstratum.com:9878","googleEnabled":true,"guestEnabled":true,"sbeMdEndpoint":"xynthex.quantstratum.com:9880","sbeOeEndpoint":"xynthex.quantstratum.com:9879"})";
          s->push_rx_str("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                         std::to_string(body.size()) + "\r\n\r\n" + body);
          return s;
        });

    auto cfg = client.auth_config();
    CHECK(cfg.has_value());
    CHECK(cfg->fix_endpoint == "xynthex.quantstratum.com:9878");
    CHECK(cfg->sbe_oe_endpoint == "xynthex.quantstratum.com:9879");
    CHECK(cfg->sbe_md_endpoint == "xynthex.quantstratum.com:9880");
    CHECK(cfg->google_enabled && cfg->guest_enabled);
  }

  // 2. Authenticated /api/v1/book/1 with Transfer-Encoding: chunked + Bearer header check
  {
    std::string sent_http;
    auto client = RestClient::with_stream_factory(
        "xynthex.quantstratum.com", 443, "tok_abc.sig_xyz",
        [&]() -> Result<std::unique_ptr<ByteStream>> {
          class CapturingStream final : public ByteStream {
           public:
            CapturingStream(std::string& sink, std::string resp) : sink_(sink) {
              inner_.push_rx_str(resp);
            }
            Result<void> read_exact(std::span<uint8_t> b) override { return inner_.read_exact(b); }
            Result<size_t> read_some(std::span<uint8_t> b) override { return inner_.read_some(b); }
            Result<void> write_all(std::span<const uint8_t> b) override {
              sink_.append(reinterpret_cast<const char*>(b.data()), b.size());
              return inner_.write_all(b);
            }
            void close() noexcept override { inner_.close(); }

           private:
            std::string& sink_;
            MockStream inner_;
          };

          const std::string c1 = R"({"book":{"instrument":1,"instSeq":"42","bids":[)";
          const std::string c2 =
              R"({"price":"10050","qty":"10"}],"asks":[["10055","5"]]},"feedSeq":"99","releaseT":"1000"})";
          char h1[16];
          char h2[16];
          std::snprintf(h1, sizeof(h1), "%zx\r\n", c1.size());
          std::snprintf(h2, sizeof(h2), "%zx\r\n", c2.size());
          const std::string resp =
              "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n" + std::string(h1) + c1 +
              "\r\n" + std::string(h2) + c2 + "\r\n0\r\n\r\n";
          return std::make_unique<CapturingStream>(sent_http, resp);
        });

    auto book = client.book(1U);
    CHECK(book.has_value());
    CHECK(sent_http.find("GET /api/v1/book/1 HTTP/1.1\r\n") == 0U);
    CHECK(sent_http.find("Authorization: Bearer tok_abc.sig_xyz\r\n") != std::string::npos);
    CHECK(book->instrument == 1U);
    CHECK(book->inst_seq == 42ULL);
    CHECK(book->feed_seq == 99ULL);
    CHECK(book->bids.size() == 1U && book->bids[0].price == Uint128::from_u64(10050ULL) &&
           book->bids[0].qty == 10ULL);
    CHECK(book->asks.size() == 1U && book->asks[0].price == Uint128::from_u64(10055ULL) &&
           book->asks[0].qty == 5ULL);
  }

  // 3. Error response parsing (401 + {"reason": "NotAuthorized"})
  {
    auto client = RestClient::with_stream_factory(
        "xynthex.quantstratum.com", 443, "bad_token",
        []() -> Result<std::unique_ptr<ByteStream>> {
          auto s = std::make_unique<MockStream>();
          const std::string body = R"({"reason":"NotAuthorized:expired"})";
          s->push_rx_str("HTTP/1.1 401 Unauthorized\r\nContent-Length: " +
                         std::to_string(body.size()) + "\r\n\r\n" + body);
          return s;
        });

    auto run = client.run();
    CHECK(!run.has_value());
    CHECK(run.error().code == ErrorCode::HttpError);
    CHECK(run.error().detail_code.has_value() && *run.error().detail_code == 401U);
    CHECK(run.error().message == "NotAuthorized:expired");
  }

  // 4. Candles query encoding
  {
    CHECK(url_encode("XYZ/USDC") == "XYZ%2FUSDC");
    std::string sent_req;
    auto client = RestClient::with_stream_factory(
        "xynthex.quantstratum.com", 443, "tok",
        [&]() -> Result<std::unique_ptr<ByteStream>> {
          class SpyStream final : public ByteStream {
           public:
            explicit SpyStream(std::string& sink) : sink_(sink) {
              inner_.push_rx_str("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\n{}");
            }
            Result<void> read_exact(std::span<uint8_t> b) override { return inner_.read_exact(b); }
            Result<size_t> read_some(std::span<uint8_t> b) override { return inner_.read_some(b); }
            Result<void> write_all(std::span<const uint8_t> b) override {
              sink_.append(reinterpret_cast<const char*>(b.data()), b.size());
              return {};
            }
            void close() noexcept override {}

           private:
            std::string& sink_;
            MockStream inner_;
          };
          return std::make_unique<SpyStream>(sent_req);
        });

    CandleQuery q;
    q.tf = "1m";
    q.from = 100ULL;
    q.limit = 50U;
    auto res = client.candles("XYZ/USDC", q);
    CHECK(res.has_value());
    CHECK(sent_req.find("GET /api/v1/candles/XYZ%2FUSDC?tf=1m&from=100&limit=50 HTTP/1.1") == 0U);
  }

  // 5. /api/v1/book/{id} with unified levels array (live wire format)
  {
    auto client = RestClient::with_stream_factory(
        "xynthex.quantstratum.com", 443, "tok",
        []() -> Result<std::unique_ptr<ByteStream>> {
          auto s = std::make_unique<MockStream>();
          const std::string body =
              R"({"book":{"feedSeq":"907244","instSeq":"3686","instrument":0,"lastPart":true,"levels":[{"price":"100569","qty":"493","side":"bid"},{"price":"100571","qty":"120","side":"ask"}]},"feedSeq":"907244","releaseT":"1000"})";
          s->push_rx_str("HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(body.size()) +
                         "\r\n\r\n" + body);
          return s;
        });

    auto book = client.book(0U);
    CHECK(book.has_value());
    CHECK(book->instrument == 0U);
    CHECK(book->inst_seq == 3686ULL);
    CHECK(book->bids.size() == 1U && book->bids[0].price == Uint128::from_u64(100569ULL) &&
          book->bids[0].qty == 493ULL);
    CHECK(book->asks.size() == 1U && book->asks[0].price == Uint128::from_u64(100571ULL) &&
          book->asks[0].qty == 120ULL);
  }

  // 6. v1.1.4 REST Order Entry, Triggers, Fills & Session (GET/POST/PUT/DELETE + HTTP 200/202)
  {
    std::string last_req;
    std::string next_status = "200 OK";
    std::string next_body = "{}";

    auto make_client = [&]() {
      return RestClient::with_stream_factory(
          "xynthex.quantstratum.com", 443, "tok_v114",
          [&]() -> Result<std::unique_ptr<ByteStream>> {
            class SpyStream final : public ByteStream {
             public:
              SpyStream(std::string& sink, const std::string& status, const std::string& body)
                  : sink_(sink) {
                sink_.clear();
                inner_.push_rx_str("HTTP/1.1 " + status + "\r\nContent-Length: " +
                                   std::to_string(body.size()) + "\r\n\r\n" + body);
              }
              Result<void> read_exact(std::span<uint8_t> b) override { return inner_.read_exact(b); }
              Result<size_t> read_some(std::span<uint8_t> b) override { return inner_.read_some(b); }
              Result<void> write_all(std::span<const uint8_t> b) override {
                sink_.append(reinterpret_cast<const char*>(b.data()), b.size());
                return {};
              }
              void close() noexcept override {}

             private:
              std::string& sink_;
              MockStream inner_;
            };
            return std::make_unique<SpyStream>(last_req, next_status, next_body);
          });
    };

    auto client = make_client();

    // GET /api/v1/orders
    next_status = "200 OK";
    next_body =
        R"({"orders":[{"orderId":"101","clOrdId":"1001","session":7,"instrument":1,"side":"buy","price":"10000","leaves":"5","cumQty":"0","status":"new"}]})";
    auto ords = client.orders();
    CHECK(ords.has_value() && ords->orders.size() == 1U);
    CHECK(last_req.find("GET /api/v1/orders HTTP/1.1\r\n") == 0U);
    CHECK(ords->orders[0].order_id == 101ULL && ords->orders[0].side == Side::Buy &&
          ords->orders[0].price == Uint128::from_u64(10000ULL));

    // POST /api/v1/orders (HTTP 202 Accepted)
    next_status = "202 Accepted";
    next_body = R"({"outcome":"pending","clOrdId":"1002","reports":[]})";
    auto placed = client.place_order({
        .cl_ord_id = 1002ULL,
        .instrument = 1U,
        .side = Side::Sell,
        .qty = 3ULL,
        .ord_type = OrdType::Limit,
        .price = Uint128::from_u64(10050ULL),
        .tif = TimeInForce::Gtc,
        .post_only = true,
        .reduce_only = true,
    });
    CHECK(placed.has_value() && placed->outcome == "pending" && placed->cl_ord_id == 1002ULL);
    CHECK(last_req.find("POST /api/v1/orders HTTP/1.1\r\n") == 0U);
    CHECK(last_req.find("Content-Type: application/json\r\n") != std::string::npos);
    CHECK(last_req.find("Content-Length: ") != std::string::npos);
    {
      const auto body_pos = last_req.find("\r\n\r\n");
      CHECK(body_pos != std::string::npos);
      const auto j = nlohmann::json::parse(last_req.substr(body_pos + 4U));
      CHECK(j["clOrdId"] == "1002" && j["instrument"] == 1 && j["side"] == "sell" &&
            j["qty"] == "3" && j["ordType"] == "limit" && j["price"] == "10050" &&
            j["tif"] == "gtc" && j["postOnly"] == true && j["reduceOnly"] == true);
    }

    // DELETE /api/v1/orders?instrument=1&side=buy&triggers=true
    next_status = "200 OK";
    next_body = R"({"outcome":"accepted","orders":4,"triggersCancelled":2,"reports":[]})";
    auto mc = client.mass_cancel_orders(1U, Side::Buy, true);
    CHECK(mc.has_value() && mc->outcome == "accepted" && mc->orders == 4U &&
          mc->triggers_cancelled == 2U);
    CHECK(last_req.find("DELETE /api/v1/orders?instrument=1&side=buy&triggers=true HTTP/1.1\r\n") ==
          0U);

    // GET /api/v1/orders/{orderId}
    next_body = R"({"order":null,"reports":[{"type":"orderDone"}]})";
    auto ov = client.order_by_id(101ULL);
    CHECK(ov.has_value() && !ov->order.has_value() && ov->reports.size() == 1U);
    CHECK(last_req.find("GET /api/v1/orders/101 HTTP/1.1\r\n") == 0U);

    // PUT /api/v1/orders/{orderId}
    next_body = R"({"outcome":"accepted","orderId":"101","status":"new","leaves":"8","reports":[]})";
    auto rep = client.replace_order_by_id(101ULL, {Uint128::from_u64(10020ULL), 8ULL});
    CHECK(rep.has_value() && rep->order_id == 101ULL && rep->leaves == 8ULL);
    CHECK(last_req.find("PUT /api/v1/orders/101 HTTP/1.1\r\n") == 0U);

    // DELETE /api/v1/orders/{orderId}
    next_body = R"({"outcome":"accepted","orderId":"101","status":"cancelled","reports":[]})";
    auto cxl = client.cancel_order_by_id(101ULL);
    CHECK(cxl.has_value() && cxl->status == "cancelled");
    CHECK(last_req.find("DELETE /api/v1/orders/101 HTTP/1.1\r\n") == 0U);

    // GET / PUT / DELETE /api/v1/client-orders/{clOrdId}
    next_body = R"({"order":null,"reports":[]})";
    CHECK(client.order_by_client_id(1001ULL).has_value());
    CHECK(last_req.find("GET /api/v1/client-orders/1001 HTTP/1.1\r\n") == 0U);

    next_body = R"({"outcome":"accepted","clOrdId":"1001","reports":[]})";
    CHECK(client.replace_order_by_client_id(1001ULL, {Uint128::from_u64(10030ULL), 9ULL})
              .has_value());
    CHECK(last_req.find("PUT /api/v1/client-orders/1001 HTTP/1.1\r\n") == 0U);

    CHECK(client.cancel_order_by_client_id(1001ULL).has_value());
    CHECK(last_req.find("DELETE /api/v1/client-orders/1001 HTTP/1.1\r\n") == 0U);

    // POST /api/v1/triggers and DELETE /api/v1/triggers/{clOrdId}
    next_body = R"({"outcome":"accepted","triggerId":"7001","clOrdId":"2001","reports":[]})";
    auto trg = client.place_trigger({
        .cl_ord_id = 2001ULL,
        .instrument = 1U,
        .side = Side::Sell,
        .qty = 2ULL,
        .source = TriggerSource::Mark,
        .op = TriggerOp::AtOrBelow,
        .level = Uint128::from_u64(9500ULL),
        .ord_type = OrdType::Limit,
        .price = Uint128::from_u64(9490ULL),
        .tif = TimeInForce::Gtc,
        .reduce_only = true,
        .oco = 555ULL,
    });
    CHECK(trg.has_value() && trg->trigger_id == 7001ULL);
    CHECK(last_req.find("POST /api/v1/triggers HTTP/1.1\r\n") == 0U);
    {
      const auto body_pos = last_req.find("\r\n\r\n");
      const auto j = nlohmann::json::parse(last_req.substr(body_pos + 4U));
      CHECK(j["source"] == "mark" && j["op"] == "atOrBelow" && j["level"] == "9500" &&
            j["reduceOnly"] == true && j["oco"] == "555");
    }

    CHECK(client.cancel_trigger(2001ULL).has_value());
    CHECK(last_req.find("DELETE /api/v1/triggers/2001 HTTP/1.1\r\n") == 0U);

    // GET /api/v1/fills
    next_body = R"({"fills":[{"tradeId":"1"}],"through":"10","latest":"12","oldest":"1"})";
    auto fl = client.fills(5ULL, 25U);
    CHECK(fl.has_value() && fl->fills.size() == 1U && fl->through == 10ULL && fl->latest == 12ULL &&
          fl->oldest == 1ULL);
    CHECK(last_req.find("GET /api/v1/fills?from=5&limit=25 HTTP/1.1\r\n") == 0U);

    // GET /api/v1/session and DELETE /api/v1/session
    next_body = R"({"session":7,"cod":"on"})";
    auto sess = client.session();
    CHECK(sess.has_value() && sess->session == 7U && sess->cod == "on");
    CHECK(last_req.find("GET /api/v1/session HTTP/1.1\r\n") == 0U);

    next_body = R"({"session":7,"cod":"on","closed":true})";
    auto closed = client.close_session();
    CHECK(closed.has_value() && closed->closed == true);
    CHECK(last_req.find("DELETE /api/v1/session HTTP/1.1\r\n") == 0U);

    // 7. v1.2.1 endpoints: account, positions, position, fills(..., adl), Error param/detail, User-Agent
    CHECK(last_req.find("User-Agent: xynthex-cpp/0.6.0\r\n") != std::string::npos);

    // GET /api/v1/fills with adl=true
    next_status = "200 OK";
    next_body = R"({"fills":[{"tradeId":"9","adl":true}],"through":"20","latest":"20","oldest":"5"})";
    auto fl_adl = client.fills(5ULL, 10U, true);
    CHECK(fl_adl.has_value() && fl_adl->fills.size() == 1U && fl_adl->through == 20ULL);
    CHECK(last_req.find("GET /api/v1/fills?from=5&limit=10&adl=true HTTP/1.1\r\n") == 0U);

    // GET /api/v1/account
    next_body =
        R"({"seq":"500","t":"1700000000","positionCount":2,"collateral":{"seq":"500","t":"1700000000","cash":"1000000","xyz":"500","equity":"1050000","collateral":"1040000","im":"120000","mm":"60000"},"liquidation":{"state":"ended","outcome":"recovered","seq":"490","t":"1699999000"},"settled":[{"seq":"480","t":"1699998000","instrument":3,"lots":"-10","price":"99.50","cash":"-99500"}]})";
    auto acc = client.account();
    CHECK(acc.has_value());
    CHECK(last_req.find("GET /api/v1/account HTTP/1.1\r\n") == 0U);
    CHECK(acc->seq == 500ULL && acc->t == 1700000000ULL && acc->position_count == 2ULL);
    CHECK(acc->collateral.has_value());
    CHECK(acc->collateral->cash == Int128::from_i64(1000000LL));
    CHECK(acc->collateral->equity == Int128::from_i64(1050000LL));
    CHECK(acc->collateral->im == Int128::from_i64(120000LL));
    CHECK(acc->collateral->mm == Int128::from_i64(60000LL));
    CHECK(acc->liquidation.has_value());
    CHECK(acc->liquidation->state == "ended" && acc->liquidation->outcome == "recovered" &&
          acc->liquidation->seq == 490ULL);
    CHECK(acc->settled.size() == 1U);
    CHECK(acc->settled[0].instrument == 3U && acc->settled[0].lots == -10LL &&
          acc->settled[0].price == "99.50" && acc->settled[0].cash == Int128::from_i64(-99500LL));

    // GET /api/v1/account with null collateral & liquidation
    next_body = R"({"seq":"501","t":"1700000001","positionCount":0,"collateral":null,"liquidation":null,"settled":[]})";
    auto acc_empty = client.account();
    CHECK(acc_empty.has_value() && acc_empty->position_count == 0ULL &&
          !acc_empty->collateral.has_value() && !acc_empty->liquidation.has_value() &&
          acc_empty->settled.empty());

    // GET /api/v1/positions with all query params + greeks + missing + next cursor
    next_body =
        R"({"seq":"510","t":"1700000010","positions":[{"positionId":"pos:1:acc","instrument":1,"lots":"15","basis":"150000","realised":"2500","fees":"-120","funding":"-30","entryPrice":"100.00","mark":"102.50","upnl":"3750","im":"20000","mm":"10000","greeks":{"forward":"102.55","iv":"0.65","unit":{"delta":"0.52","gamma":"0.01","vega":"12.3","theta":"-4.5"},"position":{"delta":"7.80","gamma":"0.15","vega":"184.5","theta":"-67.5"}}}],"next":"cur_2","missing":["pos:missing"],"greeks":[{"underlying":"XYZ","delta":"7.80","gamma":"0.15","vega":"184.5","theta":"-67.5"}]})";
    PositionsQuery pq;
    pq.instrument = 1U;
    pq.underlying = "XYZ";
    pq.kind = "option";
    pq.position_ids = {"pos:1:acc", "pos:missing"};
    pq.ids = "a,b";
    pq.limit = 50U;
    pq.cursor = "cur_1";
    pq.include_greeks = true;
    auto pos_list = client.positions(pq);
    CHECK(pos_list.has_value());
    CHECK(last_req.find(
              "GET /api/v1/positions?instrument=1&underlying=XYZ&kind=option"
              "&positionId=pos%3A1%3Aacc&positionId=pos%3Amissing&ids=a%2Cb"
              "&limit=50&cursor=cur_1&includeGreeks=true HTTP/1.1\r\n") == 0U);
    CHECK(pos_list->seq == 510ULL && pos_list->t == 1700000010ULL);
    CHECK(pos_list->next == "cur_2");
    CHECK(pos_list->missing.size() == 1U && pos_list->missing[0] == "pos:missing");
    CHECK(pos_list->greeks.size() == 1U && pos_list->greeks[0].underlying == "XYZ" &&
          pos_list->greeks[0].delta == "7.80");
    CHECK(pos_list->positions.size() == 1U);
    const auto& pv = pos_list->positions[0];
    CHECK(pv.position_id == "pos:1:acc" && pv.instrument == 1U && pv.lots == 15LL);
    CHECK(pv.basis == Int128::from_i64(150000LL) && pv.realised == Int128::from_i64(2500LL));
    CHECK(pv.fees == Int128::from_i64(-120LL) && pv.funding == Int128::from_i64(-30LL));
    CHECK(pv.entry_price == "100.00" && pv.mark == "102.50");
    CHECK(pv.upnl == Int128::from_i64(3750LL) && pv.im == Int128::from_i64(20000LL) &&
          pv.mm == Int128::from_i64(10000LL));
    CHECK(pv.greeks.has_value());
    CHECK(pv.greeks->forward == "102.55" && pv.greeks->iv == "0.65");
    CHECK(pv.greeks->unit.delta == "0.52" && pv.greeks->position.theta == "-67.5");

    // GET /api/v1/positions/{positionId}?includeGreeks=false
    next_body =
        R"({"seq":"511","t":"1700000011","position":{"positionId":"pos:1:acc","instrument":1,"lots":"-5","basis":"-50000","realised":"0","fees":"0","funding":"0"}})";
    auto single = client.position("pos:1:acc", false);
    CHECK(single.has_value());
    CHECK(last_req.find("GET /api/v1/positions/pos%3A1%3Aacc?includeGreeks=false HTTP/1.1\r\n") ==
          0U);
    CHECK(single->seq == 511ULL && single->position.position_id == "pos:1:acc" &&
          single->position.lots == -5LL && !single->position.greeks.has_value());

    // ErrorBody with param & detail (404 UnknownPosition)
    next_status = "404 Not Found";
    next_body =
        R"({"reason":"UnknownPosition","param":"positionId","detail":"position pos:404 not found"})";
    auto missing_pos = client.position("pos:404");
    CHECK(!missing_pos.has_value());
    CHECK(missing_pos.error().code == ErrorCode::HttpError);
    CHECK(missing_pos.error().detail_code == 404U);
    CHECK(missing_pos.error().message == "UnknownPosition");
    CHECK(missing_pos.error().param == "positionId");
    CHECK(missing_pos.error().detail == "position pos:404 not found");

    // 8. v1.2.12 endpoints & schema additions
    // GET /api/v1/runs with before & limit
    next_status = "200 OK";
    next_body =
        R"({"runs":[{"runId":"run-2026-02","status":"running","startWall":"1700002000","endWall":null,"startT":"100","endT":null},{"runId":"run-2026-01","status":"ended","startWall":"1700001000","endWall":"1700001999","startT":"0","endT":"999"}],"next":"1700001000"})";
    auto runs_ans = client.runs(1700003000ULL, 50U);
    CHECK(runs_ans.has_value());
    CHECK(last_req.find("GET /api/v1/runs?before=1700003000&limit=50 HTTP/1.1\r\n") == 0U);
    CHECK(runs_ans->next == 1700001000ULL);
    CHECK(runs_ans->runs.size() == 2U);
    CHECK(runs_ans->runs[0].run_id == "run-2026-02" && runs_ans->runs[0].status == "running" &&
          runs_ans->runs[0].start_wall == 1700002000ULL && !runs_ans->runs[0].end_wall.has_value() &&
          runs_ans->runs[0].start_t == 100ULL && !runs_ans->runs[0].end_t.has_value());
    CHECK(runs_ans->runs[1].run_id == "run-2026-01" && runs_ans->runs[1].status == "ended" &&
          runs_ans->runs[1].end_wall == 1700001999ULL && runs_ans->runs[1].end_t == 999ULL);

    // GET /api/v1/runs without query params and null next
    next_body = R"({"runs":[],"next":null})";
    auto runs_empty = client.runs();
    CHECK(runs_empty.has_value() && runs_empty->runs.empty() && !runs_empty->next.has_value());
    CHECK(last_req.find("GET /api/v1/runs HTTP/1.1\r\n") == 0U);

    // POST /api/v1/orders with symbol (omitting instrument)
    next_status = "200 OK";
    next_body = R"({"outcome":"accepted","orderId":"501","clOrdId":"3001","status":"new","reports":[]})";
    auto placed_sym = client.place_order({
        .cl_ord_id = 3001ULL,
        .symbol = std::string("XYZ-PERP"),
        .side = Side::Buy,
        .qty = 4ULL,
        .ord_type = OrdType::Limit,
        .price = Uint128::from_u64(10100ULL),
        .tif = TimeInForce::Gtc,
    });
    CHECK(placed_sym.has_value() && placed_sym->order_id == 501ULL);
    {
      const auto body_pos = last_req.find("\r\n\r\n");
      CHECK(body_pos != std::string::npos);
      const auto j = nlohmann::json::parse(last_req.substr(body_pos + 4U));
      CHECK(!j.contains("instrument"));
      CHECK(j["symbol"] == "XYZ-PERP");
      CHECK(j["clOrdId"] == "3001" && j["side"] == "buy" && j["qty"] == "4");
    }

    // GET /api/v1/instruments with runId
    next_body =
        R"({"runId":"run-2026-02","defSeq":"12","instruments":[{"instrument":1,"symbol":"XYZ-PERP","kind":"perp","underlying":"XYZ","quote":"USDC","settlement":"USDC","contractSize":"1","tick":"0.01","lot":"1","minQty":"1","maxQty":"1000","feeSchedule":0,"expiry":"0","listingTime":"0","strike":"0","putCall":"","status":"active"}],"feedSeq":"100","releaseT":"200"})";
    auto insts = client.instruments("active");
    CHECK(insts.has_value());
    CHECK(insts->run_id == "run-2026-02");
    CHECK(insts->def_seq == 12ULL && insts->instruments.size() == 1U);

    // GET /api/v1/fills with runId query param and runId in response
    next_body =
        R"({"runId":"run-2026-01","fills":[{"tradeId":"42"}],"through":"50","latest":"50","oldest":"1"})";
    auto fl_run = client.fills(1ULL, 20U, false, "run-2026-01");
    CHECK(fl_run.has_value());
    CHECK(last_req.find("GET /api/v1/fills?from=1&limit=20&adl=false&runId=run-2026-01 HTTP/1.1\r\n") ==
          0U);
    CHECK(fl_run->run_id == "run-2026-01");
    CHECK(fl_run->fills.size() == 1U && fl_run->through == 50ULL);

    // GET /api/v1/fills with unknown runId -> 404 UnknownRun
    next_status = "404 Not Found";
    next_body = R"({"reason":"UnknownRun","param":"runId","detail":"run not found"})";
    auto fl_missing = client.fills(std::nullopt, std::nullopt, std::nullopt, "run-missing");
    CHECK(!fl_missing.has_value());
    CHECK(fl_missing.error().code == ErrorCode::HttpError);
    CHECK(fl_missing.error().detail_code == 404U);
    CHECK(fl_missing.error().message == "UnknownRun");
    CHECK(fl_missing.error().param == "runId");

    // GET /api/v1/account with previousRun and settled[].atRunStart
    next_status = "200 OK";
    next_body =
        R"({"seq":"600","t":"1700002500","positionCount":1,"collateral":null,"liquidation":null,"settled":[{"seq":"590","t":"1700002000","instrument":2,"lots":"5","price":"101.25","cash":"50625","atRunStart":"XYZ-PERP"}],"previousRun":{"runId":"run-2026-01","realised":"150000","fees":"-4200","funding":"1250"}})";
    auto acc_prev = client.account();
    CHECK(acc_prev.has_value());
    CHECK(acc_prev->settled.size() == 1U);
    CHECK(acc_prev->settled[0].at_run_start == "XYZ-PERP");
    CHECK(acc_prev->previous_run.has_value());
    CHECK(acc_prev->previous_run->run_id == "run-2026-01");
    CHECK(acc_prev->previous_run->realised == Int128::from_i64(150000LL));
    CHECK(acc_prev->previous_run->fees == Int128::from_i64(-4200LL));
    CHECK(acc_prev->previous_run->funding == Int128::from_i64(1250LL));

    // 9. v1.2.37: CollateralTotals::closed (ClosedTotals)
    next_status = "200 OK";
    next_body =
        R"({"seq":"610","t":"1700002600","positionCount":0,"collateral":{"seq":"610","t":"1700002600","cash":"1025000","xyz":"0","equity":"1025000","collateral":"1025000","im":"0","mm":"0","closed":{"realised":"32500","fees":"-1800","funding":"-450"}},"liquidation":null,"settled":[]})";
    auto acc_closed = client.account();
    CHECK(acc_closed.has_value());
    CHECK(acc_closed->collateral.has_value());
    CHECK(acc_closed->collateral->closed.has_value());
    CHECK(acc_closed->collateral->closed->realised == Int128::from_i64(32500LL));
    CHECK(acc_closed->collateral->closed->fees == Int128::from_i64(-1800LL));
    CHECK(acc_closed->collateral->closed->funding == Int128::from_i64(-450LL));
    CHECK(!acc->collateral->closed.has_value());
  }

  return 0;
}
