// SPDX-License-Identifier: MIT

#include "mock_stream.hpp"
#include "xynthex/rest.hpp"
#include "xynthex/tls.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <openssl/evp.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#include "test_assert.hpp"
#include <array>
#include <cerrno>
#include <memory>
#include <string>
#include <thread>
#include <vector>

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
          char h1[32];
          char h2[32];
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
    CHECK(last_req.find("User-Agent: xynthex-cpp/0.11.3\r\n") != std::string::npos);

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

    // 9b. Issue #24: 422 BookRefused preserves reports[0].text and reports[0].subCode
    next_status = "422 Unprocessable Entity";
    next_body =
        R"({"outcome":"rejected","reason":"BookRefused","reports":[{"type":"orderRejected","reason":"BookRefused","subCode":13,"text":"InsufficientLiquidity"}]})";
    auto refused_liq = client.place_order({
        .cl_ord_id = 4001ULL,
        .instrument = 1U,
        .side = Side::Buy,
        .qty = 10ULL,
        .ord_type = OrdType::Limit,
        .price = Uint128::from_u64(10000ULL),
        .tif = TimeInForce::Fok,
    });
    CHECK(!refused_liq.has_value());
    CHECK(refused_liq.error().code == ErrorCode::HttpError);
    CHECK(refused_liq.error().detail_code == 422U);
    CHECK(refused_liq.error().text == "InsufficientLiquidity");
    CHECK(refused_liq.error().sub_code == 13U);
    CHECK(refused_liq.error().message == "BookRefused (InsufficientLiquidity)");
    CHECK(refused_liq.error().message.find("InsufficientLiquidity") != std::string::npos);

    next_status = "422 Unprocessable Entity";
    next_body =
        R"({"outcome":"rejected","reason":"BookRefused","reports":[{"type":"orderRejected","reason":"BookRefused","subCode":4,"text":"SelfTradePrevention"}]})";
    auto refused_stp = client.place_order({
        .cl_ord_id = 4002ULL,
        .instrument = 1U,
        .side = Side::Sell,
        .qty = 5ULL,
        .ord_type = OrdType::Limit,
        .price = Uint128::from_u64(10000ULL),
        .tif = TimeInForce::Gtc,
    });
    CHECK(!refused_stp.has_value());
    CHECK(refused_stp.error().code == ErrorCode::HttpError);
    CHECK(refused_stp.error().detail_code == 422U);
    CHECK(refused_stp.error().text == "SelfTradePrevention");
    CHECK(refused_stp.error().sub_code == 4U);
    CHECK(refused_stp.error().message == "BookRefused (SelfTradePrevention)");
    CHECK(refused_stp.error().message.find("SelfTradePrevention") != std::string::npos);

    // Error body without reports keeps text/sub_code as nullopt and message unchanged
    next_status = "422 Unprocessable Entity";
    next_body = R"({"outcome":"rejected","reason":"InsufficientCollateral"})";
    auto refused_plain = client.place_order({
        .cl_ord_id = 4003ULL,
        .instrument = 1U,
        .side = Side::Buy,
        .qty = 100ULL,
        .ord_type = OrdType::Limit,
        .price = Uint128::from_u64(10000ULL),
        .tif = TimeInForce::Gtc,
    });
    CHECK(!refused_plain.has_value());
    CHECK(refused_plain.error().code == ErrorCode::HttpError);
    CHECK(refused_plain.error().detail_code == 422U);
    CHECK(!refused_plain.error().text.has_value());
    CHECK(!refused_plain.error().sub_code.has_value());
    CHECK(refused_plain.error().message == "InsufficientCollateral");
  }

  // 10. Issue #11: TlsStream and RestClient handle peer close without SIGPIPE and fail both
  //     subsequent writes with ConnectionClosed.
  {
    EVP_PKEY* pkey = EVP_EC_gen("P-256");
    CHECK(pkey != nullptr);
    X509* cert = X509_new();
    CHECK(cert != nullptr);
    CHECK(X509_set_version(cert, 2L) == 1);
    CHECK(ASN1_INTEGER_set(X509_get_serialNumber(cert), 1L) == 1);
    CHECK(X509_gmtime_adj(X509_getm_notBefore(cert), 0L) != nullptr);
    CHECK(X509_gmtime_adj(X509_getm_notAfter(cert), 3600L) != nullptr);
    CHECK(X509_set_pubkey(cert, pkey) == 1);
    X509_NAME* name = X509_get_subject_name(cert);
    CHECK(X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                                     reinterpret_cast<const unsigned char*>("127.0.0.1"), -1, -1,
                                     0) == 1);
    CHECK(X509_set_issuer_name(cert, name) == 1);
    CHECK(X509_sign(cert, pkey, EVP_sha256()) > 0);

    SSL_CTX* srv_ctx = SSL_CTX_new(TLS_server_method());
    CHECK(srv_ctx != nullptr);
    CHECK(SSL_CTX_use_certificate(srv_ctx, cert) == 1);
    CHECK(SSL_CTX_use_PrivateKey(srv_ctx, pkey) == 1);

    const int listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    CHECK(listen_fd >= 0);
    const int reuse = 1;
    (void)::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    CHECK(::bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    CHECK(::listen(listen_fd, 4) == 0);
    socklen_t addr_len = sizeof(addr);
    CHECK(::getsockname(listen_fd, reinterpret_cast<sockaddr*>(&addr), &addr_len) == 0);
    const uint16_t port = ntohs(addr.sin_port);

    std::thread server([&]() {
      // Accept 4 connections:
      // 1) TlsStream read-close then two writes
      // 2) TlsStream blind writes after abrupt peer close (exercises SO_NOSIGPIPE / MSG_NOSIGNAL)
      // 3 & 4) Two RestClient requests against peer-closed TLS sockets
      for (int i = 0; i < 4; ++i) {
        const int cfd = ::accept(listen_fd, nullptr, nullptr);
        if (cfd < 0) return;
        SSL* ssl = SSL_new(srv_ctx);
        SSL_set_fd(ssl, cfd);
        if (SSL_accept(ssl) == 1 && i != 1) {
          (void)SSL_shutdown(ssl);
        }
        SSL_free(ssl);
        (void)::close(cfd);
      }
    });

    TlsConfig cfg;
    cfg.verify_peer = false;
    cfg.timeout_ms = 500U;

    // 10a. TlsStream: peer closes, read observes EOF, then two writes both fail with ConnectionClosed.
    {
      auto tls = TlsStream::connect("127.0.0.1", port, cfg);
      CHECK(tls.has_value());
      std::array<uint8_t, 16> rx_buf{};
      auto r = (*tls)->read_some(rx_buf);
      CHECK((r.has_value() && *r == 0U) ||
            (!r.has_value() && r.error().code == ErrorCode::ConnectionClosed));
      CHECK(!(*tls)->is_open());

      const std::array<uint8_t, 4> payload = {'p', 'i', 'n', 'g'};
      auto w1 = (*tls)->write_all(payload);
      CHECK(!w1.has_value() && w1.error().code == ErrorCode::ConnectionClosed);
      auto w2 = (*tls)->write_all(payload);
      CHECK(!w2.has_value() && w2.error().code == ErrorCode::ConnectionClosed);
      (*tls)->close();
    }

    // 10b. TlsStream: peer closes abruptly without client reading; repeated writes must NOT kill
    //      the process with SIGPIPE and must eventually fail with ConnectionClosed.
    {
      auto tls = TlsStream::connect("127.0.0.1", port, cfg);
      CHECK(tls.has_value());
      const std::array<uint8_t, 64> payload{};
      bool saw_closed = false;
      for (int attempt = 0; attempt < 32; ++attempt) {
        auto w = (*tls)->write_all(payload);
        if (!w.has_value()) {
          CHECK(w.error().code == ErrorCode::ConnectionClosed);
          saw_closed = true;
          break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      CHECK(saw_closed);
      // One more write after closed_ is set must immediately fail without writing.
      auto w_after = (*tls)->write_all(payload);
      CHECK(!w_after.has_value() && w_after.error().code == ErrorCode::ConnectionClosed);
      (*tls)->close();
    }

    // 10c. RestClient: two calls against peer-closed TLS server return ConnectionClosed without SIGPIPE.
    {
      auto rest = RestClient::with_stream_factory(
          "127.0.0.1", port, "", [&]() -> Result<std::unique_ptr<ByteStream>> {
            auto s = TlsStream::connect("127.0.0.1", port, cfg);
            if (!s) {
              return std::unexpected(s.error());
            }
            return std::unique_ptr<ByteStream>(std::move(*s));
          });
      auto r1 = rest.auth_config();
      CHECK(!r1.has_value() && r1.error().code == ErrorCode::ConnectionClosed);
      auto r2 = rest.auth_config();
      CHECK(!r2.has_value() && r2.error().code == ErrorCode::ConnectionClosed);
    }

    server.join();
    (void)::close(listen_fd);
    SSL_CTX_free(srv_ctx);
    X509_free(cert);
    EVP_PKEY_free(pkey);
  }

  // 11. Issue #28: Hedge mode REST endpoints, 409 reasons, and positionSide propagation
  {
    std::string next_resp;
    std::string last_req;
    auto client = RestClient::with_stream_factory(
        "xynthex.test", 443, "tok_hedge",
        [&]() -> Result<std::unique_ptr<ByteStream>> {
          class CaptureStream final : public ByteStream {
           public:
            CaptureStream(std::string& dst, const std::string& resp) : dst_(dst) {
              inner_.push_rx_str(resp);
            }
            Result<void> read_exact(std::span<uint8_t> b) override { return inner_.read_exact(b); }
            Result<size_t> read_some(std::span<uint8_t> b) override { return inner_.read_some(b); }
            Result<void> write_all(std::span<const uint8_t> b) override {
              dst_.assign(reinterpret_cast<const char*>(b.data()), b.size());
              return inner_.write_all(b);
            }
            void close() noexcept override { inner_.close(); }
           private:
            std::string& dst_;
            MockStream inner_;
          };
          return std::make_unique<CaptureStream>(last_req, next_resp);
        });

    // 11a. GET /api/v1/account/position-mode
    next_resp =
        "HTTP/1.1 200 OK\r\nContent-Length: 17\r\n\r\n"
        R"({"mode":"oneWay"})";
    auto pm = client.position_mode();
    CHECK(pm.has_value() && pm->mode == PositionMode::OneWay);
    CHECK(last_req.starts_with("GET /api/v1/account/position-mode HTTP/1.1\r\n"));

    // 11b. PUT /api/v1/account/position-mode -> hedge
    next_resp =
        "HTTP/1.1 200 OK\r\nContent-Length: 16\r\n\r\n"
        R"({"mode":"hedge"})";
    auto set_pm = client.set_position_mode(PositionMode::Hedge);
    CHECK(set_pm.has_value() && set_pm->mode == PositionMode::Hedge);
    CHECK(last_req.starts_with("PUT /api/v1/account/position-mode HTTP/1.1\r\n"));
    CHECK(last_req.find(R"("mode":"hedge")") != std::string::npos);

    // 11c. PUT /api/v1/account/position-mode -> 409 reject reasons
    const std::array<std::pair<const char*, PositionModeRejectReason>, 4> reject_cases = {{
        {R"({"reason":"OpenPosition"})", PositionModeRejectReason::OpenPosition},
        {R"({"reason":"LiveOrder"})", PositionModeRejectReason::LiveOrder},
        {R"({"reason":"OpenTrigger"})", PositionModeRejectReason::OpenTrigger},
        {R"({"reason":"UnknownAccount"})", PositionModeRejectReason::UnknownAccount},
    }};
    for (const auto& [body, expected_reason] : reject_cases) {
      const std::string body_str(body);
      next_resp = "HTTP/1.1 409 Conflict\r\nContent-Length: " + std::to_string(body_str.size()) +
                  "\r\n\r\n" + body_str;
      auto rej = client.set_position_mode(PositionMode::OneWay);
      CHECK(!rej.has_value());
      CHECK(rej.error().code == ErrorCode::HttpError && rej.error().detail_code == 409U);
      CHECK(position_mode_reject_reason(rej.error()) == expected_reason);
    }

    // 11d. GET /api/v1/account includes positionMode and SettledRow.positionSide
    const std::string acct_body =
        R"({"seq":"99","t":"1000","positionMode":"hedge","positionCount":"2",)"
        R"("settled":[{"seq":"98","t":"900","instrument":3,"positionSide":"short",)"
        R"("lots":"-2","price":"100.50","cash":"500000"}]})";
    next_resp = "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(acct_body.size()) +
                "\r\n\r\n" + acct_body;
    auto acct = client.account();
    CHECK(acct.has_value());
    CHECK(acct->position_mode == PositionMode::Hedge);
    CHECK(acct->settled.size() == 1U && acct->settled[0].position_side == PositionSide::Short);

    // 11e. POST /api/v1/orders with positionSide & OrderAnswer.position_side from reports
    const std::string ord_body =
        R"({"outcome":"accepted","orderId":"555","clOrdId":"101","status":"open","cumQty":"0",)"
        R"("leaves":"2","reports":[{"type":"orderAccepted","positionSide":"long"}]})";
    next_resp = "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(ord_body.size()) +
                "\r\n\r\n" + ord_body;
    NewOrderBody nb{};
    nb.cl_ord_id = 101ULL;
    nb.instrument = 2U;
    nb.side = Side::Buy;
    nb.qty = 2ULL;
    nb.ord_type = OrdType::Limit;
    nb.price = Uint128::from_u64(10000ULL);
    nb.tif = TimeInForce::Gtc;
    nb.position_side = PositionSide::Long;
    auto placed = client.place_order(nb);
    CHECK(placed.has_value() && placed->position_side == PositionSide::Long);
    CHECK(last_req.find(R"("positionSide":"long")") != std::string::npos);

    // 11f. POST /api/v1/triggers with positionSide
    const std::string trig_body =
        R"({"outcome":"accepted","triggerId":"88","clOrdId":"102",)"
        R"("reports":[{"type":"triggerAccepted","positionSide":"short"}]})";
    next_resp = "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(trig_body.size()) +
                "\r\n\r\n" + trig_body;
    PlaceTriggerBody tb{};
    tb.cl_ord_id = 102ULL;
    tb.instrument = 2U;
    tb.side = Side::Buy;
    tb.qty = 2ULL;
    tb.source = TriggerSource::Mark;
    tb.op = TriggerOp::AtOrAbove;
    tb.level = Uint128::from_u64(10500ULL);
    tb.ord_type = OrdType::Market;
    tb.reduce_only = true;
    tb.position_side = PositionSide::Short;
    auto pt = client.place_trigger(tb);
    CHECK(pt.has_value() && pt->position_side == PositionSide::Short);
    CHECK(last_req.find(R"("positionSide":"short")") != std::string::npos);

    // 11g. GET /api/v1/positions & GET /api/v1/orders with positionSide
    const std::string pos_body =
        R"({"seq":"100","t":"2000","positions":[)"
        R"({"positionId":"2:long","instrument":2,"positionSide":"long","lots":"3",)"
        R"("basis":"300","realised":"0","fees":"0","funding":"0"},)"
        R"({"positionId":"2:short","instrument":2,"positionSide":"short","lots":"-2",)"
        R"("basis":"-200","realised":"0","fees":"0","funding":"0"}]})";
    next_resp = "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(pos_body.size()) +
                "\r\n\r\n" + pos_body;
    auto pos = client.positions();
    CHECK(pos.has_value() && pos->positions.size() == 2U);
    CHECK(pos->positions[0].position_id == "2:long" &&
          pos->positions[0].position_side == PositionSide::Long);
    CHECK(pos->positions[1].position_id == "2:short" &&
          pos->positions[1].position_side == PositionSide::Short);

    const std::string orders_body =
        R"({"orders":[{"orderId":"555","clOrdId":"101","session":1,"instrument":2,)"
        R"("side":"buy","positionSide":"long","price":"10000","leaves":"2","cumQty":"0",)"
        R"("status":"open"}]})";
    next_resp = "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(orders_body.size()) +
                "\r\n\r\n" + orders_body;
    auto ords = client.orders();
    CHECK(ords.has_value() && ords->orders.size() == 1U &&
          ords->orders[0].position_side == PositionSide::Long);

    // 12. Issue #32 (v1.2.80): GET /api/v1/marks (default & includeGreeks=true) and status.arbitrage
    // 12a. GET /api/v1/marks without includeGreeks omits query string
    const std::string marks_plain_body =
        R"({"marks":[{"instrument":1,"instSeq":"10","value":"1500.123400","openInterest":null,"status":"Active"}],"feedSeq":"50","releaseT":"10000"})";
    next_resp = "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(marks_plain_body.size()) +
                "\r\n\r\n" + marks_plain_body;
    auto marks_plain = client.marks();
    CHECK(marks_plain.has_value());
    CHECK(last_req.starts_with("GET /api/v1/marks HTTP/1.1\r\n"));
    CHECK(marks_plain->feed_seq == 50ULL && marks_plain->release_t == 10000ULL);
    CHECK(marks_plain->marks.size() == 1U);
    CHECK(marks_plain->marks[0].instrument == 1U && marks_plain->marks[0].inst_seq == 10ULL &&
          marks_plain->marks[0].value == "1500.123400" &&
          !marks_plain->marks[0].open_interest.has_value() &&
          marks_plain->marks[0].status == "Active" &&
          !marks_plain->marks[0].greeks.has_value());

    // 12b. GET /api/v1/marks?includeGreeks=true decodes option Greeks, intrinsic Greeks, and linear
    const std::string marks_greeks_body =
        R"({"marks":[)"
        R"({"instrument":42,"instSeq":"10","value":"15.96","openInterest":"7","status":"Active",)"
        R"("greeks":{"forward":"100","iv":"0.80000000001","delta":"0.579259709439","gamma":"0.009776067349","vega":"0.195521346988","theta":"-0.085707987721"}},)"
        R"({"instrument":43,"instSeq":"11","value":"0","openInterest":"3","status":"Active",)"
        R"("greeks":{"forward":"100","delta":"0","gamma":"0","vega":"0","theta":"0"}},)"
        R"({"instrument":2,"instSeq":"12","value":"100.50","openInterest":"25","status":"Active"})"
        R"(],"feedSeq":"51","releaseT":"20000"})";
    next_resp = "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(marks_greeks_body.size()) +
                "\r\n\r\n" + marks_greeks_body;
    auto marks_g = client.marks(true);
    CHECK(marks_g.has_value());
    CHECK(last_req.starts_with("GET /api/v1/marks?includeGreeks=true HTTP/1.1\r\n"));
    CHECK(marks_g->feed_seq == 51ULL && marks_g->release_t == 20000ULL);
    CHECK(marks_g->marks.size() == 3U);
    CHECK(marks_g->marks[0].instrument == 42U && marks_g->marks[0].open_interest == 7ULL &&
          marks_g->marks[0].greeks.has_value());
    CHECK(marks_g->marks[0].greeks->forward == "100" &&
          marks_g->marks[0].greeks->iv == "0.80000000001" &&
          marks_g->marks[0].greeks->delta == "0.579259709439" &&
          marks_g->marks[0].greeks->gamma == "0.009776067349" &&
          marks_g->marks[0].greeks->vega == "0.195521346988" &&
          marks_g->marks[0].greeks->theta == "-0.085707987721");
    CHECK(marks_g->marks[1].instrument == 43U && marks_g->marks[1].greeks.has_value() &&
          marks_g->marks[1].greeks->forward == "100" &&
          !marks_g->marks[1].greeks->iv.has_value() &&
          marks_g->marks[1].greeks->delta == "0");
    CHECK(marks_g->marks[2].instrument == 2U && !marks_g->marks[2].greeks.has_value());

    // 12c. GET /api/v1/status with and without arbitrage
    const std::string status_arb_body =
        R"({"runId":"r-80","phase":"live","sealed":false,"arbitrage":{"started":"14","executed":"11"}})";
    next_resp = "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(status_arb_body.size()) +
                "\r\n\r\n" + status_arb_body;
    auto st_arb = client.status();
    CHECK(st_arb.has_value());
    CHECK(st_arb->run_id == "r-80" && st_arb->phase == "live" && !st_arb->sealed);
    CHECK(st_arb->arbitrage.has_value());
    CHECK(st_arb->arbitrage->started == "14" && st_arb->arbitrage->executed == "11");

    const std::string status_no_arb_body = R"({"runId":"r-80","phase":"live","sealed":true})";
    next_resp = "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(status_no_arb_body.size()) +
                "\r\n\r\n" + status_no_arb_body;
    auto st_no_arb = client.status();
    CHECK(st_no_arb.has_value() && st_no_arb->sealed && !st_no_arb->arbitrage.has_value());

    // 13. Issue #34 (v1.2.83): Iceberg displayQty on REST orders + GET /api/v1/book/{id}?orders=true
    // 13a. POST /api/v1/orders with display_qty emits "displayQty" and decodes it from reports
    const std::string ice_order_ans =
        R"({"outcome":"accepted","orderId":"5001","clOrdId":"13","status":"new","cumQty":"0","leaves":"10",)"
        R"("reports":[{"type":"orderAccepted","orderId":"5001","clOrdId":"13","displayQty":"2"}]})";
    next_resp = "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(ice_order_ans.size()) +
                "\r\n\r\n" + ice_order_ans;
    NewOrderBody ice_req{};
    ice_req.cl_ord_id = 13ULL;
    ice_req.instrument = 42U;
    ice_req.side = Side::Buy;
    ice_req.qty = 10ULL;
    ice_req.ord_type = OrdType::Limit;
    ice_req.price = Uint128::from_u64(3001ULL);
    ice_req.tif = TimeInForce::Gtc;
    ice_req.display_qty = 2ULL;
    auto ice_placed = client.place_order(ice_req);
    CHECK(ice_placed.has_value());
    CHECK(last_req.find(R"("displayQty":"2")") != std::string::npos);
    CHECK(ice_placed->display_qty == 2ULL);

    // Plain order omits displayQty
    NewOrderBody plain_req = ice_req;
    plain_req.display_qty = std::nullopt;
    const std::string plain_order_ans =
        R"({"outcome":"accepted","orderId":"5002","clOrdId":"13","status":"new","cumQty":"0","leaves":"10","reports":[]})";
    next_resp = "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(plain_order_ans.size()) +
                "\r\n\r\n" + plain_order_ans;
    auto plain_placed = client.place_order(plain_req);
    CHECK(plain_placed.has_value());
    CHECK(last_req.find("displayQty") == std::string::npos);
    CHECK(!plain_placed->display_qty.has_value());

    // 13b. GET /api/v1/orders and GET /api/v1/orders/{id} decode displayQty on OpenOrder / OrderView
    const std::string ice_orders_body =
        R"({"orders":[{"orderId":"5001","clOrdId":"13","session":2,"instrument":42,)"
        R"("side":"buy","displayQty":"2","price":"3001","leaves":"6","cumQty":"4","status":"partiallyFilled"}]})";
    next_resp = "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(ice_orders_body.size()) +
                "\r\n\r\n" + ice_orders_body;
    auto ice_ords = client.orders();
    CHECK(ice_ords.has_value() && ice_ords->orders.size() == 1U);
    CHECK(ice_ords->orders[0].display_qty == 2ULL);

    const std::string ice_view_body =
        R"({"order":{"orderId":"5001","clOrdId":"13","session":2,"instrument":42,)"
        R"("side":"buy","displayQty":"2","price":"3001","leaves":"6","cumQty":"4","status":"partiallyFilled"},)"
        R"("reports":[{"type":"orderAccepted","orderId":"5001","displayQty":"2"}]})";
    next_resp = "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(ice_view_body.size()) +
                "\r\n\r\n" + ice_view_body;
    auto ice_view = client.order_by_id(5001ULL);
    CHECK(ice_view.has_value() && ice_view->order.has_value());
    CHECK(ice_view->order->display_qty == 2ULL && ice_view->display_qty == 2ULL);

    // 13c. GET /api/v1/book/{id} (default omits ?orders=true) vs book(id, true) (?orders=true)
    const std::string book_l2_body =
        R"({"book":{"type":"bookSnapshot","feedSeq":"5","releaseT":"100","instrument":42,"instSeq":"7","part":0,"lastPart":true,)"
        R"("levels":[{"side":"bid","price":"3001","qty":"5"}]},"feedSeq":"5","releaseT":"100"})";
    next_resp = "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(book_l2_body.size()) +
                "\r\n\r\n" + book_l2_body;
    auto bk_l2 = client.book(42U);
    CHECK(bk_l2.has_value());
    CHECK(last_req.starts_with("GET /api/v1/book/42 HTTP/1.1\r\n"));
    CHECK(bk_l2->bids.size() == 1U && bk_l2->bids[0].orders.empty());

    const std::string book_l3_body =
        R"({"book":{"type":"bookSnapshot","feedSeq":"6","releaseT":"200","instrument":42,"instSeq":"8","part":0,"lastPart":true,)"
        R"("levels":[)"
        R"({"side":"bid","price":"3001","qty":"5","orders":[{"orderId":"101","qty":"3"},{"orderId":"102","qty":"2"}]},)"
        R"({"side":"ask","price":"3002","qty":"4","orders":[{"orderId":"201","qty":"4"}]})"
        R"(]},"feedSeq":"6","releaseT":"200"})";
    next_resp = "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(book_l3_body.size()) +
                "\r\n\r\n" + book_l3_body;
    auto bk_l3 = client.book(42U, true);
    CHECK(bk_l3.has_value());
    CHECK(last_req.starts_with("GET /api/v1/book/42?orders=true HTTP/1.1\r\n"));
    CHECK(bk_l3->bids.size() == 1U && bk_l3->bids[0].orders.size() == 2U);
    CHECK((bk_l3->bids[0].orders[0] == LevelOrder{101ULL, 3ULL}));
    CHECK((bk_l3->bids[0].orders[1] == LevelOrder{102ULL, 2ULL}));
    CHECK(bk_l3->asks.size() == 1U && bk_l3->asks[0].orders.size() == 1U);
    CHECK((bk_l3->asks[0].orders[0] == LevelOrder{201ULL, 4ULL}));
  }

  // 14. Issue #36: REST 429 preserves whole-second Retry-After over loopback HTTP server
  {
    class LoopbackTcpStream final : public ByteStream {
     public:
      explicit LoopbackTcpStream(int fd) : fd_(fd) {}
      ~LoopbackTcpStream() override { close(); }

      Result<void> read_exact(std::span<uint8_t> buf) override {
        size_t off = 0;
        while (off < buf.size()) {
          auto n = read_some(buf.subspan(off));
          if (!n) {
            return std::unexpected(n.error());
          }
          if (*n == 0U) {
            return std::unexpected(
                Error::make(ErrorCode::ConnectionClosed, "eof on loopback tcp stream"));
          }
          off += *n;
        }
        return {};
      }

      Result<size_t> read_some(std::span<uint8_t> buf) override {
        if (fd_ < 0) {
          return std::unexpected(Error::make(ErrorCode::ConnectionClosed, "socket closed"));
        }
        for (;;) {
          const ssize_t n = ::recv(fd_, buf.data(), buf.size(), 0);
          if (n < 0) {
            if (errno == EINTR) {
              continue;
            }
            return std::unexpected(Error::make(ErrorCode::IoError, "recv failed"));
          }
          return static_cast<size_t>(n);
        }
      }

      Result<void> write_all(std::span<const uint8_t> buf) override {
        if (fd_ < 0) {
          return std::unexpected(Error::make(ErrorCode::ConnectionClosed, "socket closed"));
        }
        size_t off = 0;
        while (off < buf.size()) {
          const ssize_t n = ::send(fd_, buf.data() + off, buf.size() - off, 0);
          if (n < 0) {
            if (errno == EINTR) {
              continue;
            }
            return std::unexpected(Error::make(ErrorCode::IoError, "send failed"));
          }
          off += static_cast<size_t>(n);
        }
        return {};
      }

      void close() noexcept override {
        if (fd_ >= 0) {
          (void)::close(fd_);
          fd_ = -1;
        }
      }

     private:
      int fd_{-1};
    };

    auto make_http_resp = [](uint16_t status, std::string_view status_text, std::string_view body,
                             std::string_view extra_headers = {}) {
      std::string out = "HTTP/1.1 " + std::to_string(status) + " " + std::string(status_text) +
                        "\r\nContent-Type: application/json\r\nContent-Length: " +
                        std::to_string(body.size()) + "\r\n";
      out.append(extra_headers);
      out.append("\r\n");
      out.append(body);
      return out;
    };

    const std::vector<std::string> responses = {
        // 14a: 429 with Retry-After: 7 on read route
        make_http_resp(429, "Too Many Requests", R"({"reason":"RateLimited"})",
                       "Retry-After: 7\r\n"),
        // 14b: 429 with Retry-After: 7 on order write route (place_order)
        make_http_resp(429, "Too Many Requests", R"({"reason":"RateLimited"})",
                       "Retry-After: 7\r\n"),
        // 14c: 429 without Retry-After
        make_http_resp(429, "Too Many Requests", R"({"reason":"RateLimited"})"),
        // 14d: 429 with HTTP-date Retry-After
        make_http_resp(429, "Too Many Requests", R"({"reason":"RateLimited"})",
                       "Retry-After: Wed, 21 Oct 2015 07:28:00 GMT\r\n"),
        // 14e: 429 with float Retry-After
        make_http_resp(429, "Too Many Requests", R"({"reason":"RateLimited"})",
                       "Retry-After: 1.5\r\n"),
        // 14f: 429 with negative Retry-After
        make_http_resp(429, "Too Many Requests", R"({"reason":"RateLimited"})",
                       "Retry-After: -3\r\n"),
        // 14g: 429 with non-numeric Retry-After
        make_http_resp(429, "Too Many Requests", R"({"reason":"RateLimited"})",
                       "Retry-After: soon\r\n"),
        // 14h: 503 with Retry-After: 7 -> ignored because status != 429
        make_http_resp(503, "Service Unavailable", R"({"reason":"IngressFull:hub"})",
                       "Retry-After: 7\r\n"),
        // 14i: 400 Bad Request -> no retry_after
        make_http_resp(400, "Bad Request", R"({"reason":"InvalidParam"})",
                       "Retry-After: 7\r\n"),
    };

    const int listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    CHECK(listen_fd >= 0);
    const int reuse = 1;
    (void)::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    CHECK(::bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    CHECK(::listen(listen_fd, 16) == 0);
    socklen_t addr_len = sizeof(addr);
    CHECK(::getsockname(listen_fd, reinterpret_cast<sockaddr*>(&addr), &addr_len) == 0);
    const uint16_t port = ntohs(addr.sin_port);

    std::thread server([&]() {
      for (const auto& resp : responses) {
        const int cfd = ::accept(listen_fd, nullptr, nullptr);
        if (cfd < 0) {
          return;
        }
        std::string req;
        std::array<char, 1024> buf{};
        size_t header_end = std::string::npos;
        size_t expected_body = 0U;
        while (header_end == std::string::npos) {
          const ssize_t n = ::recv(cfd, buf.data(), buf.size(), 0);
          if (n <= 0) {
            break;
          }
          req.append(buf.data(), static_cast<size_t>(n));
          header_end = req.find("\r\n\r\n");
        }
        if (header_end != std::string::npos) {
          const std::string_view hdrs(req.data(), header_end);
          const size_t cl_pos = hdrs.find("Content-Length:");
          if (cl_pos != std::string_view::npos) {
            size_t val_start = cl_pos + 15U;
            while (val_start < hdrs.size() && hdrs[val_start] == ' ') {
              ++val_start;
            }
            const size_t line_end = hdrs.find("\r\n", val_start);
            const std::string_view cl_sv = (line_end == std::string_view::npos)
                                               ? hdrs.substr(val_start)
                                               : hdrs.substr(val_start, line_end - val_start);
            if (auto cl = parse_u64(cl_sv)) {
              expected_body = static_cast<size_t>(*cl);
            }
          }
          while (req.size() < header_end + 4U + expected_body) {
            const ssize_t n = ::recv(cfd, buf.data(), buf.size(), 0);
            if (n <= 0) {
              break;
            }
            req.append(buf.data(), static_cast<size_t>(n));
          }
        }
        size_t sent = 0U;
        while (sent < resp.size()) {
          const ssize_t n = ::send(cfd, resp.data() + sent, resp.size() - sent, 0);
          if (n <= 0) {
            break;
          }
          sent += static_cast<size_t>(n);
        }
        (void)::shutdown(cfd, SHUT_WR);
        (void)::close(cfd);
      }
    });

    auto client = RestClient::with_stream_factory(
        "127.0.0.1", port, "tok_retry_after",
        [port]() -> Result<std::unique_ptr<ByteStream>> {
          const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
          if (fd < 0) {
            return std::unexpected(Error::make(ErrorCode::IoError, "socket failed"));
          }
          sockaddr_in dst{};
          dst.sin_family = AF_INET;
          dst.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
          dst.sin_port = htons(port);
          if (::connect(fd, reinterpret_cast<sockaddr*>(&dst), sizeof(dst)) != 0) {
            (void)::close(fd);
            return std::unexpected(Error::make(ErrorCode::IoError, "connect failed"));
          }
          return std::make_unique<LoopbackTcpStream>(fd);
        });

    // 14a: 429 with Retry-After: 7 on a read request
    {
      auto res = client.orders();
      CHECK(!res.has_value());
      CHECK(res.error().code == ErrorCode::HttpError);
      CHECK(res.error().detail_code == 429U);
      CHECK(res.error().retry_after == 7ULL);
    }

    // 14b: 429 with Retry-After: 7 on an order write request (place_order)
    {
      NewOrderBody nb{};
      nb.cl_ord_id = 9001ULL;
      nb.instrument = 1U;
      nb.side = Side::Buy;
      nb.qty = 1ULL;
      nb.ord_type = OrdType::Limit;
      nb.price = Uint128::from_u64(10000ULL);
      nb.tif = TimeInForce::Gtc;
      auto res = client.place_order(nb);
      CHECK(!res.has_value());
      CHECK(res.error().code == ErrorCode::HttpError);
      CHECK(res.error().detail_code == 429U);
      CHECK(res.error().retry_after == 7ULL);
    }

    // 14c: 429 without Retry-After
    {
      auto res = client.run();
      CHECK(!res.has_value());
      CHECK(res.error().code == ErrorCode::HttpError);
      CHECK(res.error().detail_code == 429U);
      CHECK(!res.error().retry_after.has_value());
    }

    // 14d-14g: 429 with non-integer Retry-After (HTTP-date, float, negative, non-numeric)
    for (int i = 0; i < 4; ++i) {
      auto res = client.run();
      CHECK(!res.has_value());
      CHECK(res.error().code == ErrorCode::HttpError);
      CHECK(res.error().detail_code == 429U);
      CHECK(!res.error().retry_after.has_value());
    }

    // 14h: 503 with Retry-After: 7 -> retry_after must remain nullopt
    {
      auto res = client.run();
      CHECK(!res.has_value());
      CHECK(res.error().code == ErrorCode::HttpError);
      CHECK(res.error().detail_code == 503U);
      CHECK(!res.error().retry_after.has_value());
    }

    // 14i: 400 with Retry-After: 7 -> retry_after must remain nullopt
    {
      auto res = client.run();
      CHECK(!res.has_value());
      CHECK(res.error().code == ErrorCode::HttpError);
      CHECK(res.error().detail_code == 400U);
      CHECK(!res.error().retry_after.has_value());
    }

    server.join();
    (void)::close(listen_fd);
  }

  // 15. Issue #38: REST 502 without reason preserves JSON "error" or plain-text body
  {
    class LoopbackTcpStream final : public ByteStream {
     public:
      explicit LoopbackTcpStream(int fd) : fd_(fd) {}
      ~LoopbackTcpStream() override { close(); }

      Result<void> read_exact(std::span<uint8_t> buf) override {
        size_t off = 0;
        while (off < buf.size()) {
          auto n = read_some(buf.subspan(off));
          if (!n) {
            return std::unexpected(n.error());
          }
          if (*n == 0U) {
            return std::unexpected(
                Error::make(ErrorCode::ConnectionClosed, "eof on loopback tcp stream"));
          }
          off += *n;
        }
        return {};
      }

      Result<size_t> read_some(std::span<uint8_t> buf) override {
        if (fd_ < 0) {
          return std::unexpected(Error::make(ErrorCode::ConnectionClosed, "socket closed"));
        }
        for (;;) {
          const ssize_t n = ::recv(fd_, buf.data(), buf.size(), 0);
          if (n < 0) {
            if (errno == EINTR) {
              continue;
            }
            return std::unexpected(Error::make(ErrorCode::IoError, "recv failed"));
          }
          return static_cast<size_t>(n);
        }
      }

      Result<void> write_all(std::span<const uint8_t> buf) override {
        if (fd_ < 0) {
          return std::unexpected(Error::make(ErrorCode::ConnectionClosed, "socket closed"));
        }
        size_t off = 0;
        while (off < buf.size()) {
          const ssize_t n = ::send(fd_, buf.data() + off, buf.size() - off, 0);
          if (n < 0) {
            if (errno == EINTR) {
              continue;
            }
            return std::unexpected(Error::make(ErrorCode::IoError, "send failed"));
          }
          off += static_cast<size_t>(n);
        }
        return {};
      }

      void close() noexcept override {
        if (fd_ >= 0) {
          (void)::close(fd_);
          fd_ = -1;
        }
      }

     private:
      int fd_{-1};
    };

    auto make_http_resp = [](uint16_t status, std::string_view status_text,
                             std::string_view content_type, std::string_view body) {
      return "HTTP/1.1 " + std::to_string(status) + " " + std::string(status_text) +
             "\r\nContent-Type: " + std::string(content_type) +
             "\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + std::string(body);
    };

    const std::string long_plain(600U, 'x');
    const std::vector<std::string> responses = {
        // 15a: 502 with JSON {"error":"gateway unavailable"}
        make_http_resp(502, "Bad Gateway", "application/json",
                       R"({"error":"gateway unavailable"})"),
        // 15b: 502 with plain-text body
        make_http_resp(502, "Bad Gateway", "text/plain", "  upstream gateway is restarting\r\n"),
        // 15c: 502 with overly long plain-text body (bounded to 512 chars)
        make_http_resp(502, "Bad Gateway", "text/plain", long_plain),
        // 15d: 401 with reason -> unchanged behavior
        make_http_resp(401, "Unauthorized", "application/json",
                       R"({"reason":"NotAuthorized:expired"})"),
        // 15e: 422 with reason + reports[0].text -> unchanged behavior
        make_http_resp(
            422, "Unprocessable Entity", "application/json",
            R"({"outcome":"rejected","reason":"BookRefused","reports":[{"type":"orderRejected","reason":"BookRefused","subCode":13,"text":"InsufficientLiquidity"}]})"),
    };

    const int listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    CHECK(listen_fd >= 0);
    const int reuse = 1;
    (void)::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    CHECK(::bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    CHECK(::listen(listen_fd, 16) == 0);
    socklen_t addr_len = sizeof(addr);
    CHECK(::getsockname(listen_fd, reinterpret_cast<sockaddr*>(&addr), &addr_len) == 0);
    const uint16_t port = ntohs(addr.sin_port);

    std::thread server([&]() {
      for (const auto& resp : responses) {
        const int cfd = ::accept(listen_fd, nullptr, nullptr);
        if (cfd < 0) {
          return;
        }
        std::string req;
        std::array<char, 1024> buf{};
        while (req.find("\r\n\r\n") == std::string::npos) {
          const ssize_t n = ::recv(cfd, buf.data(), buf.size(), 0);
          if (n <= 0) {
            break;
          }
          req.append(buf.data(), static_cast<size_t>(n));
        }
        size_t sent = 0U;
        while (sent < resp.size()) {
          const ssize_t n = ::send(cfd, resp.data() + sent, resp.size() - sent, 0);
          if (n <= 0) {
            break;
          }
          sent += static_cast<size_t>(n);
        }
        (void)::shutdown(cfd, SHUT_WR);
        (void)::close(cfd);
      }
    });

    auto client = RestClient::with_stream_factory(
        "127.0.0.1", port, "tok_502_body",
        [port]() -> Result<std::unique_ptr<ByteStream>> {
          const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
          if (fd < 0) {
            return std::unexpected(Error::make(ErrorCode::IoError, "socket failed"));
          }
          sockaddr_in dst{};
          dst.sin_family = AF_INET;
          dst.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
          dst.sin_port = htons(port);
          if (::connect(fd, reinterpret_cast<sockaddr*>(&dst), sizeof(dst)) != 0) {
            (void)::close(fd);
            return std::unexpected(Error::make(ErrorCode::IoError, "connect failed"));
          }
          return std::make_unique<LoopbackTcpStream>(fd);
        });

    // 15a: 502 with {"error":"gateway unavailable"}
    {
      auto res = client.run();
      CHECK(!res.has_value());
      CHECK(res.error().code == ErrorCode::HttpError);
      CHECK(res.error().detail_code == 502U);
      CHECK(res.error().message == "http status 502: gateway unavailable");
      CHECK(res.error().message.find("gateway unavailable") != std::string::npos);
      CHECK(res.error().text == "gateway unavailable");
    }

    // 15b: 502 with plain-text body
    {
      auto res = client.run();
      CHECK(!res.has_value());
      CHECK(res.error().code == ErrorCode::HttpError);
      CHECK(res.error().detail_code == 502U);
      CHECK(res.error().message == "http status 502: upstream gateway is restarting");
      CHECK(res.error().message.find("upstream gateway is restarting") != std::string::npos);
      CHECK(res.error().text == "upstream gateway is restarting");
    }

    // 15c: 502 with long plain-text body bounded to 512 chars
    {
      auto res = client.run();
      CHECK(!res.has_value());
      CHECK(res.error().code == ErrorCode::HttpError);
      CHECK(res.error().detail_code == 502U);
      CHECK(res.error().text.has_value() && res.error().text->size() == 512U);
      CHECK(res.error().message == "http status 502: " + std::string(512U, 'x'));
    }

    // 15d: 401 with reason -> unchanged behavior
    {
      auto res = client.run();
      CHECK(!res.has_value());
      CHECK(res.error().code == ErrorCode::HttpError);
      CHECK(res.error().detail_code == 401U);
      CHECK(res.error().message == "NotAuthorized:expired");
      CHECK(!res.error().text.has_value());
    }

    // 15e: 422 with reason + reports[0].text -> unchanged behavior
    {
      auto res = client.run();
      CHECK(!res.has_value());
      CHECK(res.error().code == ErrorCode::HttpError);
      CHECK(res.error().detail_code == 422U);
      CHECK(res.error().message == "BookRefused (InsufficientLiquidity)");
      CHECK(res.error().text == "InsufficientLiquidity");
      CHECK(res.error().sub_code == 13U);
    }

    server.join();
    (void)::close(listen_fd);
  }

  return 0;
}
