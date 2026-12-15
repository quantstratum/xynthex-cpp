// SPDX-License-Identifier: MIT

#include "mock_stream.hpp"
#include "xynthex/fix.hpp"

#include <array>
#include "test_assert.hpp"
#include <memory>
#include <string>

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

  return 0;
}
