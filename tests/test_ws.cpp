// SPDX-License-Identifier: MIT

#include "mock_stream.hpp"
#include "xynthex/ws.hpp"

#include "test_assert.hpp"
#include <memory>
#include <string>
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

  return 0;
}
