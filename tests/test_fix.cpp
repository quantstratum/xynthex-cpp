// SPDX-License-Identifier: MIT

#include "mock_stream.hpp"
#include "xynthex/fix.hpp"
#include "xynthex/tls.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <openssl/evp.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#include <array>
#include <atomic>
#include <chrono>
#include "test_assert.hpp"
#include <memory>
#include <string>
#include <thread>

using namespace xynthex;
using xynthex::test::MockStream;

int main() {
  // 1. Encode & decode round-trip + checksum validation
  {
    const std::array<FixField, 2> body = {
        FixField{112U, "TEST-1"},
        FixField{58U, "ping"},
    };
    std::string wire =
        encode_fix_message("1", 7ULL, "ACC42", "XYNTHEX", "20261215-06:00:00.000", body);
    auto decoded = decode_fix_message(wire);
    CHECK(decoded.has_value());
    CHECK(decoded->kind == FixMsgKind::TestRequest);
    CHECK(decoded->seq_num == 7ULL);
    CHECK(decoded->get(49U) == "ACC42");
    CHECK(decoded->get(56U) == "XYNTHEX");
    CHECK(decoded->get(112U) == "TEST-1");

    // Corrupt a byte in the body -> checksum mismatch
    wire[wire.find("TEST-1")] = 'X';
    auto bad = decode_fix_message(wire);
    CHECK(!bad.has_value() && bad.error().code == ErrorCode::ChecksumMismatch);
  }

  // 2. FixClient logon, new_order_single, cancel_order, replace_order, security_list_request, U1
  {
    auto mock = std::make_unique<MockStream>();
    auto* raw_mock = mock.get();

    // Queue server Logon (35=A) and ExecutionReport (35=8)
    const std::array<FixField, 4> logon_reply_fields = {
        FixField{98U, "0"},
        FixField{108U, "30"},
        FixField{20017U, "6"},
        FixField{20018U, "0.001"},
    };
    raw_mock->push_rx_str(encode_fix_message("A", 1ULL, "XYNTHEX", "ACC77",
                                             "20261215-06:00:00.100", logon_reply_fields));

    const std::array<FixField, 8> exec_fields = {
        FixField{37U, "90001"},
        FixField{11U, "1001"},
        FixField{17U, "EX-1"},
        FixField{150U, "0"},
        FixField{39U, "0"},
        FixField{55U, "XYZ/USDC"},
        FixField{54U, "1"},
        FixField{151U, "10"},
    };
    raw_mock->push_rx_str(
        encode_fix_message("8", 2ULL, "XYNTHEX", "ACC77", "20261215-06:00:00.200", exec_fields));

    auto client = FixClient::from_stream(std::move(mock), 77U);
    CHECK(client.sender_comp_id() == "ACC77");

    auto ack = client.logon("secret_tok", 30U, true, true);
    CHECK(ack.has_value());
    CHECK(ack->heartbeat_int == 30U);
    CHECK(ack->cash_decimals == 6U);
    CHECK(ack->xyz_quantum == "0.001");
    CHECK(client.next_out_seq() == 2ULL);

    CHECK(client
               .new_order_single({
                   .cl_ord_id = 1001ULL,
                   .symbol = "XYZ/USDC",
                   .security_id = 1U,
                   .side = Side::Buy,
                   .order_qty = 10ULL,
                   .ord_type = '2',
                   .price = "100.25",
                   .time_in_force = '1',
               })
               .has_value());

    CHECK(client
               .cancel_order({
                   .cl_ord_id = 1002ULL,
                   .orig_cl_ord_id = 1001ULL,
                   .side = Side::Buy,
                   .order_id = 90001ULL,
                   .symbol = "XYZ/USDC",
                   .security_id = 1U,
               })
               .has_value());

    CHECK(client
               .replace_order({
                   .cl_ord_id = 1003ULL,
                   .orig_cl_ord_id = 1001ULL,
                   .symbol = "XYZ/USDC",
                   .security_id = 1U,
                   .side = Side::Buy,
                   .order_qty = 12ULL,
                   .price = "100.50",
                   .time_in_force = '1',
               })
               .has_value());

    CHECK(client.security_list_request("SL-1", '0').has_value());
    CHECK(client.account_report_request("AR-1", 0ULL).has_value());

    auto rx_msg = client.read_message();
    CHECK(rx_msg.has_value());
    auto er = parse_execution_report(*rx_msg);
    CHECK(er.has_value());
    CHECK(er->order_id == "90001");
    CHECK(er->cl_ord_id == "1001");
    CHECK(er->leaves_qty == "10");

    // Verify outbound stream contains valid Logon + D + F + G + x + U1
    auto tx_verifier = std::make_unique<MockStream>();
    tx_verifier->push_rx(raw_mock->tx_bytes());
    auto reader = FixClient::from_stream(std::move(tx_verifier), 77U);

    auto m1 = reader.read_message();
    CHECK(m1.has_value() && m1->kind == FixMsgKind::Logon);
    CHECK(m1->get(553U) == "77" && m1->get(554U) == "secret_tok" && m1->get(20001U) == "Y");

    auto m2 = reader.read_message();
    CHECK(m2.has_value() && m2->msg_type == "D" && m2->get(44U) == "100.25" &&
           m2->get(48U) == "1" && m2->get(22U) == "8");

    auto m3 = reader.read_message();
    CHECK(m3.has_value() && m3->msg_type == "F" && m3->get(41U) == "1001");

    auto m4 = reader.read_message();
    CHECK(m4.has_value() && m4->msg_type == "G" && m4->get(40U) == "2" && m4->get(44U) == "100.50");

    auto m5 = reader.read_message();
    CHECK(m5.has_value() && m5->msg_type == "x" && m5->get(559U) == "4" && m5->get(263U) == "0");

    auto m6 = reader.read_message();
    CHECK(m6.has_value() && m6->msg_type == "U1" && m6->get(20003U) == "AR-1" &&
           m6->get(20004U) == "0");
  }

  // 4. Large SecurityList (35=y) > 64 KiB (e.g. 647+ instruments)
  {
    std::vector<FixField> fields;
    fields.push_back(FixField{320U, "sl-large"});
    fields.push_back(FixField{146U, "900"});
    for (int i = 0; i < 900; ++i) {
      fields.push_back(FixField{55U, "XYZ-OPT-20261231-" + std::to_string(10000 + i) + "-C"});
      fields.push_back(FixField{48U, std::to_string(i)});
      fields.push_back(FixField{22U, "8"});
      fields.push_back(FixField{15U, "USDC"});
      fields.push_back(FixField{167U, "OPT"});
      fields.push_back(FixField{202U, std::to_string(10000 + i) + ".00"});
      fields.push_back(FixField{969U, "0.01"});
      fields.push_back(FixField{561U, "0.001"});
    }
    const std::string wire =
        encode_fix_message("y", 10ULL, "XYNTHEX", "ACC100062", "20261215-07:00:00.000", fields);
    CHECK(wire.size() > 65536U);

    auto s = std::make_unique<MockStream>();
    s->push_rx_str(wire);
    auto reader = FixClient::from_stream(std::move(s), 100062U);
    auto msg = reader.read_message();
    CHECK(msg.has_value());
    CHECK(msg->kind == FixMsgKind::SecurityList);
    CHECK(msg->get_all(55U).size() == 900U);
  }

  // 5. v1.1.4: ExecInst ("6 E"), OcoGroup (20021), OrderMassCancelRequest (q) & Report (r)
  {
    auto mock = std::make_unique<MockStream>();
    auto* raw_mock = mock.get();

    const std::array<FixField, 11> mcr_fields = {
        FixField{11U, "5001"},
        FixField{37U, "NONE"},
        FixField{530U, "1"},
        FixField{531U, "1"},
        FixField{533U, "4"},
        FixField{55U, "XYZ/USDC"},
        FixField{48U, "1"},
        FixField{22U, "8"},
        FixField{54U, "1"},
        FixField{20002U, "88"},
        FixField{20006U, "3"},
    };
    raw_mock->push_rx_str(
        encode_fix_message("r", 3ULL, "XYNTHEX", "ACC77", "20261215-08:00:00.000", mcr_fields));

    auto client = FixClient::from_stream(std::move(mock), 77U);

    CHECK(client
              .new_order_single({
                  .cl_ord_id = 4001ULL,
                  .symbol = "XYZ/USDC",
                  .security_id = 1U,
                  .side = Side::Buy,
                  .order_qty = 5ULL,
                  .ord_type = '2',
                  .price = "100.00",
                  .time_in_force = '1',
                  .exec_inst = "6 E",
              })
              .has_value());

    CHECK(client
              .new_order_single({
                  .cl_ord_id = 4002ULL,
                  .symbol = "XYZ/USDC",
                  .security_id = 1U,
                  .side = Side::Sell,
                  .order_qty = 5ULL,
                  .ord_type = '4',
                  .price = "95.00",
                  .stop_px = "95.50",
                  .time_in_force = '1',
                  .exec_inst = "E",
                  .trigger_source = 2U,
                  .oco_group = 777ULL,
              })
              .has_value());

    CHECK(client
              .mass_cancel_request({
                  .cl_ord_id = 5001ULL,
                  .request_type = '1',
                  .symbol = "XYZ/USDC",
                  .security_id = 1U,
                  .side = Side::Buy,
              })
              .has_value());

    CHECK(client
              .mass_cancel_request({
                  .cl_ord_id = 5002ULL,
                  .request_type = '7',
              })
              .has_value());

    // Invalid: request_type '1' without symbol or security_id
    auto bad_mc = client.mass_cancel_request({
        .cl_ord_id = 5003ULL,
        .request_type = '1',
    });
    CHECK(!bad_mc.has_value() && bad_mc.error().code == ErrorCode::InvalidArgument);

    auto rx = client.read_message();
    CHECK(rx.has_value() && rx->kind == FixMsgKind::OrderMassCancelReport);
    auto rpt = parse_mass_cancel_report(*rx);
    CHECK(rpt.has_value());
    CHECK(rpt->cl_ord_id == "5001");
    CHECK(rpt->order_id == "NONE");
    CHECK(rpt->request_type == "1" && rpt->response == "1");
    CHECK(rpt->total_affected_orders == "4");
    CHECK(rpt->symbol == "XYZ/USDC" && rpt->security_id == "1" && rpt->side == "1");
    CHECK(rpt->account_seq == "88" && rpt->owner_session == "3");

    // Verify outbound frames
    auto tx_verifier = std::make_unique<MockStream>();
    tx_verifier->push_rx(raw_mock->tx_bytes());
    auto reader = FixClient::from_stream(std::move(tx_verifier), 77U);

    auto m1 = reader.read_message();
    CHECK(m1.has_value() && m1->msg_type == "D" && m1->get(18U) == "6 E" &&
          !m1->get(20021U).has_value());

    auto m2 = reader.read_message();
    CHECK(m2.has_value() && m2->msg_type == "D" && m2->get(18U) == "E" &&
          m2->get(20021U) == "777");

    auto m3 = reader.read_message();
    CHECK(m3.has_value() && m3->msg_type == "q" && m3->get(11U) == "5001" &&
          m3->get(530U) == "1" && m3->get(55U) == "XYZ/USDC" && m3->get(48U) == "1" &&
          m3->get(22U) == "8" && m3->get(54U) == "1");

    auto m4 = reader.read_message();
    CHECK(m4.has_value() && m4->msg_type == "q" && m4->get(11U) == "5002" &&
          m4->get(530U) == "7" && !m4->get(55U).has_value() && !m4->get(54U).has_value());
  }

  // 6. Issue #9: real TlsStream + FixClient read timeout returns ErrorCode::Timeout and stays usable;
  //    a closed connection returns a different error code (ConnectionClosed).
  {
    // Create an ephemeral in-memory P-256 self-signed cert for loopback TLS.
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
    CHECK(::listen(listen_fd, 1) == 0);
    socklen_t addr_len = sizeof(addr);
    CHECK(::getsockname(listen_fd, reinterpret_cast<sockaddr*>(&addr), &addr_len) == 0);
    const uint16_t port = ntohs(addr.sin_port);

    const std::string hb_wire =
        encode_fix_message("0", 1ULL, "XYNTHEX", "ACC77", "20261226-00:00:00.000", {});
    std::atomic<bool> send_now{false};
    std::atomic<bool> close_now{false};

    std::thread server([&]() {
      const int cfd = ::accept(listen_fd, nullptr, nullptr);
      if (cfd < 0) return;
      SSL* ssl = SSL_new(srv_ctx);
      SSL_set_fd(ssl, cfd);
      if (SSL_accept(ssl) == 1) {
        while (!send_now.load(std::memory_order_acquire)) {
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        (void)SSL_write(ssl, hb_wire.data(), static_cast<int>(hb_wire.size()));
        while (!close_now.load(std::memory_order_acquire)) {
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        (void)SSL_shutdown(ssl);
      }
      SSL_free(ssl);
      (void)::close(cfd);
    });

    TlsConfig cfg;
    cfg.verify_peer = false;
    cfg.timeout_ms = 120U;
    auto fix = FixClient::connect("127.0.0.1", port, 77U, cfg);
    CHECK(fix.has_value());

    // 1. Quiet session: read_message() returns ErrorCode::Timeout (NOT TlsError).
    auto quiet = fix->read_message();
    CHECK(!quiet.has_value());
    CHECK(quiet.error().code == ErrorCode::Timeout);

    // 2. Session is still alive: server sends Heartbeat, next read_message() returns it intact.
    send_now.store(true, std::memory_order_release);
    auto hb = fix->read_message();
    CHECK(hb.has_value());
    CHECK(hb->kind == FixMsgKind::Heartbeat);
    CHECK(hb->seq_num == 1ULL);

    // 3. Peer closes connection: read_message() returns ConnectionClosed (NOT Timeout).
    close_now.store(true, std::memory_order_release);
    auto eof = fix->read_message();
    CHECK(!eof.has_value());
    CHECK(eof.error().code != ErrorCode::Timeout);
    CHECK(eof.error().code == ErrorCode::ConnectionClosed);

    // 4. Issue #11: after reading the close, both the first and second send fail with
    //    ConnectionClosed and the process does not die with SIGPIPE.
    const FixNewOrderSingle closed_ord{
        .cl_ord_id = 9001ULL,
        .symbol = "XYZ/USDC",
        .side = Side::Buy,
        .order_qty = 1ULL,
        .ord_type = '2',
        .price = "100.00",
        .time_in_force = '1',
    };
    auto send1 = fix->new_order_single(closed_ord);
    CHECK(!send1.has_value());
    CHECK(send1.error().code == ErrorCode::ConnectionClosed);

    auto send2 = fix->new_order_single(closed_ord);
    CHECK(!send2.has_value());
    CHECK(send2.error().code == ErrorCode::ConnectionClosed);

    fix->close();
    server.join();
    (void)::close(listen_fd);
    SSL_CTX_free(srv_ctx);
    X509_free(cert);
    EVP_PKEY_free(pkey);
  }

  // 7. Issue #11: FIX Logout marks the client closed so both subsequent sends fail without writing.
  {
    auto mock = std::make_unique<MockStream>();
    auto* raw_mock = mock.get();
    const std::array<FixField, 1> logout_fields = {FixField{58U, "run ended"}};
    const std::string logout_wire = encode_fix_message(
        "5", 2ULL, "XYNTHEX", "ACC77", "20261226-00:00:00.000", logout_fields);
    mock->push_rx_str(logout_wire);

    auto fix = FixClient::from_stream(std::move(mock), 77U);
    auto rx = fix.read_message();
    CHECK(rx.has_value());
    CHECK(rx->kind == FixMsgKind::Logout);

    const FixNewOrderSingle ord{
        .cl_ord_id = 9002ULL,
        .symbol = "XYZ/USDC",
        .side = Side::Buy,
        .order_qty = 1ULL,
        .ord_type = '2',
        .price = "100.00",
        .time_in_force = '1',
    };
    auto s1 = fix.new_order_single(ord);
    CHECK(!s1.has_value() && s1.error().code == ErrorCode::ConnectionClosed);
    auto s2 = fix.new_order_single(ord);
    CHECK(!s2.has_value() && s2.error().code == ErrorCode::ConnectionClosed);
    CHECK(raw_mock->tx_bytes().empty());
  }

  // 8. Issue #28: Hedge mode FIX PositionEffect (tag 77) encode & decode
  {
    auto mock = std::make_unique<MockStream>();
    auto* raw_mock = mock.get();

    // Queue ExecutionReports with 77=O and 77=C
    const std::array<FixField, 9> er1_fields = {
        FixField{37U, "91001"}, FixField{11U, "6001"}, FixField{17U, "EX-H1"},
        FixField{150U, "0"},    FixField{39U, "0"},    FixField{55U, "XYZ-PERP"},
        FixField{54U, "1"},     FixField{77U, "O"},    FixField{151U, "5"},
    };
    const std::array<FixField, 9> er2_fields = {
        FixField{37U, "91002"}, FixField{11U, "6002"}, FixField{17U, "EX-H2"},
        FixField{150U, "F"},    FixField{39U, "2"},    FixField{55U, "XYZ-PERP"},
        FixField{54U, "1"},     FixField{77U, "C"},    FixField{151U, "0"},
    };
    const std::array<FixField, 8> er3_fields = {
        FixField{37U, "91003"}, FixField{11U, "6003"}, FixField{17U, "EX-H3"},
        FixField{150U, "0"},    FixField{39U, "0"},    FixField{55U, "XYZ/USDC"},
        FixField{54U, "2"},     FixField{151U, "3"},
    };
    raw_mock->push_rx_str(encode_fix_message("8", 1ULL, "XYNTHEX", "ACC77",
                                             "20261227-00:00:00.000", er1_fields));
    raw_mock->push_rx_str(encode_fix_message("8", 2ULL, "XYNTHEX", "ACC77",
                                             "20261227-00:00:00.100", er2_fields));
    raw_mock->push_rx_str(encode_fix_message("8", 3ULL, "XYNTHEX", "ACC77",
                                             "20261227-00:00:00.200", er3_fields));

    auto fix = FixClient::from_stream(std::move(mock), 77U);

    // Buy + Long -> 77=O
    CHECK(fix.new_order_single({
                 .cl_ord_id = 6001ULL,
                 .symbol = "XYZ-PERP",
                 .side = Side::Buy,
                 .order_qty = 5ULL,
                 .ord_type = '2',
                 .price = "100.00",
                 .time_in_force = '1',
                 .position_side = PositionSide::Long,
             })
              .has_value());
    // Buy + Short -> 77=C
    CHECK(fix.new_order_single({
                 .cl_ord_id = 6002ULL,
                 .symbol = "XYZ-PERP",
                 .side = Side::Buy,
                 .order_qty = 5ULL,
                 .ord_type = '1',
                 .position_side = PositionSide::Short,
             })
              .has_value());
    // Sell + Long -> 77=C (trigger stop)
    CHECK(fix.new_order_single({
                 .cl_ord_id = 6003ULL,
                 .symbol = "XYZ-PERP",
                 .side = Side::Sell,
                 .order_qty = 5ULL,
                 .ord_type = '3',
                 .stop_px = "95.00",
                 .exec_inst = "E",
                 .trigger_source = 2U,
                 .position_side = PositionSide::Long,
             })
              .has_value());
    // Sell + Short -> 77=O
    CHECK(fix.new_order_single({
                 .cl_ord_id = 6004ULL,
                 .symbol = "XYZ-PERP",
                 .side = Side::Sell,
                 .order_qty = 5ULL,
                 .ord_type = '2',
                 .price = "105.00",
                 .time_in_force = '1',
                 .position_side = PositionSide::Short,
             })
              .has_value());
    // Absent position_side -> tag 77 omitted
    CHECK(fix.new_order_single({
                 .cl_ord_id = 6005ULL,
                 .symbol = "XYZ/USDC",
                 .side = Side::Buy,
                 .order_qty = 1ULL,
                 .ord_type = '2',
                 .price = "100.00",
                 .time_in_force = '1',
             })
              .has_value());

    // Decode inbound ExecutionReports
    auto rx1 = fix.read_message();
    CHECK(rx1.has_value());
    auto er1 = parse_execution_report(*rx1);
    CHECK(er1.has_value() && er1->position_effect == 'O' &&
          er1->position_side == PositionSide::Long);

    auto rx2 = fix.read_message();
    CHECK(rx2.has_value());
    auto er2 = parse_execution_report(*rx2);
    CHECK(er2.has_value() && er2->position_effect == 'C' &&
          er2->position_side == PositionSide::Short);

    auto rx3 = fix.read_message();
    CHECK(rx3.has_value());
    auto er3 = parse_execution_report(*rx3);
    CHECK(er3.has_value() && !er3->position_effect.has_value() && !er3->position_side.has_value());

    // Verify outbound frames
    auto tx_v = std::make_unique<MockStream>();
    tx_v->push_rx(raw_mock->tx_bytes());
    auto reader = FixClient::from_stream(std::move(tx_v), 77U);

    auto o1 = reader.read_message();
    CHECK(o1.has_value() && o1->get(54U) == "1" && o1->get(77U) == "O");
    auto o2 = reader.read_message();
    CHECK(o2.has_value() && o2->get(54U) == "1" && o2->get(77U) == "C");
    auto o3 = reader.read_message();
    CHECK(o3.has_value() && o3->get(54U) == "2" && o3->get(77U) == "C" &&
          o3->get(20019U) == "2");
    auto o4 = reader.read_message();
    CHECK(o4.has_value() && o4->get(54U) == "2" && o4->get(77U) == "O");
    auto o5 = reader.read_message();
    CHECK(o5.has_value() && !o5->get(77U).has_value());
  }

  // 8. Issue #34 (v1.2.83): FIX MaxFloor (tag 111) on NewOrderSingle (D), Replace (G), ExecutionReport (8)
  {
    auto mock = std::make_unique<MockStream>();
    auto* raw_mock = mock.get();

    const std::string er_ice = encode_fix_message(
        "8", 1ULL, "XYNTHEX", "ACC77", "20261228-00:00:00.000",
        std::array<FixField, 10>{
            FixField{37U, "5001"},
            FixField{11U, "7001"},
            FixField{17U, "exec-ice"},
            FixField{150U, "0"},
            FixField{39U, "0"},
            FixField{55U, "XYZ-PERP"},
            FixField{54U, "1"},
            FixField{14U, "0"},
            FixField{151U, "10"},
            FixField{111U, "2"},
        });
    const std::string er_plain = encode_fix_message(
        "8", 2ULL, "XYNTHEX", "ACC77", "20261228-00:00:00.000",
        std::array<FixField, 9>{
            FixField{37U, "5002"},
            FixField{11U, "7002"},
            FixField{17U, "exec-plain"},
            FixField{150U, "0"},
            FixField{39U, "0"},
            FixField{55U, "XYZ-PERP"},
            FixField{54U, "1"},
            FixField{14U, "0"},
            FixField{151U, "10"},
        });
    raw_mock->push_rx(std::span<const uint8_t>(
        reinterpret_cast<const uint8_t*>(er_ice.data()), er_ice.size()));
    raw_mock->push_rx(std::span<const uint8_t>(
        reinterpret_cast<const uint8_t*>(er_plain.data()), er_plain.size()));

    auto fix = FixClient::from_stream(std::move(mock), 77U);

    // D with max_floor = 2 emits 111=2
    CHECK(fix.new_order_single({
                 .cl_ord_id = 7001ULL,
                 .symbol = "XYZ-PERP",
                 .side = Side::Buy,
                 .order_qty = 10ULL,
                 .ord_type = '2',
                 .price = "3001",
                 .time_in_force = '1',
                 .max_floor = 2ULL,
             })
              .has_value());
    // D with max_floor = nullopt omits 111
    CHECK(fix.new_order_single({
                 .cl_ord_id = 7002ULL,
                 .symbol = "XYZ-PERP",
                 .side = Side::Buy,
                 .order_qty = 10ULL,
                 .ord_type = '2',
                 .price = "3001",
                 .time_in_force = '1',
             })
              .has_value());
    // D with max_floor = 0 omits 111
    CHECK(fix.new_order_single({
                 .cl_ord_id = 7003ULL,
                 .symbol = "XYZ-PERP",
                 .side = Side::Buy,
                 .order_qty = 10ULL,
                 .ord_type = '2',
                 .price = "3001",
                 .time_in_force = '1',
                 .max_floor = 0ULL,
             })
              .has_value());
    // G with max_floor = 2 restates 111=2
    CHECK(fix.replace_order({
                 .cl_ord_id = 7004ULL,
                 .orig_cl_ord_id = 7001ULL,
                 .symbol = "XYZ-PERP",
                 .side = Side::Buy,
                 .order_qty = 12ULL,
                 .price = "3002",
                 .max_floor = 2ULL,
             })
              .has_value());

    // Decode inbound ExecutionReports
    auto rx1 = fix.read_message();
    CHECK(rx1.has_value());
    auto r1 = parse_execution_report(*rx1);
    CHECK(r1.has_value() && r1->max_floor == 2ULL);

    auto rx2 = fix.read_message();
    CHECK(rx2.has_value());
    auto r2 = parse_execution_report(*rx2);
    CHECK(r2.has_value() && !r2->max_floor.has_value());

    // Verify outbound FIX frames
    auto tx_v = std::make_unique<MockStream>();
    tx_v->push_rx(raw_mock->tx_bytes());
    auto reader = FixClient::from_stream(std::move(tx_v), 77U);

    auto m1 = reader.read_message();
    CHECK(m1.has_value() && m1->msg_type == "D" && m1->get(111U) == "2");
    auto m2 = reader.read_message();
    CHECK(m2.has_value() && m2->msg_type == "D" && !m2->get(111U).has_value());
    auto m3 = reader.read_message();
    CHECK(m3.has_value() && m3->msg_type == "D" && !m3->get(111U).has_value());
    auto m4 = reader.read_message();
    CHECK(m4.has_value() && m4->msg_type == "G" && m4->get(111U) == "2");
  }

  return 0;
}
