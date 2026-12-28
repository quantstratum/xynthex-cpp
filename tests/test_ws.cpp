// SPDX-License-Identifier: MIT

#include "mock_stream.hpp"
#include "xynthex/ws.hpp"

#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include "test_assert.hpp"
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace xynthex;
using xynthex::test::MockStream;

int main() {
  // 1. RFC 6455 section 1.3 Sec-WebSocket-Accept test vector
  {
    const std::string accept = compute_ws_accept_key("dGhlIHNhbXBsZSBub25jZQ==");
    CHECK(accept == "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
  }

  // 2. Masked frame encode + decode round-trip (short + 16-bit extended length)
  {
    const std::string text(300U, 'X');
    const auto encoded = encode_ws_frame(
        WsOpcode::Text,
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(text.data()), text.size()), true,
        {0x37, 0xFA, 0x21, 0x3D});
    MockStream s;
    s.push_rx(encoded);
    auto decoded = read_ws_frame(s);
    CHECK(decoded.has_value());
    CHECK(decoded->fin && decoded->opcode == WsOpcode::Text);
    CHECK(decoded->payload.size() == 300U);
    CHECK(std::string(reinterpret_cast<const char*>(decoded->payload.data()),
                       decoded->payload.size()) == text);
  }

  // 3. WsClient hello, subscribe, newOrder, placeTrigger + automatic Ping->Pong
  {
    auto mock = std::make_unique<MockStream>();
    auto* raw_mock = mock.get();

    // Queue server Ping followed by welcome frame, then orderAccepted.
    const std::string ping_data = "hb";
    raw_mock->push_rx(encode_ws_frame(
        WsOpcode::Ping,
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(ping_data.data()),
                                 ping_data.size()),
        false));

    const std::string welcome_json =
        R"({"type":"welcome","protocol":1,"heartbeatMs":5000,"account":42})";
    raw_mock->push_rx(encode_ws_frame(
        WsOpcode::Text,
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(welcome_json.data()),
                                 welcome_json.size()),
        false));

    const std::string accepted_json =
        R"({"type":"orderAccepted","orderId":"9001","clOrdId":"1001","instrument":1})";
    raw_mock->push_rx(encode_ws_frame(
        WsOpcode::Text,
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(accepted_json.data()),
                                 accepted_json.size()),
        false));

    auto ws = WsClient::from_stream(std::move(mock));

    auto welcome = ws.hello("my_token");
    CHECK(welcome.has_value());
    CHECK(welcome->kind == WsServerFrameKind::Welcome);
    CHECK(welcome->payload["account"] == 42);

    const std::array<uint32_t, 2> insts = {1U, 2U};
    CHECK(ws.subscribe(1U, SubScope::Instruments, insts).has_value());
    CHECK(ws.subscribe(2U, SubScope::Reference).has_value());
    CHECK(ws.open_session(3U, CancelOnDisconnect::On).has_value());
    CHECK(ws.new_order({
                 .req_id = 10ULL,
                 .cl_ord_id = 1001ULL,
                 .instrument = 1U,
                 .side = Side::Buy,
                 .qty = 5ULL,
                 .ord_type = OrdType::Limit,
                 .price = Uint128::from_u64(10000ULL),
                 .tif = TimeInForce::Gtc,
             })
               .has_value());
    CHECK(ws.place_trigger({
                 .req_id = 11ULL,
                 .cl_ord_id = 2001ULL,
                 .instrument = 1U,
                 .side = Side::Sell,
                 .qty = 2ULL,
                 .source = TriggerSource::Mark,
                 .op = TriggerOp::AtOrBelow,
                 .level = Uint128::from_u64(9500ULL),
                 .ord_type = OrdType::Market,
                 .price = Uint128::from_u64(0ULL),
                 .tif = TimeInForce::None,
                 .reduce_only = true,
                 .oco = 0ULL,
             })
               .has_value());

    auto acc = ws.read_server_frame();
    CHECK(acc.has_value());
    CHECK(acc->kind == WsServerFrameKind::OrderAccepted);
    CHECK(acc->payload["orderId"] == "9001");

    // Verify all outbound frames written to raw_mock decode cleanly!
    MockStream verifier;
    verifier.push_rx(raw_mock->tx_bytes());

    // Frame 1: hello
    auto f1 = read_ws_frame(verifier);
    CHECK(f1.has_value() && f1->opcode == WsOpcode::Text);
    auto j1 = nlohmann::json::parse(f1->payload);
    CHECK(j1["type"] == "hello" && j1["protocol"] == 1 && j1["token"] == "my_token");

    // Frame 2: automatic Pong reply to server Ping
    auto f2 = read_ws_frame(verifier);
    CHECK(f2.has_value() && f2->opcode == WsOpcode::Pong);
    CHECK(f2->payload.size() == 2U && f2->payload[0] == 'h' && f2->payload[1] == 'b');

    // Frame 3: subscribe instruments
    auto f3 = read_ws_frame(verifier);
    CHECK(f3.has_value());
    auto j3 = nlohmann::json::parse(f3->payload);
    CHECK(j3["type"] == "subscribe" && j3["scope"] == "instruments" && j3["instruments"].size() == 2U);

    // Frame 4: subscribe reference (must NOT include instruments key)
    auto f4 = read_ws_frame(verifier);
    CHECK(f4.has_value());
    auto j4 = nlohmann::json::parse(f4->payload);
    CHECK(j4["type"] == "subscribe" && j4["scope"] == "reference" && !j4.contains("instruments"));

    // Frame 5: openSession
    auto f5 = read_ws_frame(verifier);
    CHECK(f5.has_value());
    auto j5 = nlohmann::json::parse(f5->payload);
    CHECK(j5["type"] == "openSession" && j5["cod"] == "on");

    // Frame 6: newOrder (U64/U128 serialized as decimal strings; postOnly/reduceOnly omitted when false)
    auto f6 = read_ws_frame(verifier);
    CHECK(f6.has_value());
    auto j6 = nlohmann::json::parse(f6->payload);
    CHECK(j6["type"] == "newOrder" && j6["reqId"] == "10" && j6["clOrdId"] == "1001" &&
           j6["price"] == "10000" && j6["qty"] == "5" && j6["tif"] == "gtc");
    CHECK(!j6.contains("postOnly") && !j6.contains("reduceOnly"));

    // Frame 7: placeTrigger
    auto f7 = read_ws_frame(verifier);
    CHECK(f7.has_value());
    auto j7 = nlohmann::json::parse(f7->payload);
    CHECK(j7["type"] == "placeTrigger" && j7["source"] == "mark" && j7["op"] == "atOrBelow" &&
           j7["reduceOnly"] == true && j7["tif"] == "");
  }

  // 4. v1.1.4: newOrder postOnly/reduceOnly, massCancel, massCancelReport, massCancelRejected
  {
    auto mock = std::make_unique<MockStream>();
    auto* raw_mock = mock.get();

    const std::string mcr_json =
        R"({"type":"massCancelReport","acctSeq":"50","seq":"100","index":0,"t":"1000","session":1,"replayed":false,"reqRef":"99","reqSession":1,"instrument":5,"side":"buy","triggers":true,"orders":3,"triggersCancelled":1})";
    raw_mock->push_rx(encode_ws_frame(
        WsOpcode::Text,
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(mcr_json.data()), mcr_json.size()),
        false));

    const std::string mcrej_json =
        R"({"type":"massCancelRejected","acctSeq":"51","seq":"101","index":0,"t":"1001","session":1,"replayed":false,"reqRef":"100","reqSession":1,"instrument":null,"side":null,"triggers":false,"reason":"SessionNotOpen"})";
    raw_mock->push_rx(encode_ws_frame(
        WsOpcode::Text,
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(mcrej_json.data()),
                                 mcrej_json.size()),
        false));

    auto ws = WsClient::from_stream(std::move(mock));

    CHECK(ws.new_order({
                 .req_id = 20ULL,
                 .cl_ord_id = 3001ULL,
                 .instrument = 5U,
                 .side = Side::Buy,
                 .qty = 2ULL,
                 .ord_type = OrdType::Limit,
                 .price = Uint128::from_u64(10000ULL),
                 .tif = TimeInForce::Gtc,
                 .post_only = true,
                 .reduce_only = true,
             })
              .has_value());
    CHECK(ws.mass_cancel(99ULL, 5U, Side::Buy, true).has_value());
    CHECK(ws.mass_cancel(100ULL).has_value());

    auto r1 = ws.read_server_frame();
    CHECK(r1.has_value() && r1->kind == WsServerFrameKind::MassCancelReport);
    CHECK(r1->payload["orders"] == 3 && r1->payload["triggersCancelled"] == 1);

    auto r2 = ws.read_server_frame();
    CHECK(r2.has_value() && r2->kind == WsServerFrameKind::MassCancelRejected);
    CHECK(r2->payload["reason"] == "SessionNotOpen");

    MockStream verifier;
    verifier.push_rx(raw_mock->tx_bytes());

    auto f1 = read_ws_frame(verifier);
    CHECK(f1.has_value());
    auto j1 = nlohmann::json::parse(f1->payload);
    CHECK(j1["type"] == "newOrder" && j1["postOnly"] == true && j1["reduceOnly"] == true);

    auto f2 = read_ws_frame(verifier);
    CHECK(f2.has_value());
    auto j2 = nlohmann::json::parse(f2->payload);
    CHECK(j2["type"] == "massCancel" && j2["reqId"] == "99" && j2["instrument"] == 5 &&
          j2["side"] == "buy" && j2["triggers"] == true);

    auto f3 = read_ws_frame(verifier);
    CHECK(f3.has_value());
    auto j3 = nlohmann::json::parse(f3->payload);
    CHECK(j3["type"] == "massCancel" && j3["reqId"] == "100" && !j3.contains("instrument") &&
          !j3.contains("side") && !j3.contains("triggers"));
  }

  // 5. v1.2.20: openSession takeover flag (omitted when false, true when set) + sessionClosed takenOver
  {
    auto mock = std::make_unique<MockStream>();
    auto* raw_mock = mock.get();

    const std::string closed_json =
        R"({"type":"sessionClosed","session":7,"closeReason":"takenOver"})";
    raw_mock->push_rx(encode_ws_frame(
        WsOpcode::Text,
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(closed_json.data()),
                                 closed_json.size()),
        false));

    auto ws = WsClient::from_stream(std::move(mock));

    CHECK(ws.open_session(10U, CancelOnDisconnect::On, false).has_value());
    CHECK(ws.open_session(11U, CancelOnDisconnect::Off, true).has_value());

    auto closed = ws.read_server_frame();
    CHECK(closed.has_value());
    CHECK(closed->kind == WsServerFrameKind::SessionClosed);
    CHECK(closed->type == "sessionClosed");
    CHECK(closed->payload["session"] == 7);
    CHECK(closed->payload["closeReason"] == "takenOver");

    MockStream verifier;
    verifier.push_rx(raw_mock->tx_bytes());

    auto f1 = read_ws_frame(verifier);
    CHECK(f1.has_value());
    auto j1 = nlohmann::json::parse(f1->payload);
    CHECK(j1["type"] == "openSession" && j1["id"] == 10 && j1["cod"] == "on" &&
          !j1.contains("takeover"));

    auto f2 = read_ws_frame(verifier);
    CHECK(f2.has_value());
    auto j2 = nlohmann::json::parse(f2->payload);
    CHECK(j2["type"] == "openSession" && j2["id"] == 11 && j2["cod"] == "off" &&
          j2["takeover"] == true);
  }

  // 6. placeTrigger default tif: empty string for market child, "gtc" for limit child
  {
    auto mock = std::make_unique<MockStream>();
    auto* raw_mock = mock.get();
    auto ws = WsClient::from_stream(std::move(mock));

    // Market child with default tif (not explicitly set): must send "" rather than "gtc".
    CHECK(ws.place_trigger({
                 .req_id = 30ULL,
                 .cl_ord_id = 4001ULL,
                 .instrument = 1U,
                 .side = Side::Sell,
                 .qty = 3ULL,
                 .source = TriggerSource::Mark,
                 .op = TriggerOp::AtOrBelow,
                 .level = Uint128::from_u64(9500ULL),
                 .ord_type = OrdType::Market,
             })
              .has_value());

    // Limit child with default tif (not explicitly set): must send "gtc".
    CHECK(ws.place_trigger({
                 .req_id = 31ULL,
                 .cl_ord_id = 4002ULL,
                 .instrument = 1U,
                 .side = Side::Buy,
                 .qty = 4ULL,
                 .source = TriggerSource::Last,
                 .op = TriggerOp::AtOrAbove,
                 .level = Uint128::from_u64(10500ULL),
                 .ord_type = OrdType::Limit,
                 .price = Uint128::from_u64(10550ULL),
             })
              .has_value());

    // Limit child with explicit tif: must preserve caller's choice ("ioc").
    CHECK(ws.place_trigger({
                 .req_id = 32ULL,
                 .cl_ord_id = 4003ULL,
                 .instrument = 1U,
                 .side = Side::Buy,
                 .qty = 4ULL,
                 .source = TriggerSource::Index,
                 .op = TriggerOp::AtOrAbove,
                 .level = Uint128::from_u64(10500ULL),
                 .ord_type = OrdType::Limit,
                 .price = Uint128::from_u64(10550ULL),
                 .tif = TimeInForce::Ioc,
             })
              .has_value());

    MockStream verifier;
    verifier.push_rx(raw_mock->tx_bytes());

    auto f1 = read_ws_frame(verifier);
    CHECK(f1.has_value());
    auto j1 = nlohmann::json::parse(f1->payload);
    CHECK(j1["type"] == "placeTrigger" && j1["ordType"] == "market" && j1["price"] == "0" &&
          j1.contains("tif") && j1["tif"].is_string() && j1["tif"] == "");

    auto f2 = read_ws_frame(verifier);
    CHECK(f2.has_value());
    auto j2 = nlohmann::json::parse(f2->payload);
    CHECK(j2["type"] == "placeTrigger" && j2["ordType"] == "limit" && j2["price"] == "10550" &&
          j2["tif"] == "gtc");

    auto f3 = read_ws_frame(verifier);
    CHECK(f3.has_value());
    auto j3 = nlohmann::json::parse(f3->payload);
    CHECK(j3["type"] == "placeTrigger" && j3["ordType"] == "limit" && j3["price"] == "10550" &&
          j3["tif"] == "ioc");
  }

  // 7. Xynthex 1.2.62: error frame exposes optional reqId and clOrdId
  {
    auto mock = std::make_unique<MockStream>();
    const std::string err_json =
        R"({"type":"error","reason":"InvalidPrice","reqId":"77","clOrdId":"8801"})";
    mock->push_rx(encode_ws_frame(
        WsOpcode::Text,
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(err_json.data()), err_json.size()),
        false));

    auto ws = WsClient::from_stream(std::move(mock));
    auto frame = ws.read_server_frame();
    CHECK(frame.has_value());
    CHECK(frame->kind == WsServerFrameKind::Error);
    CHECK(frame->req_id.has_value() && *frame->req_id == "77");
    CHECK(frame->cl_ord_id.has_value() && *frame->cl_ord_id == "8801");
    CHECK(frame->payload["reason"] == "InvalidPrice");
    CHECK(frame->payload["reqId"] == "77");
    CHECK(frame->payload["clOrdId"] == "8801");
  }

  // 8. Issue #9 & #10: pollable socket WsClient answers Pings in background while idle,
  //    delivers subsequent new_order, propagates ErrorCode::Timeout on quiet reads, and
  //    rejects sends after the server closes the connection.
  {
    class SocketStream final : public ByteStream {
     public:
      SocketStream(int fd, uint32_t timeout_ms) : fd_(fd), timeout_ms_(timeout_ms) {
#ifdef SO_NOSIGPIPE
        const int one = 1;
        (void)::setsockopt(fd_, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
        if (timeout_ms_ > 0U) {
          timeval tv{};
          tv.tv_sec = static_cast<time_t>(timeout_ms_ / 1000U);
          tv.tv_usec = static_cast<suseconds_t>((timeout_ms_ % 1000U) * 1000U);
          (void)::setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
          (void)::setsockopt(fd_, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        }
      }

      ~SocketStream() override { close(); }

      Result<void> read_exact(std::span<uint8_t> buf) override {
        size_t off = 0;
        while (off < buf.size()) {
          auto n = read_some(buf.subspan(off));
          if (!n) return std::unexpected(n.error());
          if (*n == 0U) {
            return std::unexpected(Error::make(ErrorCode::ConnectionClosed, "socket eof"));
          }
          off += *n;
        }
        return {};
      }

      Result<size_t> read_some(std::span<uint8_t> buf) override {
        if (fd_ < 0) {
          return std::unexpected(Error::make(ErrorCode::ConnectionClosed, "socket closed"));
        }
        const ssize_t rc = ::recv(fd_, buf.data(), buf.size(), 0);
        if (rc > 0) return static_cast<size_t>(rc);
        if (rc == 0) return 0U;
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == ETIMEDOUT) {
          return std::unexpected(Error::make(ErrorCode::Timeout, "socket read timed out"));
        }
        return std::unexpected(
            Error::make(ErrorCode::IoError, std::string("recv failed: ") + std::strerror(errno)));
      }

      Result<void> write_all(std::span<const uint8_t> buf) override {
        if (fd_ < 0) {
          return std::unexpected(Error::make(ErrorCode::ConnectionClosed, "socket closed"));
        }
        size_t off = 0;
        while (off < buf.size()) {
#ifdef MSG_NOSIGNAL
          constexpr int send_flags = MSG_NOSIGNAL;
#else
          constexpr int send_flags = 0;
#endif
          const ssize_t rc = ::send(fd_, buf.data() + off, buf.size() - off, send_flags);
          if (rc <= 0) {
            return std::unexpected(Error::make(ErrorCode::ConnectionClosed, "socket send failed"));
          }
          off += static_cast<size_t>(rc);
        }
        return {};
      }

      void close() noexcept override {
        if (fd_ >= 0) {
          (void)::close(fd_);
          fd_ = -1;
        }
      }

      int poll_fd() const noexcept override { return fd_; }
      uint32_t read_timeout_ms() const noexcept override { return timeout_ms_; }

     private:
      int fd_{-1};
      uint32_t timeout_ms_{0};
    };

    // 8a. Server pings 5 times (closes if 3 pongs missed). Client does NOT read while idle,
    //     then sends new_order and receives orderAccepted; also verifies quiet Timeout recovery.
    {
      int fds[2] = {-1, -1};
      CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0);

      std::atomic<int> pongs_received{0};
      std::atomic<bool> order_received{false};
      std::atomic<bool> server_closed_for_timeout{false};

      std::thread server([&, srv_fd = fds[1]]() {
        SocketStream srv(srv_fd, 500U);
        int missed = 0;
        for (int i = 0; i < 5; ++i) {
          const std::string payload = "ping-" + std::to_string(i);
          const auto ping = encode_ws_frame(
              WsOpcode::Ping,
              std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(payload.data()),
                                       payload.size()),
              false);
          if (!srv.write_all(ping)) return;
          auto reply = read_ws_frame(srv);
          if (reply.has_value() && reply->opcode == WsOpcode::Pong &&
              std::string(reinterpret_cast<const char*>(reply->payload.data()),
                          reply->payload.size()) == payload) {
            pongs_received.fetch_add(1, std::memory_order_release);
            missed = 0;
          } else {
            ++missed;
            if (missed >= 3) {
              server_closed_for_timeout.store(true, std::memory_order_release);
              (void)srv.write_all(encode_ws_frame(WsOpcode::Close, {}, false));
              srv.close();
              return;
            }
          }
          std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }

        // Wait for the client's newOrder frame after the idle period.
        auto order_frame = read_ws_frame(srv);
        if (order_frame.has_value() && order_frame->opcode == WsOpcode::Text) {
          auto j = nlohmann::json::parse(order_frame->payload);
          if (j["type"] == "newOrder" && j["clOrdId"] == "5555") {
            order_received.store(true, std::memory_order_release);
            // Pause briefly so the client's first read_server_frame() can observe Timeout.
            std::this_thread::sleep_for(std::chrono::milliseconds(180));
            const std::string acc =
                R"({"type":"orderAccepted","orderId":"7001","clOrdId":"5555","instrument":1})";
            (void)srv.write_all(encode_ws_frame(
                WsOpcode::Text,
                std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(acc.data()), acc.size()),
                false));
          }
        }
        // Keep socket open briefly until client reads, then close.
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        srv.close();
      });

      auto ws = WsClient::from_stream(std::make_unique<SocketStream>(fds[0], 100U));

      // Stay completely idle (no read_server_frame calls) while server sends 5 pings.
      for (int wait = 0; wait < 100 && pongs_received.load(std::memory_order_acquire) < 5; ++wait) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      CHECK(!server_closed_for_timeout.load(std::memory_order_acquire));
      CHECK(pongs_received.load(std::memory_order_acquire) == 5);

      // Send an order after the idle period: must succeed and arrive at the server.
      CHECK(ws.new_order({
                   .req_id = 55ULL,
                   .cl_ord_id = 5555ULL,
                   .instrument = 1U,
                   .side = Side::Buy,
                   .qty = 3ULL,
                   .ord_type = OrdType::Limit,
                   .price = Uint128::from_u64(10000ULL),
                   .tif = TimeInForce::Gtc,
               })
                .has_value());

      // Quiet read_server_frame() returns ErrorCode::Timeout, then a subsequent read returns orderAccepted.
      auto quiet = ws.read_server_frame();
      CHECK(!quiet.has_value() && quiet.error().code == ErrorCode::Timeout);

      Result<WsServerFrame> acc = std::unexpected(Error::make(ErrorCode::Timeout, "waiting"));
      for (int attempt = 0; attempt < 10; ++attempt) {
        acc = ws.read_server_frame();
        if (acc.has_value() || acc.error().code != ErrorCode::Timeout) {
          break;
        }
      }
      CHECK(acc.has_value());
      CHECK(acc->kind == WsServerFrameKind::OrderAccepted);
      CHECK(acc->payload["orderId"] == "7001");
      CHECK(order_received.load(std::memory_order_acquire));

      ws.close();
      server.join();
    }

    // 8b. Server closes the connection while client is idle: next send must return an error.
    {
      int fds[2] = {-1, -1};
      CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0);

      auto ws = WsClient::from_stream(std::make_unique<SocketStream>(fds[0], 100U));

      // Server sends Close frame and closes its end.
      {
        SocketStream srv(fds[1], 500U);
        CHECK(srv.write_all(encode_ws_frame(WsOpcode::Close, {}, false)).has_value());
        srv.close();
      }

      // Give background reader a moment to process the Close frame.
      std::this_thread::sleep_for(std::chrono::milliseconds(60));

      const WsNewOrder closed_order{
          .req_id = 99ULL,
          .cl_ord_id = 9999ULL,
          .instrument = 1U,
          .side = Side::Buy,
          .qty = 1ULL,
          .ord_type = OrdType::Limit,
          .price = Uint128::from_u64(10000ULL),
          .tif = TimeInForce::Gtc,
      };
      auto read_res = ws.read_server_frame();
      CHECK(!read_res.has_value());
      CHECK(read_res.error().code == ErrorCode::ConnectionClosed);

      // Issue #11: sending twice after close must fail both times without SIGPIPE.
      auto send1 = ws.new_order(closed_order);
      CHECK(!send1.has_value());
      CHECK(send1.error().code == ErrorCode::ConnectionClosed);

      auto send2 = ws.new_order(closed_order);
      CHECK(!send2.has_value());
      CHECK(send2.error().code == ErrorCode::ConnectionClosed);

      ws.close();
    }

    // 8c. Issue #11: synchronous (non-pollable MockStream) path marks closed on Close frame and
    //     on EOF, refusing both subsequent sends without writing to the stream.
    {
      auto mock = std::make_unique<MockStream>();
      auto* raw_mock = mock.get();
      mock->push_rx(encode_ws_frame(WsOpcode::Close, {}, false));

      auto ws = WsClient::from_stream(std::move(mock));
      auto rx = ws.read_server_frame();
      CHECK(!rx.has_value() && rx.error().code == ErrorCode::ConnectionClosed);

      const WsNewOrder ord{
          .req_id = 100ULL,
          .cl_ord_id = 10000ULL,
          .instrument = 1U,
          .side = Side::Buy,
          .qty = 1ULL,
          .ord_type = OrdType::Limit,
          .price = Uint128::from_u64(10000ULL),
          .tif = TimeInForce::Gtc,
      };
      auto s1 = ws.new_order(ord);
      CHECK(!s1.has_value() && s1.error().code == ErrorCode::ConnectionClosed);
      auto s2 = ws.new_order(ord);
      CHECK(!s2.has_value() && s2.error().code == ErrorCode::ConnectionClosed);
      CHECK(raw_mock->tx_bytes().empty());
      ws.close();
    }
    {
      auto mock = std::make_unique<MockStream>();
      auto* raw_mock = mock.get();
      auto ws = WsClient::from_stream(std::move(mock));
      auto rx = ws.read_server_frame();
      CHECK(!rx.has_value() && rx.error().code == ErrorCode::ConnectionClosed);

      const WsNewOrder ord{
          .req_id = 101ULL,
          .cl_ord_id = 10001ULL,
          .instrument = 1U,
          .side = Side::Buy,
          .qty = 1ULL,
          .ord_type = OrdType::Limit,
          .price = Uint128::from_u64(10000ULL),
          .tif = TimeInForce::Gtc,
      };
      auto s1 = ws.new_order(ord);
      CHECK(!s1.has_value() && s1.error().code == ErrorCode::ConnectionClosed);
      auto s2 = ws.new_order(ord);
      CHECK(!s2.has_value() && s2.error().code == ErrorCode::ConnectionClosed);
      CHECK(raw_mock->tx_bytes().empty());
      ws.close();
    }

    // 9a. Issue #16: fast server overflows max_queue while client does not read ->
    //     connection closes, next read_server_frame() and new_order() return SlowConsumer.
    {
      int fds[2] = {-1, -1};
      CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0);

      constexpr size_t kMaxQueue = 8U;
      constexpr size_t kSendCount = 24U;
      std::atomic<bool> server_saw_close{false};

      auto ws = WsClient::from_stream(std::make_unique<SocketStream>(fds[0], 500U), kMaxQueue);

      std::thread server([&, srv_fd = fds[1]]() {
        SocketStream srv(srv_fd, 500U);
        for (size_t i = 0U; i < kSendCount; ++i) {
          const std::string msg =
              R"({"type":"heartbeat","seq":")" + std::to_string(i) + R"("})";
          const auto frame = encode_ws_frame(
              WsOpcode::Text,
              std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(msg.data()), msg.size()),
              false);
          if (!srv.write_all(frame)) {
            server_saw_close.store(true, std::memory_order_release);
            break;
          }
        }
        // Wait for the client to close its side of the socket once the queue overflows.
        std::array<uint8_t, 64> drain{};
        for (int attempt = 0; attempt < 20; ++attempt) {
          auto r = srv.read_some(drain);
          if (!r || *r == 0U) {
            server_saw_close.store(true, std::memory_order_release);
            break;
          }
        }
        srv.close();
      });

      server.join();
      CHECK(server_saw_close.load(std::memory_order_acquire));

      auto rx = ws.read_server_frame();
      CHECK(!rx.has_value());
      CHECK(rx.error().code == ErrorCode::SlowConsumer);

      const WsNewOrder ord{
          .req_id = 200ULL,
          .cl_ord_id = 20001ULL,
          .instrument = 1U,
          .side = Side::Buy,
          .qty = 1ULL,
          .ord_type = OrdType::Limit,
          .price = Uint128::from_u64(10000ULL),
          .tif = TimeInForce::Gtc,
      };
      auto s1 = ws.new_order(ord);
      CHECK(!s1.has_value());
      CHECK(s1.error().code == ErrorCode::SlowConsumer);

      auto s2 = ws.new_order(ord);
      CHECK(!s2.has_value());
      CHECK(s2.error().code == ErrorCode::SlowConsumer);

      ws.close();
    }

    // 9b. Issue #16: fast server sends max_queue * 4 messages while client reads continuously ->
    //     all messages arrive and client is never closed for slow consumer.
    {
      int fds[2] = {-1, -1};
      CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0);

      constexpr size_t kMaxQueue = 32U;
      constexpr size_t kTotalFrames = kMaxQueue * 4U;
      std::atomic<bool> order_received{false};

      auto ws = WsClient::from_stream(std::make_unique<SocketStream>(fds[0], 1000U), kMaxQueue);

      std::thread server([&, srv_fd = fds[1]]() {
        SocketStream srv(srv_fd, 1000U);
        for (size_t i = 0U; i < kTotalFrames; ++i) {
          const std::string msg =
              R"({"type":"heartbeat","seq":")" + std::to_string(i) + R"("})";
          const auto frame = encode_ws_frame(
              WsOpcode::Text,
              std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(msg.data()), msg.size()),
              false);
          if (!srv.write_all(frame)) {
            return;
          }
          if ((i % 4U) == 3U) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
          }
        }
        auto ord_frame = read_ws_frame(srv);
        if (ord_frame.has_value() && ord_frame->opcode == WsOpcode::Text) {
          auto j = nlohmann::json::parse(ord_frame->payload);
          if (j["type"] == "newOrder" && j["clOrdId"] == "20002") {
            order_received.store(true, std::memory_order_release);
          }
        }
        srv.close();
      });

      for (size_t i = 0U; i < kTotalFrames; ++i) {
        auto frame = ws.read_server_frame();
        CHECK(frame.has_value());
        CHECK(frame->kind == WsServerFrameKind::Heartbeat);
        CHECK(frame->payload["seq"] == std::to_string(i));
      }

      const WsNewOrder ord{
          .req_id = 201ULL,
          .cl_ord_id = 20002ULL,
          .instrument = 1U,
          .side = Side::Buy,
          .qty = 2ULL,
          .ord_type = OrdType::Limit,
          .price = Uint128::from_u64(10000ULL),
          .tif = TimeInForce::Gtc,
      };
      CHECK(ws.new_order(ord).has_value());

      server.join();
      CHECK(order_received.load(std::memory_order_acquire));
      ws.close();
    }

    // 10. Issue #26: preserve RFC 6455 Close frame code and reason on both
    //     background reader (SocketStream) and direct stream (MockStream) paths.
    {
      auto make_close_payload = [](uint16_t code, std::string_view reason) {
        std::vector<uint8_t> out(2U + reason.size());
        out[0] = static_cast<uint8_t>((code >> 8U) & 0xFFU);
        out[1] = static_cast<uint8_t>(code & 0xFFU);
        if (!reason.empty()) {
          std::memcpy(out.data() + 2U, reason.data(), reason.size());
        }
        return out;
      };

      // 10a. Background reader: Close frame with code 4003 and reason "NotAuthorized:revoked".
      {
        int fds[2] = {-1, -1};
        CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0);

        auto ws = WsClient::from_stream(std::make_unique<SocketStream>(fds[0], 500U));
        CHECK(!ws.close_info().has_value());

        std::thread server([srv_fd = fds[1], &make_close_payload]() {
          SocketStream srv(srv_fd, 500U);
          const auto payload = make_close_payload(4003U, "NotAuthorized:revoked");
          (void)srv.write_all(encode_ws_frame(WsOpcode::Close, payload, false));
          srv.close();
        });

        auto rx = ws.read_server_frame();
        server.join();

        CHECK(!rx.has_value());
        CHECK(rx.error().code == ErrorCode::ConnectionClosed);
        CHECK(rx.error().message.find("4003") != std::string::npos);
        CHECK(rx.error().message.find("NotAuthorized:revoked") != std::string::npos);
        const auto info = ws.close_info();
        CHECK(info.has_value());
        CHECK(info->code == 4003U);
        CHECK(info->reason == "NotAuthorized:revoked");
        ws.close();
      }

      // 10b. Background reader: Close frame with empty payload -> ConnectionClosed, no close_info.
      {
        int fds[2] = {-1, -1};
        CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0);

        auto ws = WsClient::from_stream(std::make_unique<SocketStream>(fds[0], 500U));

        std::thread server([srv_fd = fds[1]]() {
          SocketStream srv(srv_fd, 500U);
          (void)srv.write_all(encode_ws_frame(WsOpcode::Close, {}, false));
          srv.close();
        });

        auto rx = ws.read_server_frame();
        server.join();

        CHECK(!rx.has_value());
        CHECK(rx.error().code == ErrorCode::ConnectionClosed);
        CHECK(rx.error().message == "server sent websocket close frame");
        CHECK(!ws.close_info().has_value());
        ws.close();
      }

      // 10c. Background reader: peer cuts connection without Close frame -> ConnectionClosed, no close_info.
      {
        int fds[2] = {-1, -1};
        CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0);

        auto ws = WsClient::from_stream(std::make_unique<SocketStream>(fds[0], 500U));

        std::thread server([srv_fd = fds[1]]() {
          SocketStream srv(srv_fd, 500U);
          srv.close();
        });

        auto rx = ws.read_server_frame();
        server.join();

        CHECK(!rx.has_value());
        CHECK(rx.error().code == ErrorCode::ConnectionClosed);
        CHECK(!ws.close_info().has_value());
        ws.close();
      }

      // 10d. Direct stream (MockStream): Close frame with code 4003 and reason "NotAuthorized:revoked".
      {
        auto mock = std::make_unique<MockStream>();
        const auto payload = make_close_payload(4003U, "NotAuthorized:revoked");
        mock->push_rx(encode_ws_frame(WsOpcode::Close, payload, false));

        auto ws = WsClient::from_stream(std::move(mock));
        CHECK(!ws.close_info().has_value());

        auto rx = ws.read_server_frame();
        CHECK(!rx.has_value());
        CHECK(rx.error().code == ErrorCode::ConnectionClosed);
        CHECK(rx.error().message.find("4003") != std::string::npos);
        CHECK(rx.error().message.find("NotAuthorized:revoked") != std::string::npos);
        const auto info = ws.close_info();
        CHECK(info.has_value());
        CHECK(info->code == 4003U);
        CHECK(info->reason == "NotAuthorized:revoked");
        ws.close();
      }

      // 10e. Direct stream (MockStream): Close frame with code only (empty reason).
      {
        auto mock = std::make_unique<MockStream>();
        const auto payload = make_close_payload(1000U, "");
        mock->push_rx(encode_ws_frame(WsOpcode::Close, payload, false));

        auto ws = WsClient::from_stream(std::move(mock));
        auto rx = ws.read_server_frame();
        CHECK(!rx.has_value());
        CHECK(rx.error().code == ErrorCode::ConnectionClosed);
        CHECK(rx.error().message == "server sent websocket close frame (1000)");
        const auto info = ws.close_info();
        CHECK(info.has_value());
        CHECK(info->code == 1000U);
        CHECK(info->reason.empty());
        ws.close();
      }

      // 10f. Direct stream (MockStream): Close frame with empty payload.
      {
        auto mock = std::make_unique<MockStream>();
        mock->push_rx(encode_ws_frame(WsOpcode::Close, {}, false));

        auto ws = WsClient::from_stream(std::move(mock));
        auto rx = ws.read_server_frame();
        CHECK(!rx.has_value());
        CHECK(rx.error().code == ErrorCode::ConnectionClosed);
        CHECK(rx.error().message == "server sent websocket close frame");
        CHECK(!ws.close_info().has_value());
        ws.close();
      }

      // 10g. Direct stream (MockStream): EOF without Close frame.
      {
        auto mock = std::make_unique<MockStream>();
        auto ws = WsClient::from_stream(std::move(mock));
        auto rx = ws.read_server_frame();
        CHECK(!rx.has_value());
        CHECK(rx.error().code == ErrorCode::ConnectionClosed);
        CHECK(!ws.close_info().has_value());
        ws.close();
      }
    }

    // 11. Issue #28: Hedge mode WS setPositionMode, answers, accountSnapshot.positionMode,
    //     and positionSide on outbound orders/triggers and inbound frames.
    {
      auto mock = std::make_unique<MockStream>();
      auto* raw = mock.get();

      auto push_json = [&](std::string_view text) {
        raw->push_rx(encode_ws_frame(
            WsOpcode::Text,
            std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(text.data()), text.size()),
            false));
      };

      push_json(R"({"type":"accountSnapshot","seq":"10","positionMode":"hedge"})");
      push_json(R"({"type":"positionModeChanged","reqRef":"50","reqSession":1,"mode":"hedge"})");
      push_json(
          R"({"type":"positionModeRejected","reqRef":"51","reqSession":1,"reason":"OpenPosition"})");
      push_json(
          R"({"type":"orderAccepted","reqRef":"52","orderId":"900","clOrdId":"700","positionSide":"long"})");

      auto ws = WsClient::from_stream(std::move(mock));

      CHECK(ws.set_position_mode(50ULL, PositionMode::Hedge).has_value());
      CHECK(ws.set_position_mode(51ULL, PositionMode::OneWay).has_value());
      CHECK(ws.new_order({
                  .req_id = 52ULL,
                  .cl_ord_id = 700ULL,
                  .instrument = 2U,
                  .side = Side::Buy,
                  .qty = 3ULL,
                  .ord_type = OrdType::Limit,
                  .price = Uint128::from_u64(10000ULL),
                  .tif = TimeInForce::Gtc,
                  .position_side = PositionSide::Long,
              })
                .has_value());
      CHECK(ws.place_trigger({
                  .req_id = 53ULL,
                  .cl_ord_id = 701ULL,
                  .instrument = 2U,
                  .side = Side::Sell,
                  .qty = 3ULL,
                  .source = TriggerSource::Mark,
                  .op = TriggerOp::AtOrBelow,
                  .level = Uint128::from_u64(9500ULL),
                  .ord_type = OrdType::Market,
                  .price = Uint128::from_u64(0ULL),
                  .tif = TimeInForce::None,
                  .reduce_only = true,
                  .oco = 0ULL,
                  .position_side = PositionSide::Long,
              })
                .has_value());

      // Read & verify inbound frames
      auto f1 = ws.read_server_frame();
      CHECK(f1.has_value() && f1->kind == WsServerFrameKind::AccountSnapshot &&
            f1->position_mode == PositionMode::Hedge);

      auto f2 = ws.read_server_frame();
      CHECK(f2.has_value() && f2->kind == WsServerFrameKind::PositionModeChanged &&
            f2->position_mode == PositionMode::Hedge);

      auto f3 = ws.read_server_frame();
      CHECK(f3.has_value() && f3->kind == WsServerFrameKind::PositionModeRejected &&
            f3->position_mode_reject_reason == PositionModeRejectReason::OpenPosition);

      auto f4 = ws.read_server_frame();
      CHECK(f4.has_value() && f4->kind == WsServerFrameKind::OrderAccepted &&
            f4->position_side == PositionSide::Long);

      // Decode outbound frames from tx buffer
      MockStream tx_reader;
      tx_reader.push_rx(raw->tx_bytes());

      auto out1 = read_ws_frame(tx_reader);
      CHECK(out1.has_value());
      auto j1 = nlohmann::json::parse(out1->payload);
      CHECK(j1["type"] == "setPositionMode" && j1["reqId"] == "50" && j1["mode"] == "hedge");

      auto out2 = read_ws_frame(tx_reader);
      CHECK(out2.has_value());
      auto j2 = nlohmann::json::parse(out2->payload);
      CHECK(j2["type"] == "setPositionMode" && j2["reqId"] == "51" && j2["mode"] == "oneWay");

      auto out3 = read_ws_frame(tx_reader);
      CHECK(out3.has_value());
      auto j3 = nlohmann::json::parse(out3->payload);
      CHECK(j3["type"] == "newOrder" && j3["positionSide"] == "long");

      auto out4 = read_ws_frame(tx_reader);
      CHECK(out4.has_value());
      auto j4 = nlohmann::json::parse(out4->payload);
      CHECK(j4["type"] == "placeTrigger" && j4["positionSide"] == "long");

      ws.close();
    }

    // 12. Issue #32 (v1.2.80): WS subscribe greeks flag + golden MarkGreeks & Collateral Greeks
    {
      auto mock = std::make_unique<MockStream>();
      auto* raw = mock.get();

      auto push_json = [&](std::string_view text) {
        raw->push_rx(encode_ws_frame(
            WsOpcode::Text,
            std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(text.data()), text.size()),
            false));
      };

      // Golden vector: mark_with_greeks (ws-market.json)
      push_json(
          R"({"feedSeq":"10","releaseT":"10000","type":"mark","instrument":42,"instSeq":"10","eventT":"8","value":"15.96","openInterest":"7","greeks":{"forward":"100","iv":"0.80000000001","delta":"0.579259709439","gamma":"0.009776067349","vega":"0.195521346988","theta":"-0.085707987721"}})");

      // Golden vector: mark_with_intrinsic_greeks (ws-market.json)
      push_json(
          R"({"feedSeq":"10","releaseT":"10000","type":"mark","instrument":42,"instSeq":"10","eventT":"8","value":"0","openInterest":"7","greeks":{"forward":"100","delta":"0","gamma":"0","vega":"0","theta":"0"}})");

      // Golden vector: mark without greeks (ws-market.json)
      push_json(
          R"({"feedSeq":"10","releaseT":"10000","type":"mark","instrument":42,"instSeq":"10","eventT":"8","value":"1500.123400"})");

      // Golden vector: collateral_with_greeks (ws-orders.json)
      push_json(
          R"({"type":"collateral","seq":"130","t":"1806048000000000000","cash":"1000000","xyz":"0","equity":"1000500","collateral":"1000500","im":"0","mm":"0","positions":[{"positionId":"9","instrument":9,"lots":"30","basis":"45000000","entryPrice":"15","mark":"15.96","upnl":"2880000","realised":"0","fees":"3000","funding":"0","greeks":{"forward":"100","iv":"0.8","unit":{"delta":"0.579259709439","gamma":"0.009776067349","vega":"0.195521346988","theta":"-0.085707987721"},"position":{"delta":"1.737779128317","gamma":"0.029328202047","vega":"0.586564040964","theta":"-0.257123963163"}}}],"closed":{"realised":"0","fees":"0","funding":"0"},"greeks":[{"underlying":"XYZ","delta":"1.737779128317","gamma":"0.029328202047","vega":"0.586564040964","theta":"-0.257123963163"}]})");

      // accountSnapshot carrying collateral with greeks
      push_json(
          R"({"type":"accountSnapshot","id":2,"seq":"130","t":"1806048000000000000","orders":[],"positions":[],"collateral":{"seq":"130","t":"1806048000000000000","cash":"1000000","xyz":"0","equity":"1000500","collateral":"1000500","im":"0","mm":"0","positions":[{"positionId":"9","instrument":9,"lots":"30","basis":"45000000","realised":"0","fees":"3000","funding":"0","greeks":{"forward":"100","iv":"0.8","unit":{"delta":"0.579259709439","gamma":"0.009776067349","vega":"0.195521346988","theta":"-0.085707987721"},"position":{"delta":"1.737779128317","gamma":"0.029328202047","vega":"0.586564040964","theta":"-0.257123963163"}}}],"greeks":[{"underlying":"XYZ","delta":"1.737779128317","gamma":"0.029328202047","vega":"0.586564040964","theta":"-0.257123963163"}]},"liquidation":null})");

      auto ws = WsClient::from_stream(std::move(mock));

      // Outbound subscribe frames: default/false MUST omit "greeks"; true emits "greeks": true
      CHECK(ws.subscribe(2U, SubScope::Account).has_value());
      CHECK(ws.subscribe(2U, SubScope::Account, true).has_value());
      const std::array<uint32_t, 2> insts = {42U, 43U};
      CHECK(ws.subscribe(3U, SubScope::Instruments, insts).has_value());
      CHECK(ws.subscribe(4U, SubScope::Instruments, insts, true).has_value());
      CHECK(ws.subscribe(5U, SubScope::All, false).has_value());
      CHECK(ws.subscribe(6U, SubScope::All, true).has_value());

      // Verify mark_with_greeks
      auto m1 = ws.read_server_frame();
      CHECK(m1.has_value() && m1->kind == WsServerFrameKind::Mark);
      CHECK(m1->mark_greeks.has_value());
      CHECK(m1->mark_greeks->forward == "100");
      CHECK(m1->mark_greeks->iv.has_value() && *m1->mark_greeks->iv == "0.80000000001");
      CHECK(m1->mark_greeks->delta == "0.579259709439");
      CHECK(m1->mark_greeks->gamma == "0.009776067349");
      CHECK(m1->mark_greeks->vega == "0.195521346988");
      CHECK(m1->mark_greeks->theta == "-0.085707987721");

      // Verify mark_with_intrinsic_greeks (no iv)
      auto m2 = ws.read_server_frame();
      CHECK(m2.has_value() && m2->kind == WsServerFrameKind::Mark);
      CHECK(m2->mark_greeks.has_value());
      CHECK(m2->mark_greeks->forward == "100");
      CHECK(!m2->mark_greeks->iv.has_value());
      CHECK(m2->mark_greeks->delta == "0" && m2->mark_greeks->gamma == "0" &&
            m2->mark_greeks->vega == "0" && m2->mark_greeks->theta == "0");

      // Verify mark without greeks
      auto m3 = ws.read_server_frame();
      CHECK(m3.has_value() && m3->kind == WsServerFrameKind::Mark);
      CHECK(!m3->mark_greeks.has_value());

      // Verify collateral_with_greeks
      auto c1 = ws.read_server_frame();
      CHECK(c1.has_value() && c1->kind == WsServerFrameKind::Collateral);
      CHECK(c1->collateral.has_value());
      CHECK(c1->collateral->totals.seq == 130ULL);
      CHECK(c1->collateral->totals.cash == Int128::from_i64(1000000LL));
      CHECK(c1->collateral->totals.equity == Int128::from_i64(1000500LL));
      CHECK(c1->collateral->totals.closed.has_value());
      CHECK(c1->collateral->positions.size() == 1U);
      const auto& cp = c1->collateral->positions[0];
      CHECK(cp.position_id == "9" && cp.instrument == 9U && cp.lots == 30LL);
      CHECK(cp.greeks.has_value());
      CHECK(cp.greeks->forward == "100" && cp.greeks->iv == "0.8");
      CHECK(cp.greeks->unit.delta == "0.579259709439" &&
            cp.greeks->unit.gamma == "0.009776067349" &&
            cp.greeks->unit.vega == "0.195521346988" &&
            cp.greeks->unit.theta == "-0.085707987721");
      CHECK(cp.greeks->position.delta == "1.737779128317" &&
            cp.greeks->position.gamma == "0.029328202047" &&
            cp.greeks->position.vega == "0.586564040964" &&
            cp.greeks->position.theta == "-0.257123963163");
      CHECK(c1->collateral->greeks.size() == 1U);
      CHECK(c1->collateral->greeks[0].underlying == "XYZ" &&
            c1->collateral->greeks[0].delta == "1.737779128317" &&
            c1->collateral->greeks[0].gamma == "0.029328202047" &&
            c1->collateral->greeks[0].vega == "0.586564040964" &&
            c1->collateral->greeks[0].theta == "-0.257123963163");

      // Verify accountSnapshot.collateral with greeks
      auto snap = ws.read_server_frame();
      CHECK(snap.has_value() && snap->kind == WsServerFrameKind::AccountSnapshot);
      CHECK(snap->collateral.has_value());
      CHECK(snap->collateral->positions.size() == 1U &&
            snap->collateral->positions[0].greeks.has_value() &&
            snap->collateral->positions[0].greeks->position.delta == "1.737779128317");
      CHECK(snap->collateral->greeks.size() == 1U &&
            snap->collateral->greeks[0].underlying == "XYZ");

      // Verify outbound subscribe frames match exact golden vectors
      MockStream tx_reader;
      tx_reader.push_rx(raw->tx_bytes());

      auto out1 = read_ws_frame(tx_reader);
      CHECK(out1.has_value());
      auto j1 = nlohmann::json::parse(out1->payload);
      CHECK(j1 == nlohmann::json({{"type", "subscribe"}, {"id", 2}, {"scope", "account"}}));
      CHECK(!j1.contains("greeks"));

      // Golden vector: subscribe_account_greeks (ws-orders.json)
      auto out2 = read_ws_frame(tx_reader);
      CHECK(out2.has_value());
      auto j2 = nlohmann::json::parse(out2->payload);
      CHECK(j2 == nlohmann::json(
                      {{"type", "subscribe"}, {"id", 2}, {"scope", "account"}, {"greeks", true}}));

      auto out3 = read_ws_frame(tx_reader);
      CHECK(out3.has_value());
      auto j3 = nlohmann::json::parse(out3->payload);
      CHECK(j3["type"] == "subscribe" && j3["id"] == 3 && j3["scope"] == "instruments" &&
            !j3.contains("greeks"));

      auto out4 = read_ws_frame(tx_reader);
      CHECK(out4.has_value());
      auto j4 = nlohmann::json::parse(out4->payload);
      CHECK(j4["type"] == "subscribe" && j4["id"] == 4 && j4["scope"] == "instruments" &&
            j4["greeks"] == true && j4["instruments"].size() == 2U);

      auto out5 = read_ws_frame(tx_reader);
      CHECK(out5.has_value());
      auto j5 = nlohmann::json::parse(out5->payload);
      CHECK(j5 == nlohmann::json({{"type", "subscribe"}, {"id", 5}, {"scope", "all"}}));
      CHECK(!j5.contains("greeks"));

      auto out6 = read_ws_frame(tx_reader);
      CHECK(out6.has_value());
      auto j6 = nlohmann::json::parse(out6->payload);
      CHECK(j6 ==
            nlohmann::json({{"type", "subscribe"}, {"id", 6}, {"scope", "all"}, {"greeks", true}}));

      ws.close();
    }

    // 13. Issue #34 (v1.2.83): Iceberg golden vectors + WS subscribe orders + bookSnapshot/bookDelta queues
    {
      auto mock = std::make_unique<MockStream>();
      auto* raw = mock.get();

      auto push_json = [&](std::string_view text) {
        raw->push_rx(encode_ws_frame(
            WsOpcode::Text,
            std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(text.data()), text.size()),
            false));
      };

      // Golden vector: open_order_iceberg (ws-orders.json)
      push_json(
          R"({"type":"openOrder","seq":"121","t":"1806048000000000000","orderId":"5001","clOrdId":"12","session":2,"instrument":42,"side":"buy","displayQty":"2","price":"3001","leaves":"6","cumQty":"4","status":"partiallyFilled"})");

      // orderAccepted with displayQty
      push_json(
          R"({"type":"orderAccepted","acctSeq":"7","seq":"120","index":2,"t":"1806048000000000000","session":3,"replayed":false,"orderId":"5001","clOrdId":"13","instrument":42,"side":"buy","cumQty":"0","cumCash":"0","leaves":"10","status":"new","reqRef":"13","reqSession":3,"limit":"3001","displayQty":"2"})");

      // accountSnapshot with an iceberg open order
      push_json(
          R"({"type":"accountSnapshot","id":4,"seq":"121","t":"1806048000000000000","orders":[{"orderId":"5001","clOrdId":"13","session":2,"instrument":42,"side":"buy","displayQty":"2","price":"3001","leaves":"6","cumQty":"4","status":"partiallyFilled"}],"positions":[],"collateral":null,"liquidation":null})");

      // bookSnapshot and bookDelta with per-level orders (ADR 0032)
      push_json(
          R"({"type":"bookSnapshot","feedSeq":"10","releaseT":"1000","instrument":42,"instSeq":"5","part":0,"lastPart":true,"levels":[{"side":"bid","price":"3001","qty":"5","orders":[{"orderId":"5001","qty":"2"},{"orderId":"5002","qty":"3"}]}]})");
      push_json(
          R"({"type":"bookDelta","feedSeq":"11","releaseT":"1100","instrument":42,"instSeq":"6","part":0,"lastPart":true,"levels":[{"side":"bid","price":"3001","qty":"3","orders":[{"orderId":"5002","qty":"3"}]}]})");

      auto ws = WsClient::from_stream(std::move(mock));

      // Outbound golden vector: new_order_iceberg (ws-orders.json)
      CHECK(ws.new_order(WsNewOrder{
                    .req_id = 13ULL,
                    .cl_ord_id = 13ULL,
                    .instrument = 42U,
                    .side = Side::Buy,
                    .qty = 10ULL,
                    .ord_type = OrdType::Limit,
                    .price = Uint128::from_u64(3001ULL),
                    .tif = TimeInForce::Gtc,
                    .display_qty = 2ULL,
                })
                .has_value());

      // Outbound subscribe with and without orders
      const std::array<uint32_t, 1> insts = {42U};
      CHECK(ws.subscribe(10U, SubScope::Instruments, insts).has_value());
      CHECK(ws.subscribe(11U, SubScope::Instruments, insts, WsSubscribeOptions{.orders = true})
                .has_value());
      CHECK(ws.subscribe(12U, SubScope::All, WsSubscribeOptions{.greeks = true, .orders = true})
                .has_value());

      // Verify open_order_iceberg
      auto f1 = ws.read_server_frame();
      CHECK(f1.has_value() && f1->kind == WsServerFrameKind::OpenOrder);
      CHECK(f1->display_qty == 2ULL);
      CHECK(f1->open_order.has_value() && f1->open_order->order_id == 5001ULL &&
            f1->open_order->display_qty == 2ULL && f1->open_order->leaves == 6ULL);

      // Verify orderAccepted with displayQty
      auto f2 = ws.read_server_frame();
      CHECK(f2.has_value() && f2->kind == WsServerFrameKind::OrderAccepted);
      CHECK(f2->display_qty == 2ULL);

      // Verify accountSnapshot.orders
      auto f3 = ws.read_server_frame();
      CHECK(f3.has_value() && f3->kind == WsServerFrameKind::AccountSnapshot);
      CHECK(f3->account_orders.size() == 1U && f3->account_orders[0].order_id == 5001ULL &&
            f3->account_orders[0].display_qty == 2ULL);

      // Verify bookSnapshot & bookDelta with orders
      auto f4 = ws.read_server_frame();
      CHECK(f4.has_value() && f4->kind == WsServerFrameKind::BookSnapshot && f4->book.has_value());
      CHECK(f4->book->instrument == 42U && f4->book->inst_seq == 5ULL &&
            f4->book->levels.size() == 1U);
      CHECK(f4->book->levels[0].orders.has_value() && f4->book->levels[0].orders->size() == 2U);
      CHECK(((*f4->book->levels[0].orders)[0] == LevelOrder{5001ULL, 2ULL}));
      CHECK(((*f4->book->levels[0].orders)[1] == LevelOrder{5002ULL, 3ULL}));

      auto f5 = ws.read_server_frame();
      CHECK(f5.has_value() && f5->kind == WsServerFrameKind::BookDelta && f5->book.has_value());
      CHECK(f5->book->inst_seq == 6ULL && f5->book->levels.size() == 1U);
      CHECK(f5->book->levels[0].orders.has_value() && f5->book->levels[0].orders->size() == 1U);
      CHECK(((*f5->book->levels[0].orders)[0] == LevelOrder{5002ULL, 3ULL}));

      // Verify outbound frames
      MockStream tx_reader;
      tx_reader.push_rx(raw->tx_bytes());

      auto out1 = read_ws_frame(tx_reader);
      CHECK(out1.has_value());
      auto j1 = nlohmann::json::parse(out1->payload);
      CHECK(j1 == nlohmann::json({{"type", "newOrder"},
                                  {"reqId", "13"},
                                  {"clOrdId", "13"},
                                  {"instrument", 42},
                                  {"side", "buy"},
                                  {"qty", "10"},
                                  {"ordType", "limit"},
                                  {"price", "3001"},
                                  {"tif", "gtc"},
                                  {"displayQty", "2"}}));

      auto out2 = read_ws_frame(tx_reader);
      CHECK(out2.has_value());
      auto j2 = nlohmann::json::parse(out2->payload);
      CHECK(j2["type"] == "subscribe" && j2["id"] == 10 && !j2.contains("orders") &&
            !j2.contains("greeks"));

      auto out3 = read_ws_frame(tx_reader);
      CHECK(out3.has_value());
      auto j3 = nlohmann::json::parse(out3->payload);
      CHECK(j3["type"] == "subscribe" && j3["id"] == 11 && j3["orders"] == true &&
            !j3.contains("greeks"));

      auto out4 = read_ws_frame(tx_reader);
      CHECK(out4.has_value());
      auto j4 = nlohmann::json::parse(out4->payload);
      CHECK(j4 == nlohmann::json({{"type", "subscribe"},
                                  {"id", 12},
                                  {"scope", "all"},
                                  {"greeks", true},
                                  {"orders", true}}));

      ws.close();
    }
  }

  return 0;
}
