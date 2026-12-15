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

  return 0;
}
