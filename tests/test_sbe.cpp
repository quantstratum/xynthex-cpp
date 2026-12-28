// SPDX-License-Identifier: MIT

#include "mock_stream.hpp"
#include "xynthex/sbe.hpp"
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
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

using namespace xynthex;
using xynthex::test::MockStream;

namespace {

void put_u16(std::vector<uint8_t>& b, size_t off, uint16_t v) {
  b[off] = static_cast<uint8_t>(v & 0xFFU);
  b[off + 1U] = static_cast<uint8_t>((v >> 8U) & 0xFFU);
}

void put_u32(std::vector<uint8_t>& b, size_t off, uint32_t v) {
  b[off] = static_cast<uint8_t>(v & 0xFFU);
  b[off + 1U] = static_cast<uint8_t>((v >> 8U) & 0xFFU);
  b[off + 2U] = static_cast<uint8_t>((v >> 16U) & 0xFFU);
  b[off + 3U] = static_cast<uint8_t>((v >> 24U) & 0xFFU);
}

void put_u64(std::vector<uint8_t>& b, size_t off, uint64_t v) {
  for (size_t i = 0; i < 8U; ++i) {
    b[off + i] = static_cast<uint8_t>((v >> (i * 8U)) & 0xFFU);
  }
}

void put_dec128(std::vector<uint8_t>& b, size_t off, Dec128 d) {
  put_u64(b, off, d.lo);
  put_u64(b, off + 8U, static_cast<uint64_t>(d.hi));
  b[off + 16U] = d.scale;
}

std::vector<uint8_t> make_sbe(uint16_t block_len, uint16_t tmpl, uint16_t schema, uint16_t ver) {
  std::vector<uint8_t> b(kSbeHeaderSize + block_len, 0U);
  put_u16(b, 0U, block_len);
  put_u16(b, 2U, tmpl);
  put_u16(b, 4U, schema);
  put_u16(b, 6U, ver);
  return b;
}

}  // namespace

int main() {
  // 1. SOFH framing (6-byte BE: length including 6B + 0xEB50)
  {
    const auto seq = encode_fixp_sequence(FixpSequence{42ULL});
    CHECK(seq.size() == 8U + 8U);
    const auto framed = encode_sofh_frame(seq);
    CHECK(framed.size() == 6U + 16U);
    CHECK(framed[0] == 0U && framed[1] == 0U && framed[2] == 0U && framed[3] == 22U);
    CHECK(framed[4] == 0xEBU && framed[5] == 0x50U);

    MockStream s;
    s.push_rx(framed);
    auto payload = read_sofh_frame(s);
    CHECK(payload.has_value() && *payload == seq);
    auto msg = decode_fixp_message(*payload);
    CHECK(msg.has_value());
    CHECK(std::holds_alternative<FixpSequence>(*msg));
    CHECK(std::get<FixpSequence>(*msg).next_seq_no == 42ULL);
  }

  // 2. SBE-OE outbound block lengths & offsets (100..107, schema version 6)
  {
    CHECK(kXynthexVersion == 6U);
    CHECK(kSbeSchemaVersion == 6U);

    const auto creds = encode_sbe_credentials({77U, CancelOnDisconnect::On, "tok"});
    auto h = decode_sbe_header(creds);
    CHECK(h && h->block_length == 5U && h->template_id == 100U && h->schema_id == 22617U &&
           h->version == 6U);
    CHECK(creds.size() == 8U + 5U + 2U + 3U);

    const auto no = encode_sbe_new_order({1001ULL, 5U, Side::Buy, 10ULL, OrdType::Limit,
                                          Uint128::from_u64(10050ULL), TimeInForce::Gtc,
                                          static_cast<uint8_t>(kExecInstPostOnly | kExecInstReduceOnly)});
    h = decode_sbe_header(no);
    CHECK(h && h->block_length == 48U && h->template_id == 101U && h->version == 6U);
    CHECK(no.size() == 8U + 48U);
    CHECK(no[8U + 12U] == 0U);  // side = Buy (0-based wire enum)
    CHECK(no[8U + 21U] == 0U);  // ordType = Limit (0-based wire enum)
    CHECK(no[8U + 38U] == 0U);  // tif = GTC (0-based wire enum)
    CHECK(no[8U + 39U] == 0x03U);  // execInst = postOnly | reduceOnly

    // Decode v6 NewOrder (blockLength 48)
    auto dec_no_v6 = decode_sbe_new_order(no);
    CHECK(dec_no_v6.has_value());
    CHECK(dec_no_v6->cl_ord_id == 1001ULL && dec_no_v6->instrument == 5U &&
          dec_no_v6->exec_inst == 0x03U && !dec_no_v6->position_side.has_value() &&
          dec_no_v6->display_qty == 0ULL);

    // Backwards-compatible decode of v5 NewOrder (blockLength 40)
    std::vector<uint8_t> no_v5(no.begin(), no.begin() + 8 + 40);
    put_u16(no_v5, 0U, 40U);
    put_u16(no_v5, 6U, 5U);
    auto dec_no_v5 = decode_sbe_new_order(no_v5);
    CHECK(dec_no_v5.has_value());
    CHECK(dec_no_v5->cl_ord_id == 1001ULL && dec_no_v5->exec_inst == 0x03U &&
          dec_no_v5->display_qty == 0ULL);

    // Backwards-compatible decode of v3 NewOrder (blockLength 39)
    std::vector<uint8_t> no_v3(no.begin(), no.begin() + 8 + 39);
    put_u16(no_v3, 0U, 39U);
    put_u16(no_v3, 6U, 3U);
    auto dec_no_v3 = decode_sbe_new_order(no_v3);
    CHECK(dec_no_v3.has_value());
    CHECK(dec_no_v3->cl_ord_id == 1001ULL && dec_no_v3->exec_inst == 0U &&
          !dec_no_v3->position_side.has_value() && dec_no_v3->display_qty == 0ULL);

    // MassCancel (107), blockLength = 7
    const auto mc = encode_sbe_mass_cancel({MassCancelScope::Instrument, 42U, MassCancelSide::Sell, true});
    h = decode_sbe_header(mc);
    CHECK(h && h->block_length == 7U && h->template_id == 107U && h->version == 6U);
    CHECK(mc.size() == 8U + 7U);
    CHECK(mc[8U + 0U] == 1U);   // scope = Instrument
    CHECK(mc[8U + 1U] == 42U);  // instrument LE byte 0
    CHECK(mc[8U + 5U] == 1U);   // side = Sell
    CHECK(mc[8U + 6U] == 1U);   // triggers = true

    const auto co = encode_sbe_cancel_order({CancelBy::OrderId, 9001ULL, 0ULL});
    h = decode_sbe_header(co);
    CHECK(h && h->block_length == 17U && h->template_id == 102U && co.size() == 25U);
    CHECK(co[8U + 0U] == 0U);  // by = OrderId

    const auto ro = encode_sbe_replace_order(
        {CancelBy::ClOrdId, 0ULL, 1001ULL, Uint128::from_u64(10100ULL), 15ULL});
    h = decode_sbe_header(ro);
    CHECK(h && h->block_length == 41U && h->template_id == 103U && ro.size() == 49U);
    CHECK(ro[8U + 0U] == 1U);  // by = ClOrdId

    const auto pt = encode_sbe_place_trigger({2001ULL, 5U, Side::Sell, 4ULL, TriggerSource::Mark,
                                              TriggerOp::AtOrBelow, Uint128::from_u64(9500ULL),
                                              OrdType::Limit, Uint128::from_u64(9490ULL),
                                              TimeInForce::Gtc, true, 0ULL});
    h = decode_sbe_header(pt);
    CHECK(h && h->block_length == 67U && h->template_id == 105U && pt.size() == 75U);
    CHECK(pt[8U + 12U] == 1U);  // side = Sell
    CHECK(pt[8U + 21U] == 1U);  // source = Mark
    CHECK(pt[8U + 22U] == 1U);  // op = AtOrBelow
    CHECK(pt[8U + 39U] == 0U);  // ordType = Limit
    CHECK(pt[8U + 56U] == 0U);  // tif = GTC
    CHECK(pt[8U + 57U] == 1U);  // reduceOnly = true
    CHECK(pt[8U + 66U] == 0U);  // positionSide = none

    const auto sub_defs = encode_sbe_md_subscribe({1U, SubScope::Definitions, {}});
    CHECK(sub_defs[8U + 4U] == 3U);  // Definitions = 3
    const auto sub_ref = encode_sbe_md_subscribe({2U, SubScope::Reference, {}});
    CHECK(sub_ref[8U + 4U] == 2U);   // Reference = 2
    const auto sub_inst = encode_sbe_md_subscribe({3U, SubScope::Instruments, {0U}});
    CHECK(sub_inst[8U + 4U] == 0U);  // Instruments = 0
  }

  // 3. SBE-OE decoding: OrderAccepted (111), OrderRejected (112), Fill (113), TriggerAccepted (125)
  {
    auto oa = make_sbe(115U, 111U, kXynthexSchemaId, kXynthexVersion);
    put_u64(oa, 8U + 0U, 10ULL);     // acctSeq
    put_u64(oa, 8U + 33U, 9001ULL);  // orderId
    put_u64(oa, 8U + 41U, 1001ULL);  // clOrdId
    put_u32(oa, 8U + 49U, 3U);       // instrument
    put_u64(oa, 8U + 99U, 10050ULL); // limit.lo
    auto dec_oa = decode_sbe_oe_message(oa);
    CHECK(dec_oa.has_value() && std::holds_alternative<SbeOrderAccepted>(*dec_oa));
    const auto& v = std::get<SbeOrderAccepted>(*dec_oa);
    CHECK(v.ord.rpt.acct_seq == 10ULL && v.ord.order_id == 9001ULL && v.limit.lo == 10050ULL);

    auto orj = make_sbe(103U, 112U, kXynthexSchemaId, kXynthexVersion);
    put_u16(orj, 8U + 99U, 7U);  // InsufficientCollateral
    orj.push_back(4U);
    orj.push_back(0U);
    orj.insert(orj.end(), {'m', 'a', 'r', 'g'});
    auto dec_orj = decode_sbe_oe_message(orj);
    CHECK(dec_orj.has_value() && std::holds_alternative<SbeOrderRejected>(*dec_orj));
    const auto& rj = std::get<SbeOrderRejected>(*dec_orj);
    CHECK(rj.reason == 7U && rj.text == "marg");

    auto fill = make_sbe(136U, 113U, kXynthexSchemaId, kXynthexVersion);
    put_u64(fill, 8U + 87U, 555ULL);    // tradeId
    fill[8U + 95U] = 1U;                // liquidity
    put_u64(fill, 8U + 96U, 10050ULL);  // price.lo
    put_u64(fill, 8U + 112U, 5ULL);     // qty
    auto dec_fill = decode_sbe_oe_message(fill);
    CHECK(dec_fill.has_value() && std::holds_alternative<SbeFill>(*dec_fill));
    CHECK(std::get<SbeFill>(*dec_fill).trade_id == 555ULL);

    // MassCancelReport (130), blockLength = 63
    auto mcr = make_sbe(63U, 130U, kXynthexSchemaId, kXynthexVersion);
    put_u64(mcr, 8U + 0U, 200ULL);   // acctSeq
    put_u64(mcr, 8U + 33U, 999ULL);  // reqRef
    put_u32(mcr, 8U + 41U, 7U);      // reqSession
    mcr[8U + 45U] = 1U;              // scope = Instrument
    put_u32(mcr, 8U + 46U, 42U);     // instrument
    mcr[8U + 50U] = 2U;              // side = Both
    mcr[8U + 51U] = 1U;              // triggers = true
    mcr[8U + 52U] = 0U;              // outcome = Applied
    put_u32(mcr, 8U + 53U, 11U);     // orders
    put_u32(mcr, 8U + 57U, 3U);      // triggersCancelled
    put_u16(mcr, 8U + 61U, 0U);      // reason
    auto dec_mcr = decode_sbe_oe_message(mcr);
    CHECK(dec_mcr.has_value() && std::holds_alternative<SbeMassCancelReport>(*dec_mcr));
    const auto& r = std::get<SbeMassCancelReport>(*dec_mcr);
    CHECK(r.rpt.acct_seq == 200ULL && r.req_ref == 999ULL && r.req_session == 7U);
    CHECK(r.scope == MassCancelScope::Instrument && r.instrument == 42U);
    CHECK(r.side == MassCancelSide::Both && r.triggers && r.outcome == MassCancelOutcome::Applied);
    CHECK(r.orders == 11U && r.triggers_cancelled == 3U && r.reason == 0U);

    // OrderDone (114) with CancelReason::ReduceOnly (10), Expired (11), PriceBand (12)
    auto done = make_sbe(89U, 114U, kXynthexSchemaId, kXynthexVersion);
    done[8U + 87U] = 1U;  // Cancelled
    done[8U + 88U] = static_cast<uint8_t>(CancelReason::ReduceOnly);
    auto dec_done = decode_sbe_oe_message(done);
    CHECK(dec_done.has_value() && std::holds_alternative<SbeOrderDone>(*dec_done));
    CHECK(std::get<SbeOrderDone>(*dec_done).cancel_reason == 10U);

    done[8U + 88U] = static_cast<uint8_t>(CancelReason::Expired);
    dec_done = decode_sbe_oe_message(done);
    CHECK(dec_done.has_value() && std::holds_alternative<SbeOrderDone>(*dec_done));
    CHECK(std::get<SbeOrderDone>(*dec_done).cancel_reason == 11U);

    done[8U + 88U] = static_cast<uint8_t>(CancelReason::PriceBand);
    dec_done = decode_sbe_oe_message(done);
    CHECK(dec_done.has_value() && std::holds_alternative<SbeOrderDone>(*dec_done));
    CHECK(std::get<SbeOrderDone>(*dec_done).cancel_reason == 12U);
  }

  // 4. SBE-MD decoding: MdLogonAck (2), InstrumentDefinition (8), BookSnapshot (10), Trade (12)
  {
    auto ack = make_sbe(37U, 2U, kXynthexSchemaId, kXynthexVersion);
    put_u32(ack, 8U + 0U, 1U);     // feed
    put_u32(ack, 8U + 4U, 3U);     // protocolVersion
    put_u32(ack, 8U + 8U, 5000U);  // heartbeatMs
    put_u32(ack, 8U + 16U, 6U);    // cashDecimals
    put_dec128(ack, 8U + 20U, Dec128::from_parts(1ULL, 0LL, 3U));

    auto mock = std::make_unique<MockStream>();
    mock->push_rx(encode_le4_frame(ack));
    auto md = SbeMdClient::from_stream(std::move(mock));
    auto logon_ack = md.logon("my_md_token");
    CHECK(logon_ack.has_value());
    CHECK(logon_ack->cash_decimals == 6U);
    CHECK(logon_ack->xyz_quantum.to_string() == "0.001");

    // InstrumentDefinition (199B)
    auto idef = make_sbe(199U, 8U, kXynthexSchemaId, kXynthexVersion);
    put_u32(idef, 8U + 32U, 1U);
    std::memcpy(idef.data() + 8U + 36U, "XYZ/USDC", 8U);
    put_dec128(idef, 8U + 110U, Dec128::from_parts(1ULL, 0LL, 2U));  // tick = 0.01
    auto dec_idef = decode_sbe_md_message(idef);
    CHECK(dec_idef.has_value() && std::holds_alternative<SbeInstrumentDefinition>(*dec_idef));
    const auto& d = std::get<SbeInstrumentDefinition>(*dec_idef);
    CHECK(d.instrument == 1U && d.symbol == "XYZ/USDC" && d.tick.to_string() == "0.01");

    // BookSnapshot (33B + 1 level of 25B)
    auto snap = make_sbe(33U, 10U, kXynthexSchemaId, kXynthexVersion);
    put_u32(snap, 8U + 16U, 1U);
    snap[8U + 32U] = 1U;  // lastPart
    // groupSizeEncoding: blockLength=25, numInGroup=1
    snap.push_back(25U);
    snap.push_back(0U);
    snap.push_back(1U);
    snap.push_back(0U);
    const size_t entry_off = snap.size();
    snap.resize(entry_off + 25U, 0U);
    snap[entry_off + 0U] = 1U;                  // side
    put_u64(snap, entry_off + 1U, 10050ULL);    // price.lo
    put_u64(snap, entry_off + 17U, 25ULL);      // qty
    auto dec_snap = decode_sbe_md_message(snap);
    CHECK(dec_snap.has_value() && std::holds_alternative<SbeBookSnapshot>(*dec_snap));
    const auto& bs = std::get<SbeBookSnapshot>(*dec_snap);
    CHECK(bs.last_part && bs.levels.size() == 1U && bs.levels[0].price.lo == 10050ULL &&
           bs.levels[0].qty == 25ULL);
  }

  // 5. SbeOeClient full FIXP handshake (Negotiate -> NegotiationResponse -> Establish -> EstablishmentAck)
  {
    auto mock = std::make_unique<MockStream>();

    auto neg_resp = make_sbe(25U, 2U, kFixpSchemaId, kFixpVersion);
    neg_resp[8U + 24U] = 1U;  // serverFlow = Idempotent
    neg_resp.push_back(0U);
    neg_resp.push_back(0U);  // empty credentials
    mock->push_rx(encode_sofh_frame(neg_resp));

    auto est_ack = make_sbe(36U, 6U, kFixpSchemaId, kFixpVersion);
    put_u32(est_ack, 8U + 24U, 30000U);  // keepalive
    put_u64(est_ack, 8U + 28U, 1ULL);    // nextSeqNo
    mock->push_rx(encode_sofh_frame(est_ack));

    const MockStream* wire = mock.get();
    auto oe = SbeOeClient::from_stream(std::move(mock));
    auto res = oe.handshake(77U, "oe_token", CancelOnDisconnect::On, 30000U);
    CHECK(res.has_value());
    CHECK(res->keepalive_interval == 30000U);
    CHECK(res->next_seq_no == 1ULL);
    CHECK(oe.mass_cancel({MassCancelScope::All, 0U, MassCancelSide::Both, true}).has_value());

    // The keepalive on the default idempotent flow is Sequence (8) with the next number.
    CHECK(oe.next_seq_no() == 2ULL);
    CHECK(oe.send_heartbeat().has_value());
    const auto beat = encode_sofh_frame(encode_fixp_sequence(FixpSequence{2ULL}));
    const auto& tx = wire->tx_bytes();
    CHECK(tx.size() > beat.size() && std::equal(beat.rbegin(), beat.rend(), tx.rbegin()));
  }

  // 6. Issue #8: FIXP NegotiationReject and EstablishmentReject code names and step reporting
  {
    CHECK(fixp_negotiation_reject_name(0U) == "Credentials");
    CHECK(fixp_negotiation_reject_name(1U) == "FlowTypeNotSupported");
    CHECK(fixp_negotiation_reject_name(2U) == "DuplicateId");
    CHECK(fixp_negotiation_reject_name(3U) == "Unspecified");
    CHECK(fixp_negotiation_reject_name(99U) == "99");

    CHECK(fixp_establishment_reject_name(0U) == "Unnegotiated");
    CHECK(fixp_establishment_reject_name(1U) == "AlreadyEstablished");
    CHECK(fixp_establishment_reject_name(2U) == "SessionBlocked");
    CHECK(fixp_establishment_reject_name(3U) == "KeepaliveInterval");
    CHECK(fixp_establishment_reject_name(4U) == "Credentials");
    CHECK(fixp_establishment_reject_name(5U) == "Unspecified");
    CHECK(fixp_establishment_reject_name(42U) == "42");

    // 6a. NegotiationReject code 0 (Credentials) with empty reason text
    {
      auto mock = std::make_unique<MockStream>();
      auto neg_rej = make_sbe(25U, 3U, kFixpSchemaId, kFixpVersion);
      neg_rej[8U + 24U] = 0U;  // Credentials
      neg_rej.push_back(0U);
      neg_rej.push_back(0U);  // empty reason
      mock->push_rx(encode_sofh_frame(neg_rej));

      auto oe = SbeOeClient::from_stream(std::move(mock));
      auto res = oe.handshake(77U, "bad_token");
      CHECK(!res.has_value());
      CHECK(res.error().code == ErrorCode::AuthRejected);
      CHECK(res.error().detail_code == 0U);
      CHECK(res.error().message.find("Negotiate") != std::string::npos);
      CHECK(res.error().message.find("Credentials") != std::string::npos);
      CHECK(res.error().message.find("0") != std::string::npos);
    }

    // 6b. EstablishmentReject code 0 (Unnegotiated) with reason text
    {
      auto mock = std::make_unique<MockStream>();
      auto neg_resp = make_sbe(25U, 2U, kFixpSchemaId, kFixpVersion);
      neg_resp[8U + 24U] = 1U;
      neg_resp.push_back(0U);
      neg_resp.push_back(0U);
      mock->push_rx(encode_sofh_frame(neg_resp));

      auto est_rej = make_sbe(25U, 7U, kFixpSchemaId, kFixpVersion);
      est_rej[8U + 24U] = 0U;  // Unnegotiated
      const std::string why = "must negotiate first";
      est_rej.push_back(static_cast<uint8_t>(why.size()));
      est_rej.push_back(0U);
      est_rej.insert(est_rej.end(), why.begin(), why.end());
      mock->push_rx(encode_sofh_frame(est_rej));

      auto oe = SbeOeClient::from_stream(std::move(mock));
      auto res = oe.handshake(77U, "oe_token");
      CHECK(!res.has_value());
      CHECK(res.error().code == ErrorCode::AuthRejected);
      CHECK(res.error().detail_code == 0U);
      CHECK(res.error().message.find("Establish") != std::string::npos);
      CHECK(res.error().message.find("Unnegotiated") != std::string::npos);
      CHECK(res.error().message.find("0") != std::string::npos);
      CHECK(res.error().message.find(why) != std::string::npos);
    }

    // 6c. Unknown NegotiationReject code (99) shown as number
    {
      auto mock = std::make_unique<MockStream>();
      auto neg_rej = make_sbe(25U, 3U, kFixpSchemaId, kFixpVersion);
      neg_rej[8U + 24U] = 99U;
      neg_rej.push_back(0U);
      neg_rej.push_back(0U);
      mock->push_rx(encode_sofh_frame(neg_rej));

      auto oe = SbeOeClient::from_stream(std::move(mock));
      auto res = oe.handshake(77U, "bad_token");
      CHECK(!res.has_value());
      CHECK(res.error().code == ErrorCode::AuthRejected);
      CHECK(res.error().detail_code == 99U);
      CHECK(res.error().message.find("Negotiate") != std::string::npos);
      CHECK(res.error().message.find("99") != std::string::npos);
    }
  }

  // 7. Issue #9: SBE-OE and SBE-MD propagate ErrorCode::Timeout and stay usable across partial reads
  {
    class TimeoutOnceStream final : public ByteStream {
     public:
      explicit TimeoutOnceStream(std::vector<uint8_t> data, size_t split_at)
          : data_(std::move(data)), split_at_(split_at) {}

      Result<void> read_exact(std::span<uint8_t> buf) override {
        size_t off = 0;
        while (off < buf.size()) {
          auto n = read_some(buf.subspan(off));
          if (!n) return std::unexpected(n.error());
          if (*n == 0U) {
            return std::unexpected(Error::make(ErrorCode::ConnectionClosed, "eof"));
          }
          off += *n;
        }
        return {};
      }

      Result<size_t> read_some(std::span<uint8_t> buf) override {
        if (!timed_out_ && pos_ == split_at_) {
          timed_out_ = true;
          return std::unexpected(Error::make(ErrorCode::Timeout, "simulated read timeout"));
        }
        if (pos_ >= data_.size()) {
          return 0U;
        }
        size_t limit = (!timed_out_ && pos_ < split_at_) ? split_at_ : data_.size();
        const size_t n = std::min(buf.size(), limit - pos_);
        std::copy_n(data_.begin() + static_cast<std::ptrdiff_t>(pos_), n, buf.begin());
        pos_ += n;
        return n;
      }

      Result<void> write_all(std::span<const uint8_t>) override { return {}; }
      void close() noexcept override {}

     private:
      std::vector<uint8_t> data_;
      size_t split_at_{0};
      size_t pos_{0};
      bool timed_out_{false};
    };

    // SBE-OE: timeout mid-frame (after 3 bytes of SOFH header), then recover intact, then EOF -> ConnectionClosed
    const auto seq_frame = encode_sofh_frame(encode_fixp_sequence(FixpSequence{77ULL}));
    auto oe = SbeOeClient::from_stream(std::make_unique<TimeoutOnceStream>(seq_frame, 3U));
    auto r1 = oe.read_message();
    CHECK(!r1.has_value() && r1.error().code == ErrorCode::Timeout);
    auto r2 = oe.read_message();
    CHECK(r2.has_value());
    auto* fixp = std::get_if<FixpMessage>(&*r2);
    CHECK(fixp != nullptr && std::holds_alternative<FixpSequence>(*fixp));
    CHECK(std::get<FixpSequence>(*fixp).next_seq_no == 77ULL);
    auto r3 = oe.read_message();
    CHECK(!r3.has_value() && r3.error().code == ErrorCode::ConnectionClosed);

    // SBE-MD: timeout before frame, then recover intact, then EOF -> ConnectionClosed
    auto hb = make_sbe(16U, 21U, kXynthexSchemaId, kXynthexVersion);
    put_u64(hb, 8U + 0U, 123ULL);
    const auto md_frame = encode_le4_frame(hb);
    auto md = SbeMdClient::from_stream(std::make_unique<TimeoutOnceStream>(md_frame, 0U));
    auto m1 = md.read_message();
    CHECK(!m1.has_value() && m1.error().code == ErrorCode::Timeout);
    auto m2 = md.read_message();
    CHECK(m2.has_value() && std::holds_alternative<SbeHeartbeat>(*m2));
    CHECK(std::get<SbeHeartbeat>(*m2).feed_seq == 123ULL);
    auto m3 = md.read_message();
    CHECK(!m3.has_value() && m3.error().code == ErrorCode::ConnectionClosed);
  }

  // 8. Issue #11: SBE-MD and SBE-OE mark client closed on EOF or Terminate and refuse both
  //    subsequent sends with ConnectionClosed without writing or dying with SIGPIPE.
  {
    // 8a. SBE-MD MockStream EOF: two subscribes both fail without writing.
    auto mock = std::make_unique<MockStream>();
    auto* raw_mock = mock.get();
    auto md = SbeMdClient::from_stream(std::move(mock));
    auto rx = md.read_message();
    CHECK(!rx.has_value() && rx.error().code == ErrorCode::ConnectionClosed);

    auto s1 = md.subscribe(1U, SubScope::All);
    CHECK(!s1.has_value() && s1.error().code == ErrorCode::ConnectionClosed);
    auto s2 = md.subscribe(2U, SubScope::All);
    CHECK(!s2.has_value() && s2.error().code == ErrorCode::ConnectionClosed);
    CHECK(raw_mock->tx_bytes().empty());
  }
  {
    // 8b. SBE-OE MockStream Terminate: reading Terminate marks closed; two sends fail without writing.
    auto mock = std::make_unique<MockStream>();
    auto* raw_mock = mock.get();
    SessionUuid sid{};
    sid[0] = 0xAAU;
    mock->push_rx(encode_sofh_frame(encode_fixp_terminate(FixpTerminate{sid, 0U, "run ended"})));

    auto oe = SbeOeClient::from_stream(std::move(mock));
    auto rx = oe.read_message();
    CHECK(rx.has_value());
    const auto* fixp = std::get_if<FixpMessage>(&*rx);
    CHECK(fixp != nullptr && std::holds_alternative<FixpTerminate>(*fixp));

    const SbeNewOrder ord{
        .cl_ord_id = 1001ULL,
        .instrument = 1U,
        .side = Side::Buy,
        .qty = 1ULL,
        .ord_type = OrdType::Limit,
        .price = Uint128::from_u64(10000ULL),
        .tif = TimeInForce::Gtc,
    };
    auto s1 = oe.new_order(ord);
    CHECK(!s1.has_value() && s1.error().code == ErrorCode::ConnectionClosed);
    auto s2 = oe.new_order(ord);
    CHECK(!s2.has_value() && s2.error().code == ErrorCode::ConnectionClosed);
    CHECK(raw_mock->tx_bytes().empty());
  }
  {
    // 8c. SBE-OE MockStream EOF: two sends fail without writing.
    auto mock = std::make_unique<MockStream>();
    auto* raw_mock = mock.get();
    auto oe = SbeOeClient::from_stream(std::move(mock));
    auto rx = oe.read_message();
    CHECK(!rx.has_value() && rx.error().code == ErrorCode::ConnectionClosed);

    const SbeNewOrder ord{
        .cl_ord_id = 1002ULL,
        .instrument = 1U,
        .side = Side::Buy,
        .qty = 1ULL,
        .ord_type = OrdType::Limit,
        .price = Uint128::from_u64(10000ULL),
        .tif = TimeInForce::Gtc,
    };
    auto s1 = oe.new_order(ord);
    CHECK(!s1.has_value() && s1.error().code == ErrorCode::ConnectionClosed);
    auto s2 = oe.new_order(ord);
    CHECK(!s2.has_value() && s2.error().code == ErrorCode::ConnectionClosed);
    CHECK(raw_mock->tx_bytes().empty());
  }
  {
    // 8d. Real loopback TLS server closes connection for both SBE-MD and SBE-OE:
    //     read close, then send twice without SIGPIPE.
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
      for (int i = 0; i < 2; ++i) {
        const int cfd = ::accept(listen_fd, nullptr, nullptr);
        if (cfd < 0) return;
        SSL* ssl = SSL_new(srv_ctx);
        SSL_set_fd(ssl, cfd);
        if (SSL_accept(ssl) == 1) {
          (void)SSL_shutdown(ssl);
        }
        SSL_free(ssl);
        (void)::close(cfd);
      }
    });

    TlsConfig cfg;
    cfg.verify_peer = false;
    cfg.timeout_ms = 500U;

    // SBE-MD over loopback TLS
    auto md = SbeMdClient::connect("127.0.0.1", port, cfg);
    CHECK(md.has_value());
    auto md_eof = md->read_message();
    CHECK(!md_eof.has_value() && md_eof.error().code == ErrorCode::ConnectionClosed);
    auto md_s1 = md->subscribe(1U, SubScope::All);
    CHECK(!md_s1.has_value() && md_s1.error().code == ErrorCode::ConnectionClosed);
    auto md_s2 = md->subscribe(2U, SubScope::All);
    CHECK(!md_s2.has_value() && md_s2.error().code == ErrorCode::ConnectionClosed);
    md->close();

    // SBE-OE over loopback TLS
    auto oe = SbeOeClient::connect("127.0.0.1", port, cfg);
    CHECK(oe.has_value());
    auto oe_eof = oe->read_message();
    CHECK(!oe_eof.has_value() && oe_eof.error().code == ErrorCode::ConnectionClosed);
    const SbeNewOrder ord{
        .cl_ord_id = 1003ULL,
        .instrument = 1U,
        .side = Side::Buy,
        .qty = 1ULL,
        .ord_type = OrdType::Limit,
        .price = Uint128::from_u64(10000ULL),
        .tif = TimeInForce::Gtc,
    };
    auto oe_s1 = oe->new_order(ord);
    CHECK(!oe_s1.has_value() && oe_s1.error().code == ErrorCode::ConnectionClosed);
    auto oe_s2 = oe->new_order(ord);
    CHECK(!oe_s2.has_value() && oe_s2.error().code == ErrorCode::ConnectionClosed);
    oe->close();

    server.join();
    (void)::close(listen_fd);
    SSL_CTX_free(srv_ctx);
    X509_free(cert);
    EVP_PKEY_free(pkey);
  }

  // 8. Issue #28: SBE Schema v5 hedge mode encode/decode & v4 backward compatibility
  {
    // 8a. NewOrder (101) with execInst leg bits (4=long, 8=short)
    const auto no_long = encode_sbe_new_order({
        .cl_ord_id = 3001ULL,
        .instrument = 2U,
        .side = Side::Buy,
        .qty = 5ULL,
        .ord_type = OrdType::Limit,
        .price = Uint128::from_u64(10100ULL),
        .tif = TimeInForce::Gtc,
        .exec_inst = kExecInstPostOnly,
        .position_side = PositionSide::Long,
    });
    CHECK(no_long.size() == 8U + 48U);
    CHECK(no_long[8U + 39U] == static_cast<uint8_t>(kExecInstPostOnly | kExecInstLongLeg));
    auto dec_long = decode_sbe_new_order(no_long);
    CHECK(dec_long.has_value() && dec_long->position_side == PositionSide::Long &&
          dec_long->exec_inst == static_cast<uint8_t>(kExecInstPostOnly | kExecInstLongLeg));

    const auto no_short = encode_sbe_new_order({
        .cl_ord_id = 3002ULL,
        .instrument = 2U,
        .side = Side::Sell,
        .qty = 5ULL,
        .ord_type = OrdType::Market,
        .price = Uint128::from_u64(0ULL),
        .tif = TimeInForce::Ioc,
        .exec_inst = kExecInstReduceOnly,
        .position_side = PositionSide::Short,
    });
    CHECK(no_short[8U + 39U] == static_cast<uint8_t>(kExecInstReduceOnly | kExecInstShortLeg));
    auto dec_short = decode_sbe_new_order(no_short);
    CHECK(dec_short.has_value() && dec_short->position_side == PositionSide::Short);

    // Conflicting leg bits (4 | 8) rejected on v5 decode
    auto no_bad = no_short;
    no_bad[8U + 39U] = static_cast<uint8_t>(kExecInstLongLeg | kExecInstShortLeg);
    auto dec_bad = decode_sbe_new_order(no_bad);
    CHECK(!dec_bad.has_value() && dec_bad.error().code == ErrorCode::ParseError);

    // 8b. PlaceTrigger (105) v5 blockLength=67, positionSide @66
    const auto pt_short = encode_sbe_place_trigger({
        .cl_ord_id = 3003ULL,
        .instrument = 2U,
        .side = Side::Buy,
        .qty = 5ULL,
        .source = TriggerSource::Mark,
        .op = TriggerOp::AtOrAbove,
        .level = Uint128::from_u64(10500ULL),
        .ord_type = OrdType::Market,
        .price = Uint128::from_u64(0ULL),
        .tif = TimeInForce::Gtc,
        .reduce_only = true,
        .oco = 99ULL,
        .position_side = PositionSide::Short,
    });
    auto pt_hdr = decode_sbe_header(pt_short);
    CHECK(pt_hdr && pt_hdr->block_length == 67U && pt_hdr->version == kXynthexVersion);
    CHECK(pt_short.size() == 8U + 67U && pt_short[8U + 66U] == 2U);

    // 8c. All v5 inbound reports with positionSide
    // 111 OrderAccepted (116B, @115)
    auto oa5 = make_sbe(116U, 111U, kXynthexSchemaId, 5U);
    oa5[8U + 115U] = 1U;  // Long
    auto dec_oa5 = decode_sbe_oe_message(oa5);
    CHECK(dec_oa5.has_value() &&
          std::get<SbeOrderAccepted>(*dec_oa5).position_side == PositionSide::Long);

    // 112 OrderRejected (104B, @103 + varString text)
    std::vector<uint8_t> orj5(8U + 104U + 2U + 4U, 0U);
    put_u16(orj5, 0U, 104U);
    put_u16(orj5, 2U, 112U);
    put_u16(orj5, 4U, kXynthexSchemaId);
    put_u16(orj5, 6U, 5U);
    put_u16(orj5, 8U + 99U, static_cast<uint16_t>(ReasonCode::PositionSide));
    orj5[8U + 103U] = 2U;  // Short
    put_u16(orj5, 8U + 104U, 4U);
    std::memcpy(orj5.data() + 8U + 106U, "leg!", 4U);
    auto dec_orj5 = decode_sbe_oe_message(orj5);
    CHECK(dec_orj5.has_value());
    const auto& rj5 = std::get<SbeOrderRejected>(*dec_orj5);
    CHECK(rj5.reason == 35U && rj5.position_side == PositionSide::Short && rj5.text == "leg!");

    // 113 Fill (137B, @136)
    auto fill5 = make_sbe(137U, 113U, kXynthexSchemaId, 5U);
    fill5[8U + 136U] = 1U;
    auto dec_fill5 = decode_sbe_oe_message(fill5);
    CHECK(dec_fill5.has_value() &&
          std::get<SbeFill>(*dec_fill5).position_side == PositionSide::Long);

    // 114 OrderDone (102B: reqRef @89, reqSession @97, positionSide @101)
    auto done5 = make_sbe(102U, 114U, kXynthexSchemaId, 5U);
    done5[8U + 87U] = 1U;
    done5[8U + 88U] = static_cast<uint8_t>(CancelReason::Requested);
    put_u64(done5, 8U + 89U, 77777ULL);
    put_u32(done5, 8U + 97U, 42U);
    done5[8U + 101U] = 2U;  // Short
    auto dec_done5 = decode_sbe_oe_message(done5);
    CHECK(dec_done5.has_value());
    const auto& d5 = std::get<SbeOrderDone>(*dec_done5);
    CHECK(d5.req_ref == 77777ULL && d5.req_session == 42U &&
          d5.position_side == PositionSide::Short);

    // 115 OrderReplaced (124B, @123)
    auto rep5 = make_sbe(124U, 115U, kXynthexSchemaId, 5U);
    rep5[8U + 123U] = 1U;
    auto dec_rep5 = decode_sbe_oe_message(rep5);
    CHECK(dec_rep5.has_value() &&
          std::get<SbeOrderReplaced>(*dec_rep5).position_side == PositionSide::Long);

    // 116 ReplaceRejected (104B, @103)
    auto rrj5 = make_sbe(104U, 116U, kXynthexSchemaId, 5U);
    rrj5[8U + 103U] = 2U;
    auto dec_rrj5 = decode_sbe_oe_message(rrj5);
    CHECK(dec_rrj5.has_value() &&
          std::get<SbeReplaceRejected>(*dec_rrj5).position_side == PositionSide::Short);

    // 117 CancelRejected (102B, @101)
    auto crj5 = make_sbe(102U, 117U, kXynthexSchemaId, 5U);
    crj5[8U + 101U] = 1U;
    auto dec_crj5 = decode_sbe_oe_message(crj5);
    CHECK(dec_crj5.has_value() &&
          std::get<SbeCancelRejected>(*dec_crj5).position_side == PositionSide::Long);

    // 122 AdlClose (72B, @71)
    auto adl5 = make_sbe(72U, 122U, kXynthexSchemaId, 5U);
    adl5[8U + 71U] = 2U;
    auto dec_adl5 = decode_sbe_oe_message(adl5);
    CHECK(dec_adl5.has_value() &&
          std::get<SbeAdlClose>(*dec_adl5).position_side == PositionSide::Short);

    // 125 TriggerAccepted (120B, @119)
    auto ta5 = make_sbe(120U, 125U, kXynthexSchemaId, 5U);
    ta5[8U + 119U] = 1U;
    auto dec_ta5 = decode_sbe_oe_message(ta5);
    CHECK(dec_ta5.has_value() &&
          std::get<SbeTriggerAccepted>(*dec_ta5).position_side == PositionSide::Long);

    // 126 TriggerRejected with reason 8 (TriggerReject::PositionSide)
    auto tr5 = make_sbe(54U, 126U, kXynthexSchemaId, 5U);
    tr5[8U + 53U] = static_cast<uint8_t>(TriggerReject::PositionSide);
    auto dec_tr5 = decode_sbe_oe_message(tr5);
    CHECK(dec_tr5.has_value());
    const auto& trj5 = std::get<SbeTriggerRejected>(*dec_tr5);
    CHECK(trj5.reason == 8U && trigger_reject_from_u8(trj5.reason) == TriggerReject::PositionSide);

    // 8d. SBE v4 backward compatibility (especially OrderRejected.text after 103B block!)
    std::vector<uint8_t> orj4(8U + 103U + 2U + 5U, 0U);
    put_u16(orj4, 0U, 103U);
    put_u16(orj4, 2U, 112U);
    put_u16(orj4, 4U, kXynthexSchemaId);
    put_u16(orj4, 6U, 4U);
    put_u16(orj4, 8U + 99U, 7U);
    put_u16(orj4, 8U + 103U, 5U);
    std::memcpy(orj4.data() + 8U + 105U, "v4msg", 5U);
    auto dec_orj4 = decode_sbe_oe_message(orj4);
    CHECK(dec_orj4.has_value());
    const auto& rj4 = std::get<SbeOrderRejected>(*dec_orj4);
    CHECK(rj4.reason == 7U && !rj4.position_side.has_value() && rj4.text == "v4msg");

    auto oa4 = make_sbe(115U, 111U, kXynthexSchemaId, 4U);
    auto dec_oa4 = decode_sbe_oe_message(oa4);
    CHECK(dec_oa4.has_value() && !std::get<SbeOrderAccepted>(*dec_oa4).position_side.has_value());

    auto fill4 = make_sbe(136U, 113U, kXynthexSchemaId, 4U);
    auto dec_fill4 = decode_sbe_oe_message(fill4);
    CHECK(dec_fill4.has_value() && !std::get<SbeFill>(*dec_fill4).position_side.has_value());

    auto done4 = make_sbe(89U, 114U, kXynthexSchemaId, 4U);
    auto dec_done4 = decode_sbe_oe_message(done4);
    CHECK(dec_done4.has_value());
    const auto& d4 = std::get<SbeOrderDone>(*dec_done4);
    CHECK(d4.req_ref == 0ULL && d4.req_session == 0U && !d4.position_side.has_value());

    auto adl4 = make_sbe(71U, 122U, kXynthexSchemaId, 4U);
    auto dec_adl4 = decode_sbe_oe_message(adl4);
    CHECK(dec_adl4.has_value() && !std::get<SbeAdlClose>(*dec_adl4).position_side.has_value());

    auto ta4 = make_sbe(119U, 125U, kXynthexSchemaId, 4U);
    auto dec_ta4 = decode_sbe_oe_message(ta4);
    CHECK(dec_ta4.has_value() && !std::get<SbeTriggerAccepted>(*dec_ta4).position_side.has_value());
  }

  // 9. Issue #34 (v1.2.83): SBE v6 Subscribe.orders, BookOrders (25), NewOrder & OrderAccepted displayQty
  {
    // 9a. Subscribe (id 4, blockLength = 6) with orders=false vs orders=true, Unsubscribe (id 5, blockLength = 5)
    const auto sub0 = encode_sbe_md_subscribe({10U, SubScope::Instruments, {42U}, false});
    auto h = decode_sbe_header(sub0);
    CHECK(h && h->block_length == 6U && h->template_id == 4U && h->version == 6U);
    CHECK(sub0[8U + 5U] == 0U);
    CHECK(sub0.size() == 8U + 6U + 4U + 4U);

    const auto sub1 = encode_sbe_md_subscribe({11U, SubScope::Instruments, {42U}, true});
    h = decode_sbe_header(sub1);
    CHECK(h && h->block_length == 6U && h->template_id == 4U && h->version == 6U);
    CHECK(sub1[8U + 5U] == 1U);

    const auto unsub = encode_sbe_md_unsubscribe({12U, SubScope::Instruments, {42U}});
    h = decode_sbe_header(unsub);
    CHECK(h && h->block_length == 5U && h->template_id == 5U && h->version == 6U);
    CHECK(unsub.size() == 8U + 5U + 4U + 4U);

    // SbeMdClient::subscribe with orders=true
    auto mock_md = std::make_unique<MockStream>();
    const MockStream* md_wire = mock_md.get();
    auto md = SbeMdClient::from_stream(std::move(mock_md));
    const std::array<uint32_t, 1> insts = {42U};
    CHECK(md.subscribe(20U, SubScope::Instruments, insts, true).has_value());
    CHECK(md.subscribe(21U, SubScope::All, true).has_value());
    CHECK(md_wire->tx_bytes().size() > 20U);

    // 9b. BookOrders (template 25, blockLength = 33, group blockLength = 33)
    auto bo = make_sbe(33U, 25U, kXynthexSchemaId, 6U);
    put_u64(bo, 8U + 0U, 100ULL);   // feedSeq
    put_u64(bo, 8U + 8U, 2000ULL);  // releaseT
    put_u32(bo, 8U + 16U, 42U);     // instrument
    put_u64(bo, 8U + 20U, 7ULL);    // instSeq
    put_u32(bo, 8U + 28U, 0U);      // part
    bo[8U + 32U] = 1U;              // lastPart
    // groupSizeEncoding: blockLength = 33, numInGroup = 2
    const size_t grp_off = bo.size();
    bo.resize(grp_off + 4U + 2U * 33U, 0U);
    put_u16(bo, grp_off, 33U);
    put_u16(bo, grp_off + 2U, 2U);
    const size_t e0 = grp_off + 4U;
    bo[e0 + 0U] = 0U;                 // bid
    put_u64(bo, e0 + 1U, 3001ULL);    // price.lo
    put_u64(bo, e0 + 17U, 5001ULL);   // orderId
    put_u64(bo, e0 + 25U, 2ULL);      // qty
    const size_t e1 = e0 + 33U;
    bo[e1 + 0U] = 1U;                 // ask
    put_u64(bo, e1 + 1U, 3002ULL);    // price.lo
    put_u64(bo, e1 + 17U, 5002ULL);   // orderId
    put_u64(bo, e1 + 25U, 5ULL);      // qty

    auto dec_bo = decode_sbe_md_message(bo);
    CHECK(dec_bo.has_value() && std::holds_alternative<SbeBookOrders>(*dec_bo));
    const auto& bords = std::get<SbeBookOrders>(*dec_bo);
    CHECK(bords.feed_seq == 100ULL && bords.release_t == 2000ULL && bords.instrument == 42U &&
          bords.inst_seq == 7ULL && bords.part == 0U && bords.last_part);
    CHECK(bords.orders.size() == 2U);
    CHECK(bords.orders[0].side == 0U && bords.orders[0].price == Uint128::from_u64(3001ULL) &&
          bords.orders[0].order_id == 5001ULL && bords.orders[0].qty == 2ULL);
    CHECK(bords.orders[1].side == 1U && bords.orders[1].price == Uint128::from_u64(3002ULL) &&
          bords.orders[1].order_id == 5002ULL && bords.orders[1].qty == 5ULL);

    // 9c. NewOrder (101) v6 with display_qty = 2
    const auto ice_no = encode_sbe_new_order(SbeNewOrder{
        .cl_ord_id = 13ULL,
        .instrument = 42U,
        .side = Side::Buy,
        .qty = 10ULL,
        .ord_type = OrdType::Limit,
        .price = Uint128::from_u64(3001ULL),
        .tif = TimeInForce::Gtc,
        .exec_inst = 0U,
        .position_side = PositionSide::Long,
        .display_qty = 2ULL,
    });
    auto dec_ice_no = decode_sbe_new_order(ice_no);
    CHECK(dec_ice_no.has_value());
    CHECK(dec_ice_no->cl_ord_id == 13ULL && dec_ice_no->qty == 10ULL &&
          dec_ice_no->position_side == PositionSide::Long && dec_ice_no->display_qty == 2ULL);

    // 9d. OrderAccepted (111) v6 (124B) with display_qty = 2 vs v5 (116B) backward compat
    auto oa6 = make_sbe(124U, 111U, kXynthexSchemaId, 6U);
    put_u64(oa6, 8U + 33U, 5001ULL);
    oa6[8U + 115U] = 1U;  // Long
    put_u64(oa6, 8U + 116U, 2ULL);  // displayQty = 2
    auto dec_oa6 = decode_sbe_oe_message(oa6);
    CHECK(dec_oa6.has_value() && std::holds_alternative<SbeOrderAccepted>(*dec_oa6));
    const auto& v6 = std::get<SbeOrderAccepted>(*dec_oa6);
    CHECK(v6.ord.order_id == 5001ULL && v6.position_side == PositionSide::Long &&
          v6.display_qty == 2ULL);

    auto oa5 = make_sbe(116U, 111U, kXynthexSchemaId, 5U);
    put_u64(oa5, 8U + 33U, 5002ULL);
    oa5[8U + 115U] = 2U;  // Short
    auto dec_oa5 = decode_sbe_oe_message(oa5);
    CHECK(dec_oa5.has_value() && std::holds_alternative<SbeOrderAccepted>(*dec_oa5));
    const auto& v5 = std::get<SbeOrderAccepted>(*dec_oa5);
    CHECK(v5.ord.order_id == 5002ULL && v5.position_side == PositionSide::Short &&
          v5.display_qty == 0ULL);
  }

  return 0;
}
