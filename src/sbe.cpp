// SPDX-License-Identifier: MIT

#include "xynthex/sbe.hpp"

#include <openssl/rand.h>

#include <algorithm>
#include <chrono>
#include <cstring>

namespace xynthex {
namespace {

// ============================================================================
// Little-Endian & Big-Endian Explicit Read/Write Helpers
// ============================================================================

void write_u16_le(std::vector<uint8_t>& buf, size_t offset, uint16_t v) {
  buf[offset] = static_cast<uint8_t>(v & 0xFFU);
  buf[offset + 1U] = static_cast<uint8_t>((v >> 8U) & 0xFFU);
}

void write_u32_le(std::vector<uint8_t>& buf, size_t offset, uint32_t v) {
  buf[offset] = static_cast<uint8_t>(v & 0xFFU);
  buf[offset + 1U] = static_cast<uint8_t>((v >> 8U) & 0xFFU);
  buf[offset + 2U] = static_cast<uint8_t>((v >> 16U) & 0xFFU);
  buf[offset + 3U] = static_cast<uint8_t>((v >> 24U) & 0xFFU);
}

void write_u64_le(std::vector<uint8_t>& buf, size_t offset, uint64_t v) {
  for (size_t i = 0; i < 8U; ++i) {
    buf[offset + i] = static_cast<uint8_t>((v >> (i * 8U)) & 0xFFU);
  }
}

void write_ticks128(std::vector<uint8_t>& buf, size_t offset, Uint128 v) {
  write_u64_le(buf, offset, v.lo);
  write_u64_le(buf, offset + 8U, v.hi);
}

void append_u16_le(std::vector<uint8_t>& buf, uint16_t v) {
  buf.push_back(static_cast<uint8_t>(v & 0xFFU));
  buf.push_back(static_cast<uint8_t>((v >> 8U) & 0xFFU));
}

void append_u32_le(std::vector<uint8_t>& buf, uint32_t v) {
  buf.push_back(static_cast<uint8_t>(v & 0xFFU));
  buf.push_back(static_cast<uint8_t>((v >> 8U) & 0xFFU));
  buf.push_back(static_cast<uint8_t>((v >> 16U) & 0xFFU));
  buf.push_back(static_cast<uint8_t>((v >> 24U) & 0xFFU));
}

void append_var_bytes(std::vector<uint8_t>& buf, std::span<const uint8_t> data) {
  append_u16_le(buf, static_cast<uint16_t>(data.size()));
  buf.insert(buf.end(), data.begin(), data.end());
}

void append_var_string(std::vector<uint8_t>& buf, std::string_view str) {
  append_var_bytes(
      buf, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(str.data()), str.size()));
}

std::vector<uint8_t> begin_sbe_message(uint16_t block_length, uint16_t template_id,
                                       uint16_t schema_id, uint16_t version) {
  std::vector<uint8_t> buf(kSbeHeaderSize + block_length, 0U);
  write_u16_le(buf, 0U, block_length);
  write_u16_le(buf, 2U, template_id);
  write_u16_le(buf, 4U, schema_id);
  write_u16_le(buf, 6U, version);
  return buf;
}

uint16_t read_u16_le(std::span<const uint8_t> buf, size_t off) noexcept {
  return static_cast<uint16_t>(buf[off]) |
         static_cast<uint16_t>(static_cast<uint16_t>(buf[off + 1U]) << 8U);
}

uint32_t read_u32_le(std::span<const uint8_t> buf, size_t off) noexcept {
  return static_cast<uint32_t>(buf[off]) | (static_cast<uint32_t>(buf[off + 1U]) << 8U) |
         (static_cast<uint32_t>(buf[off + 2U]) << 16U) |
         (static_cast<uint32_t>(buf[off + 3U]) << 24U);
}

uint64_t read_u64_le(std::span<const uint8_t> buf, size_t off) noexcept {
  uint64_t v = 0;
  for (size_t i = 0; i < 8U; ++i) {
    v |= static_cast<uint64_t>(buf[off + i]) << (i * 8U);
  }
  return v;
}

int64_t read_i64_le(std::span<const uint8_t> buf, size_t off) noexcept {
  return static_cast<int64_t>(read_u64_le(buf, off));
}

Uint128 read_ticks128(std::span<const uint8_t> buf, size_t off) noexcept {
  return Uint128{read_u64_le(buf, off), read_u64_le(buf, off + 8U)};
}

Int128 read_quanta128(std::span<const uint8_t> buf, size_t off) noexcept {
  return Int128{read_u64_le(buf, off), read_i64_le(buf, off + 8U)};
}

Dec128 read_dec128(std::span<const uint8_t> buf, size_t off) noexcept {
  return Dec128{read_u64_le(buf, off), read_i64_le(buf, off + 8U), buf[off + 16U]};
}

SessionUuid read_uuid(std::span<const uint8_t> buf, size_t off) noexcept {
  SessionUuid id{};
  std::copy_n(buf.begin() + static_cast<std::ptrdiff_t>(off), 16U, id.begin());
  return id;
}

std::string read_fixed_ascii(std::span<const uint8_t> buf, size_t off, size_t len) {
  size_t actual = 0;
  while (actual < len && buf[off + actual] != 0U) {
    ++actual;
  }
  return std::string(reinterpret_cast<const char*>(buf.data() + off), actual);
}

Result<std::vector<uint8_t>> read_var_bytes(std::span<const uint8_t> buf, size_t& cursor) {
  if (cursor + 2U > buf.size()) {
    return std::unexpected(Error::make(ErrorCode::BufferTooShort, "truncated varString length"));
  }
  const uint16_t len = read_u16_le(buf, cursor);
  cursor += 2U;
  if (cursor + len > buf.size()) {
    return std::unexpected(Error::make(ErrorCode::BufferTooShort, "truncated varString data"));
  }
  std::vector<uint8_t> out(buf.begin() + static_cast<std::ptrdiff_t>(cursor),
                           buf.begin() + static_cast<std::ptrdiff_t>(cursor + len));
  cursor += len;
  return out;
}

Result<std::string> read_var_string(std::span<const uint8_t> buf, size_t& cursor) {
  auto bytes = read_var_bytes(buf, cursor);
  if (!bytes) {
    return std::unexpected(bytes.error());
  }
  return std::string(reinterpret_cast<const char*>(bytes->data()), bytes->size());
}

Result<void> require_block(const SbeHeader& hdr, std::span<const uint8_t> buf,
                           uint16_t min_block) {
  if (hdr.block_length < min_block) {
    return std::unexpected(Error::make(ErrorCode::ProtocolError, "sbe blockLength smaller than expected"));
  }
  if (kSbeHeaderSize + static_cast<size_t>(hdr.block_length) > buf.size()) {
    return std::unexpected(Error::make(ErrorCode::BufferTooShort, "truncated sbe root block"));
  }
  return {};
}

SbeReportHeader read_rpt_hdr(std::span<const uint8_t> blk) noexcept {
  SbeReportHeader h;
  h.acct_seq = read_u64_le(blk, 0U);
  h.seq = read_u64_le(blk, 8U);
  h.index = read_u32_le(blk, 16U);
  h.t = read_u64_le(blk, 20U);
  h.session = read_u32_le(blk, 28U);
  h.replayed = blk[32U] != 0U;
  return h;
}

SbeOrderHeader read_ord_hdr(std::span<const uint8_t> blk) noexcept {
  SbeOrderHeader h;
  h.rpt = read_rpt_hdr(blk);
  h.order_id = read_u64_le(blk, 33U);
  h.cl_ord_id = read_u64_le(blk, 41U);
  h.instrument = read_u32_le(blk, 49U);
  h.side = blk[53U];
  h.cum_qty = read_u64_le(blk, 54U);
  h.cum_cash = read_quanta128(blk, 62U);
  h.leaves = read_u64_le(blk, 78U);
  h.status = blk[86U];
  return h;
}

uint64_t now_ns() noexcept {
  using namespace std::chrono;
  return static_cast<uint64_t>(
      duration_cast<nanoseconds>(system_clock::now().time_since_epoch()).count());
}

std::string_view fixp_negotiation_reject_known_name(uint8_t code) noexcept {
  switch (code) {
    case 0U:
      return "Credentials";
    case 1U:
      return "FlowTypeNotSupported";
    case 2U:
      return "DuplicateId";
    case 3U:
      return "Unspecified";
    default:
      return {};
  }
}

std::string_view fixp_establishment_reject_known_name(uint8_t code) noexcept {
  switch (code) {
    case 0U:
      return "Unnegotiated";
    case 1U:
      return "AlreadyEstablished";
    case 2U:
      return "SessionBlocked";
    case 3U:
      return "KeepaliveInterval";
    case 4U:
      return "Credentials";
    case 5U:
      return "Unspecified";
    default:
      return {};
  }
}

std::string format_fixp_reject(std::string_view step, std::string_view known_name, uint8_t code,
                               std::string_view reason) {
  std::string msg = "fixp ";
  msg.append(step);
  msg.append(" rejected (");
  if (!known_name.empty()) {
    msg.append(known_name);
    msg.append(", code ");
    msg.append(std::to_string(code));
  } else {
    msg.append("code ");
    msg.append(std::to_string(code));
  }
  msg.push_back(')');
  if (!reason.empty()) {
    msg.append(": ");
    msg.append(reason);
  }
  return msg;
}

Result<void> fill_rx_buffer_to(ByteStream& stream, std::vector<uint8_t>& rx_buffer, size_t needed) {
  std::array<uint8_t, 4096U> tmp{};
  while (rx_buffer.size() < needed) {
    const size_t remaining = needed - rx_buffer.size();
    const size_t want = std::min(remaining, tmp.size());
    auto n = stream.read_some(std::span<uint8_t>(tmp.data(), want));
    if (!n) {
      return std::unexpected(n.error());
    }
    if (*n == 0U) {
      return std::unexpected(Error::make(ErrorCode::ConnectionClosed, "unexpected eof on sbe stream"));
    }
    rx_buffer.insert(rx_buffer.end(), tmp.begin(), tmp.begin() + static_cast<std::ptrdiff_t>(*n));
  }
  return {};
}

}  // namespace

std::string fixp_negotiation_reject_name(uint8_t code) {
  const std::string_view known = fixp_negotiation_reject_known_name(code);
  return known.empty() ? std::to_string(code) : std::string(known);
}

std::string fixp_establishment_reject_name(uint8_t code) {
  const std::string_view known = fixp_establishment_reject_known_name(code);
  return known.empty() ? std::to_string(code) : std::string(known);
}

// ============================================================================
// Framing & Header Helpers
// ============================================================================

std::vector<uint8_t> encode_sofh_frame(std::span<const uint8_t> sbe_payload) {
  const uint32_t total_len = static_cast<uint32_t>(kSofhHeaderSize + sbe_payload.size());
  std::vector<uint8_t> out(total_len);
  out[0] = static_cast<uint8_t>((total_len >> 24U) & 0xFFU);
  out[1] = static_cast<uint8_t>((total_len >> 16U) & 0xFFU);
  out[2] = static_cast<uint8_t>((total_len >> 8U) & 0xFFU);
  out[3] = static_cast<uint8_t>(total_len & 0xFFU);
  out[4] = static_cast<uint8_t>((kSofhEncodingSbeLe >> 8U) & 0xFFU);
  out[5] = static_cast<uint8_t>(kSofhEncodingSbeLe & 0xFFU);
  if (!sbe_payload.empty()) {
    std::memcpy(out.data() + kSofhHeaderSize, sbe_payload.data(), sbe_payload.size());
  }
  return out;
}

Result<std::vector<uint8_t>> read_sofh_frame(ByteStream& stream) {
  std::array<uint8_t, kSofhHeaderSize> hdr{};
  auto ok = stream.read_exact(hdr);
  if (!ok) {
    return std::unexpected(ok.error());
  }
  const uint32_t total_len = (static_cast<uint32_t>(hdr[0]) << 24U) |
                             (static_cast<uint32_t>(hdr[1]) << 16U) |
                             (static_cast<uint32_t>(hdr[2]) << 8U) |
                             static_cast<uint32_t>(hdr[3]);
  const uint16_t encoding = static_cast<uint16_t>((static_cast<uint16_t>(hdr[4]) << 8U) | hdr[5]);

  if (encoding != kSofhEncodingSbeLe) {
    return std::unexpected(Error::make(ErrorCode::ProtocolError, "invalid SOFH encoding type"));
  }
  if (total_len < kSofhHeaderSize + kSbeHeaderSize) {
    return std::unexpected(Error::make(ErrorCode::BufferTooShort, "SOFH frame shorter than SBE header"));
  }
  if (total_len > kSbeOeMaxFrameBytes) {
    return std::unexpected(Error::make(ErrorCode::FrameTooLarge, "SOFH frame exceeds 4096 B limit"));
  }

  std::vector<uint8_t> payload(total_len - kSofhHeaderSize);
  auto body_ok = stream.read_exact(payload);
  if (!body_ok) {
    return std::unexpected(body_ok.error());
  }
  return payload;
}

std::vector<uint8_t> encode_le4_frame(std::span<const uint8_t> sbe_payload) {
  std::vector<uint8_t> out(4U + sbe_payload.size());
  write_u32_le(out, 0U, static_cast<uint32_t>(sbe_payload.size()));
  if (!sbe_payload.empty()) {
    std::memcpy(out.data() + 4U, sbe_payload.data(), sbe_payload.size());
  }
  return out;
}

Result<std::vector<uint8_t>> read_le4_frame(ByteStream& stream) {
  std::array<uint8_t, 4U> len_bytes{};
  auto ok = stream.read_exact(len_bytes);
  if (!ok) {
    return std::unexpected(ok.error());
  }
  const uint32_t len = read_u32_le(len_bytes, 0U);
  if (len < kSbeHeaderSize) {
    return std::unexpected(Error::make(ErrorCode::BufferTooShort, "SBE-MD frame shorter than header"));
  }
  if (len > kSbeMdMaxFrameBytes) {
    return std::unexpected(Error::make(ErrorCode::FrameTooLarge, "SBE-MD frame exceeds 65536 B limit"));
  }
  std::vector<uint8_t> payload(len);
  auto body_ok = stream.read_exact(payload);
  if (!body_ok) {
    return std::unexpected(body_ok.error());
  }
  return payload;
}

Result<SbeHeader> decode_sbe_header(std::span<const uint8_t> buf) {
  if (buf.size() < kSbeHeaderSize) {
    return std::unexpected(Error::make(ErrorCode::BufferTooShort, "buffer smaller than 8B SBE header"));
  }
  return SbeHeader{
      .block_length = read_u16_le(buf, 0U),
      .template_id = read_u16_le(buf, 2U),
      .schema_id = read_u16_le(buf, 4U),
      .version = read_u16_le(buf, 6U),
  };
}

// ============================================================================
// FIXP Session Encoding / Decoding (Schema 2748, Version 0)
// ============================================================================

std::vector<uint8_t> encode_fixp_negotiate(const FixpNegotiate& msg) {
  auto buf = begin_sbe_message(25U, 1U, kFixpSchemaId, kFixpVersion);
  std::copy(msg.session_id.begin(), msg.session_id.end(), buf.begin() + kSbeHeaderSize);
  write_u64_le(buf, kSbeHeaderSize + 16U, msg.timestamp);
  buf[kSbeHeaderSize + 24U] = msg.client_flow;
  append_var_bytes(buf, msg.credentials);
  return buf;
}

std::vector<uint8_t> encode_fixp_establish(const FixpEstablish& msg) {
  auto buf = begin_sbe_message(36U, 5U, kFixpSchemaId, kFixpVersion);
  std::copy(msg.session_id.begin(), msg.session_id.end(), buf.begin() + kSbeHeaderSize);
  write_u64_le(buf, kSbeHeaderSize + 16U, msg.timestamp);
  write_u32_le(buf, kSbeHeaderSize + 24U, msg.keepalive_interval);
  write_u64_le(buf, kSbeHeaderSize + 28U, msg.next_seq_no);
  append_var_bytes(buf, msg.credentials);
  return buf;
}

std::vector<uint8_t> encode_fixp_sequence(const FixpSequence& msg) {
  auto buf = begin_sbe_message(8U, 8U, kFixpSchemaId, kFixpVersion);
  write_u64_le(buf, kSbeHeaderSize, msg.next_seq_no);
  return buf;
}

std::vector<uint8_t> encode_fixp_context(const FixpContext& msg) {
  auto buf = begin_sbe_message(24U, 9U, kFixpSchemaId, kFixpVersion);
  std::copy(msg.session_id.begin(), msg.session_id.end(), buf.begin() + kSbeHeaderSize);
  write_u64_le(buf, kSbeHeaderSize + 16U, msg.next_seq_no);
  return buf;
}

std::vector<uint8_t> encode_fixp_unsequenced_heartbeat() {
  return begin_sbe_message(0U, 10U, kFixpSchemaId, kFixpVersion);
}

std::vector<uint8_t> encode_fixp_retransmit_request(const FixpRetransmitRequest& msg) {
  auto buf = begin_sbe_message(36U, 11U, kFixpSchemaId, kFixpVersion);
  std::copy(msg.session_id.begin(), msg.session_id.end(), buf.begin() + kSbeHeaderSize);
  write_u64_le(buf, kSbeHeaderSize + 16U, msg.timestamp);
  write_u64_le(buf, kSbeHeaderSize + 24U, msg.from_seq_no);
  write_u32_le(buf, kSbeHeaderSize + 32U, msg.count);
  return buf;
}

std::vector<uint8_t> encode_fixp_terminate(const FixpTerminate& msg) {
  auto buf = begin_sbe_message(17U, 14U, kFixpSchemaId, kFixpVersion);
  std::copy(msg.session_id.begin(), msg.session_id.end(), buf.begin() + kSbeHeaderSize);
  buf[kSbeHeaderSize + 16U] = msg.code;
  append_var_string(buf, msg.reason);
  return buf;
}

std::vector<uint8_t> encode_fixp_finished_sending(const FixpFinishedSending& msg) {
  auto buf = begin_sbe_message(24U, 15U, kFixpSchemaId, kFixpVersion);
  std::copy(msg.session_id.begin(), msg.session_id.end(), buf.begin() + kSbeHeaderSize);
  write_u64_le(buf, kSbeHeaderSize + 16U, msg.last_seq_no);
  return buf;
}

std::vector<uint8_t> encode_fixp_finished_receiving(const FixpFinishedReceiving& msg) {
  auto buf = begin_sbe_message(16U, 16U, kFixpSchemaId, kFixpVersion);
  std::copy(msg.session_id.begin(), msg.session_id.end(), buf.begin() + kSbeHeaderSize);
  return buf;
}

Result<FixpMessage> decode_fixp_message(std::span<const uint8_t> sbe_bytes) {
  auto hdr = decode_sbe_header(sbe_bytes);
  if (!hdr) {
    return std::unexpected(hdr.error());
  }
  if (hdr->schema_id != kFixpSchemaId) {
    return std::unexpected(Error::make(ErrorCode::ProtocolError, "unexpected FIXP schema id"));
  }
  size_t cursor = kSbeHeaderSize + static_cast<size_t>(hdr->block_length);
  if (cursor > sbe_bytes.size()) {
    return std::unexpected(Error::make(ErrorCode::BufferTooShort, "truncated FIXP block"));
  }
  const auto blk = sbe_bytes.subspan(kSbeHeaderSize, hdr->block_length);

  switch (hdr->template_id) {
    case 1U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 25U); !ok) return std::unexpected(ok.error());
      auto creds = read_var_bytes(sbe_bytes, cursor);
      if (!creds) return std::unexpected(creds.error());
      return FixpNegotiate{read_uuid(blk, 0U), read_u64_le(blk, 16U), blk[24U], std::move(*creds)};
    }
    case 2U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 25U); !ok) return std::unexpected(ok.error());
      auto creds = read_var_bytes(sbe_bytes, cursor);
      if (!creds) return std::unexpected(creds.error());
      return FixpNegotiationResponse{read_uuid(blk, 0U), read_u64_le(blk, 16U), blk[24U],
                                     std::move(*creds)};
    }
    case 3U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 25U); !ok) return std::unexpected(ok.error());
      auto reason = read_var_string(sbe_bytes, cursor);
      if (!reason) return std::unexpected(reason.error());
      return FixpNegotiationReject{read_uuid(blk, 0U), read_u64_le(blk, 16U), blk[24U],
                                   std::move(*reason)};
    }
    case 5U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 36U); !ok) return std::unexpected(ok.error());
      auto creds = read_var_bytes(sbe_bytes, cursor);
      if (!creds) return std::unexpected(creds.error());
      return FixpEstablish{read_uuid(blk, 0U), read_u64_le(blk, 16U), read_u32_le(blk, 24U),
                           read_u64_le(blk, 28U), std::move(*creds)};
    }
    case 6U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 36U); !ok) return std::unexpected(ok.error());
      return FixpEstablishmentAck{read_uuid(blk, 0U), read_u64_le(blk, 16U), read_u32_le(blk, 24U),
                                  read_u64_le(blk, 28U)};
    }
    case 7U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 25U); !ok) return std::unexpected(ok.error());
      auto reason = read_var_string(sbe_bytes, cursor);
      if (!reason) return std::unexpected(reason.error());
      return FixpEstablishmentReject{read_uuid(blk, 0U), read_u64_le(blk, 16U), blk[24U],
                                     std::move(*reason)};
    }
    case 8U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 8U); !ok) return std::unexpected(ok.error());
      return FixpSequence{read_u64_le(blk, 0U)};
    }
    case 9U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 24U); !ok) return std::unexpected(ok.error());
      return FixpContext{read_uuid(blk, 0U), read_u64_le(blk, 16U)};
    }
    case 10U:
      return FixpUnsequencedHeartbeat{};
    case 11U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 36U); !ok) return std::unexpected(ok.error());
      return FixpRetransmitRequest{read_uuid(blk, 0U), read_u64_le(blk, 16U), read_u64_le(blk, 24U),
                                   read_u32_le(blk, 32U)};
    }
    case 12U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 36U); !ok) return std::unexpected(ok.error());
      return FixpRetransmission{read_uuid(blk, 0U), read_u64_le(blk, 16U), read_u64_le(blk, 24U),
                                read_u32_le(blk, 32U)};
    }
    case 13U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 25U); !ok) return std::unexpected(ok.error());
      auto reason = read_var_string(sbe_bytes, cursor);
      if (!reason) return std::unexpected(reason.error());
      return FixpRetransmitReject{read_uuid(blk, 0U), read_u64_le(blk, 16U), blk[24U],
                                  std::move(*reason)};
    }
    case 14U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 17U); !ok) return std::unexpected(ok.error());
      auto reason = read_var_string(sbe_bytes, cursor);
      if (!reason) return std::unexpected(reason.error());
      return FixpTerminate{read_uuid(blk, 0U), blk[16U], std::move(*reason)};
    }
    case 15U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 24U); !ok) return std::unexpected(ok.error());
      return FixpFinishedSending{read_uuid(blk, 0U), read_u64_le(blk, 16U)};
    }
    case 16U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 16U); !ok) return std::unexpected(ok.error());
      return FixpFinishedReceiving{read_uuid(blk, 0U)};
    }
    case 17U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 12U); !ok) return std::unexpected(ok.error());
      return FixpApplied{read_u64_le(blk, 0U), read_u32_le(blk, 8U)};
    }
    case 18U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 12U); !ok) return std::unexpected(ok.error());
      return FixpNotApplied{read_u64_le(blk, 0U), read_u32_le(blk, 8U)};
    }
    default:
      return std::unexpected(Error::make(ErrorCode::Unsupported, "unknown FIXP template id"));
  }
}

// ============================================================================
// SBE-MD Encoding / Decoding (Schema 22617, Version 6, IDs 1..25)
// ============================================================================

std::vector<uint8_t> encode_sbe_md_logon(std::string_view token) {
  auto buf = begin_sbe_message(0U, 1U, kXynthexSchemaId, kXynthexVersion);
  append_var_string(buf, token);
  return buf;
}

namespace {

uint8_t sbe_wire_scope(SubScope scope) noexcept {
  switch (scope) {
    case SubScope::Instruments:
      return 0U;
    case SubScope::All:
      return 1U;
    case SubScope::Reference:
      return 2U;
    case SubScope::Definitions:
      return 3U;
    case SubScope::Account:
      return 0xFFU;
  }
  return 0xFFU;
}

uint8_t sbe_wire_side(Side side) noexcept {
  switch (side) {
    case Side::Buy:
      return 0U;
    case Side::Sell:
      return 1U;
  }
  return 0xFFU;
}

uint8_t sbe_wire_ord_type(OrdType ord_type) noexcept {
  switch (ord_type) {
    case OrdType::Limit:
      return 0U;
    case OrdType::Market:
      return 1U;
  }
  return 0xFFU;
}

uint8_t sbe_wire_tif(TimeInForce tif) noexcept {
  switch (tif) {
    case TimeInForce::None:
    case TimeInForce::Gtc:
      return 0U;
    case TimeInForce::Ioc:
      return 1U;
    case TimeInForce::Fok:
      return 2U;
  }
  return 0xFFU;
}

uint8_t sbe_wire_cancel_by(CancelBy by) noexcept {
  switch (by) {
    case CancelBy::OrderId:
      return 0U;
    case CancelBy::ClOrdId:
      return 1U;
  }
  return 0xFFU;
}

uint8_t sbe_wire_trigger_source(TriggerSource src) noexcept {
  switch (src) {
    case TriggerSource::Last:
      return 0U;
    case TriggerSource::Mark:
      return 1U;
    case TriggerSource::Index:
      return 2U;
  }
  return 0xFFU;
}

uint8_t sbe_wire_trigger_op(TriggerOp op) noexcept {
  switch (op) {
    case TriggerOp::AtOrAbove:
      return 0U;
    case TriggerOp::AtOrBelow:
      return 1U;
  }
  return 0xFFU;
}

Result<std::vector<SbeBookLevel>> decode_book_levels(std::span<const uint8_t> buf, size_t& cursor) {
  if (cursor + 4U > buf.size()) {
    return std::unexpected(Error::make(ErrorCode::BufferTooShort, "truncated book levels group header"));
  }
  const uint16_t grp_blk = read_u16_le(buf, cursor);
  const uint16_t count = read_u16_le(buf, cursor + 2U);
  cursor += 4U;
  if (grp_blk < 25U) {
    return std::unexpected(Error::make(ErrorCode::ProtocolError, "book level blockLength < 25"));
  }
  const size_t total = static_cast<size_t>(grp_blk) * static_cast<size_t>(count);
  if (cursor + total > buf.size()) {
    return std::unexpected(Error::make(ErrorCode::BufferTooShort, "truncated book levels entries"));
  }
  std::vector<SbeBookLevel> levels;
  levels.reserve(count);
  for (uint16_t i = 0; i < count; ++i) {
    const auto entry = buf.subspan(cursor, grp_blk);
    levels.push_back(SbeBookLevel{
        .side = entry[0U],
        .price = read_ticks128(entry, 1U),
        .qty = read_u64_le(entry, 17U),
    });
    cursor += grp_blk;
  }
  return levels;
}
Result<std::vector<SbeBookOrder>> decode_book_orders(std::span<const uint8_t> buf, size_t& cursor) {
  if (cursor + 4U > buf.size()) {
    return std::unexpected(Error::make(ErrorCode::BufferTooShort, "truncated book orders group header"));
  }
  const uint16_t grp_blk = read_u16_le(buf, cursor);
  const uint16_t count = read_u16_le(buf, cursor + 2U);
  cursor += 4U;
  if (grp_blk < 33U) {
    return std::unexpected(Error::make(ErrorCode::ProtocolError, "book order blockLength < 33"));
  }
  const size_t total = static_cast<size_t>(grp_blk) * static_cast<size_t>(count);
  if (cursor + total > buf.size()) {
    return std::unexpected(Error::make(ErrorCode::BufferTooShort, "truncated book orders entries"));
  }
  std::vector<SbeBookOrder> orders;
  orders.reserve(count);
  for (uint16_t i = 0; i < count; ++i) {
    const auto entry = buf.subspan(cursor, grp_blk);
    orders.push_back(SbeBookOrder{
        .side = entry[0U],
        .price = read_ticks128(entry, 1U),
        .order_id = read_u64_le(entry, 17U),
        .qty = read_u64_le(entry, 25U),
    });
    cursor += grp_blk;
  }
  return orders;
}
}  // namespace

std::vector<uint8_t> encode_sbe_md_subscribe(const SbeMdSubscribe& msg) {
  auto buf = begin_sbe_message(6U, 4U, kXynthexSchemaId, kXynthexVersion);
  write_u32_le(buf, kSbeHeaderSize + 0U, msg.request_id);
  buf[kSbeHeaderSize + 4U] = sbe_wire_scope(msg.scope);
  buf[kSbeHeaderSize + 5U] = msg.orders ? 1U : 0U;
  append_u16_le(buf, 4U);  // group blockLength
  append_u16_le(buf, static_cast<uint16_t>(msg.instruments.size()));
  for (uint32_t inst : msg.instruments) {
    append_u32_le(buf, inst);
  }
  return buf;
}

std::vector<uint8_t> encode_sbe_md_unsubscribe(const SbeMdSubscribe& msg) {
  auto buf = begin_sbe_message(5U, 5U, kXynthexSchemaId, kXynthexVersion);
  write_u32_le(buf, kSbeHeaderSize + 0U, msg.request_id);
  buf[kSbeHeaderSize + 4U] = sbe_wire_scope(msg.scope);
  append_u16_le(buf, 4U);  // group blockLength
  append_u16_le(buf, static_cast<uint16_t>(msg.instruments.size()));
  for (uint32_t inst : msg.instruments) {
    append_u32_le(buf, inst);
  }
  return buf;
}

Result<SbeMdMessage> decode_sbe_md_message(std::span<const uint8_t> sbe_bytes) {
  auto hdr = decode_sbe_header(sbe_bytes);
  if (!hdr) return std::unexpected(hdr.error());
  if (hdr->schema_id != kXynthexSchemaId) {
    return std::unexpected(Error::make(ErrorCode::ProtocolError, "unexpected SBE-MD schema id"));
  }
  size_t cursor = kSbeHeaderSize + static_cast<size_t>(hdr->block_length);
  if (cursor > sbe_bytes.size()) {
    return std::unexpected(Error::make(ErrorCode::BufferTooShort, "truncated SBE-MD root block"));
  }
  const auto blk = sbe_bytes.subspan(kSbeHeaderSize, hdr->block_length);

  switch (hdr->template_id) {
    case 2U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 37U); !ok) return std::unexpected(ok.error());
      return SbeMdLogonAck{
          .feed = read_u32_le(blk, 0U),
          .protocol_version = read_u32_le(blk, 4U),
          .heartbeat_ms = read_u32_le(blk, 8U),
          .snapshot_part_levels = read_u32_le(blk, 12U),
          .cash_decimals = read_u32_le(blk, 16U),
          .xyz_quantum = read_dec128(blk, 20U),
      };
    }
    case 3U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 2U); !ok) return std::unexpected(ok.error());
      return SbeMdLogonReject{read_u16_le(blk, 0U)};
    }
    case 6U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 4U); !ok) return std::unexpected(ok.error());
      return SbeMdSubscribeAck{read_u32_le(blk, 0U)};
    }
    case 7U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 10U); !ok) return std::unexpected(ok.error());
      return SbeMdSubscribeReject{read_u32_le(blk, 0U), read_u16_le(blk, 4U), read_u32_le(blk, 6U)};
    }
    case 8U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 199U); !ok) return std::unexpected(ok.error());
      return SbeInstrumentDefinition{
          .feed_seq = read_u64_le(blk, 0U),
          .release_t = read_u64_le(blk, 8U),
          .def_seq = read_u64_le(blk, 16U),
          .event_t = read_u64_le(blk, 24U),
          .instrument = read_u32_le(blk, 32U),
          .symbol = read_fixed_ascii(blk, 36U, 32U),
          .kind = blk[68U],
          .underlying = read_fixed_ascii(blk, 69U, 8U),
          .quote = read_fixed_ascii(blk, 77U, 8U),
          .settlement = read_fixed_ascii(blk, 85U, 8U),
          .contract_size = read_dec128(blk, 93U),
          .tick = read_dec128(blk, 110U),
          .lot = read_dec128(blk, 127U),
          .min_qty = read_u64_le(blk, 144U),
          .max_qty = read_u64_le(blk, 152U),
          .fee_schedule = read_u32_le(blk, 160U),
          .expiry = read_u64_le(blk, 164U),
          .listing_time = read_u64_le(blk, 172U),
          .strike = read_dec128(blk, 180U),
          .put_call = blk[197U],
          .status = blk[198U],
      };
    }
    case 9U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 37U); !ok) return std::unexpected(ok.error());
      return SbeInstrumentStatus{
          .feed_seq = read_u64_le(blk, 0U),
          .release_t = read_u64_le(blk, 8U),
          .def_seq = read_u64_le(blk, 16U),
          .event_t = read_u64_le(blk, 24U),
          .instrument = read_u32_le(blk, 32U),
          .status = blk[36U],
      };
    }
    case 10U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 33U); !ok) return std::unexpected(ok.error());
      auto levels = decode_book_levels(sbe_bytes, cursor);
      if (!levels) return std::unexpected(levels.error());
      return SbeBookSnapshot{
          .feed_seq = read_u64_le(blk, 0U),
          .release_t = read_u64_le(blk, 8U),
          .instrument = read_u32_le(blk, 16U),
          .inst_seq = read_u64_le(blk, 20U),
          .part = read_u32_le(blk, 28U),
          .last_part = blk[32U] != 0U,
          .levels = std::move(*levels),
      };
    }
    case 11U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 33U); !ok) return std::unexpected(ok.error());
      auto levels = decode_book_levels(sbe_bytes, cursor);
      if (!levels) return std::unexpected(levels.error());
      return SbeBookDelta{
          .feed_seq = read_u64_le(blk, 0U),
          .release_t = read_u64_le(blk, 8U),
          .instrument = read_u32_le(blk, 16U),
          .inst_seq = read_u64_le(blk, 20U),
          .part = read_u32_le(blk, 28U),
          .last_part = blk[32U] != 0U,
          .levels = std::move(*levels),
      };
    }
    case 12U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 69U); !ok) return std::unexpected(ok.error());
      return SbeTrade{
          .feed_seq = read_u64_le(blk, 0U),
          .release_t = read_u64_le(blk, 8U),
          .instrument = read_u32_le(blk, 16U),
          .inst_seq = read_u64_le(blk, 20U),
          .event_t = read_u64_le(blk, 28U),
          .trade_id = read_u64_le(blk, 36U),
          .price = read_ticks128(blk, 44U),
          .qty = read_u64_le(blk, 60U),
          .taker_side = blk[68U],
      };
    }
    case 13U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 53U); !ok) return std::unexpected(ok.error());
      SbeMark m{
          .feed_seq = read_u64_le(blk, 0U),
          .release_t = read_u64_le(blk, 8U),
          .instrument = read_u32_le(blk, 16U),
          .inst_seq = read_u64_le(blk, 20U),
          .event_t = read_u64_le(blk, 28U),
          .value = read_dec128(blk, 36U),
          .has_open_interest = false,
          .open_interest = 0,
      };
      if (hdr->block_length >= 62U) {
        m.has_open_interest = blk[53U] != 0U;
        m.open_interest = read_u64_le(blk, 54U);
      }
      return m;
    }
    case 14U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 104U); !ok) return std::unexpected(ok.error());
      return SbeFundingRate{
          .feed_seq = read_u64_le(blk, 0U),
          .release_t = read_u64_le(blk, 8U),
          .instrument = read_u32_le(blk, 16U),
          .inst_seq = read_u64_le(blk, 20U),
          .event_t = read_u64_le(blk, 28U),
          .rate = read_dec128(blk, 36U),
          .premium = read_dec128(blk, 53U),
          .interest = read_dec128(blk, 70U),
          .mark = read_dec128(blk, 87U),
      };
    }
    case 15U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 50U); !ok) return std::unexpected(ok.error());
      return SbeIndexValue{
          .feed_seq = read_u64_le(blk, 0U),
          .release_t = read_u64_le(blk, 8U),
          .ref_seq = read_u64_le(blk, 16U),
          .event_t = read_u64_le(blk, 24U),
          .value = read_dec128(blk, 32U),
          .stale = blk[49U] != 0U,
      };
    }
    case 16U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 57U); !ok) return std::unexpected(ok.error());
      return SbeOptionForward{
          .feed_seq = read_u64_le(blk, 0U),
          .release_t = read_u64_le(blk, 8U),
          .ref_seq = read_u64_le(blk, 16U),
          .event_t = read_u64_le(blk, 24U),
          .expiry = read_u64_le(blk, 32U),
          .value = read_dec128(blk, 40U),
      };
    }
    case 17U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 65U); !ok) return std::unexpected(ok.error());
      return SbeFixing{
          .feed_seq = read_u64_le(blk, 0U),
          .release_t = read_u64_le(blk, 8U),
          .ref_seq = read_u64_le(blk, 16U),
          .event_t = read_u64_le(blk, 24U),
          .expiry = read_u64_le(blk, 32U),
          .k = read_u64_le(blk, 40U),
          .value = read_dec128(blk, 48U),
      };
    }
    case 18U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 57U); !ok) return std::unexpected(ok.error());
      return SbeSettlement{
          .feed_seq = read_u64_le(blk, 0U),
          .release_t = read_u64_le(blk, 8U),
          .ref_seq = read_u64_le(blk, 16U),
          .event_t = read_u64_le(blk, 24U),
          .expiry = read_u64_le(blk, 32U),
          .price = read_dec128(blk, 40U),
      };
    }
    case 19U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 51U); !ok) return std::unexpected(ok.error());
      SbeRefSnapshot snap{
          .feed_seq = read_u64_le(blk, 0U),
          .release_t = read_u64_le(blk, 8U),
          .ref_seq = read_u64_le(blk, 16U),
          .index_event_t = read_u64_le(blk, 24U),
          .index_value = read_dec128(blk, 32U),
          .index_stale = blk[49U] != 0U,
          .has_index = blk[50U] != 0U,
          .forwards = {},
          .fixings = {},
      };
      if (cursor + 4U > sbe_bytes.size()) {
        return std::unexpected(Error::make(ErrorCode::BufferTooShort, "truncated forwards group"));
      }
      const uint16_t fwd_blk = read_u16_le(sbe_bytes, cursor);
      const uint16_t fwd_cnt = read_u16_le(sbe_bytes, cursor + 2U);
      cursor += 4U;
      if (fwd_blk < 33U || cursor + static_cast<size_t>(fwd_blk) * fwd_cnt > sbe_bytes.size()) {
        return std::unexpected(Error::make(ErrorCode::BufferTooShort, "truncated forwards entries"));
      }
      for (uint16_t i = 0; i < fwd_cnt; ++i) {
        const auto e = sbe_bytes.subspan(cursor, fwd_blk);
        snap.forwards.push_back(SbeRefForward{read_u64_le(e, 0U), read_u64_le(e, 8U), read_dec128(e, 16U)});
        cursor += fwd_blk;
      }
      if (cursor + 4U > sbe_bytes.size()) {
        return std::unexpected(Error::make(ErrorCode::BufferTooShort, "truncated fixings group"));
      }
      const uint16_t fix_blk = read_u16_le(sbe_bytes, cursor);
      const uint16_t fix_cnt = read_u16_le(sbe_bytes, cursor + 2U);
      cursor += 4U;
      if (fix_blk < 33U || cursor + static_cast<size_t>(fix_blk) * fix_cnt > sbe_bytes.size()) {
        return std::unexpected(Error::make(ErrorCode::BufferTooShort, "truncated fixings entries"));
      }
      for (uint16_t i = 0; i < fix_cnt; ++i) {
        const auto e = sbe_bytes.subspan(cursor, fix_blk);
        snap.fixings.push_back(SbeRefFixing{read_u64_le(e, 0U), read_u64_le(e, 8U), read_dec128(e, 16U)});
        cursor += fix_blk;
      }
      return snap;
    }
    case 20U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 16U); !ok) return std::unexpected(ok.error());
      return SbeReleaseEnd{read_u64_le(blk, 0U), read_u64_le(blk, 8U)};
    }
    case 21U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 16U); !ok) return std::unexpected(ok.error());
      return SbeHeartbeat{read_u64_le(blk, 0U), read_u64_le(blk, 8U)};
    }
    case 22U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 34U); !ok) return std::unexpected(ok.error());
      return SbeRunStatus{
          .k = read_dec128(blk, 0U),
          .lag_ns = read_u64_le(blk, 17U),
          .late_count = read_u64_le(blk, 25U),
          .sealed = blk[33U] != 0U,
      };
    }
    case 23U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 8U); !ok) return std::unexpected(ok.error());
      return SbeRunEnded{read_u64_le(blk, 0U)};
    }
    case 24U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 12U); !ok) return std::unexpected(ok.error());
      return SbeDefinitionsEnd{read_u32_le(blk, 0U), read_u64_le(blk, 4U)};
    }
    case 25U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 33U); !ok) return std::unexpected(ok.error());
      auto orders = decode_book_orders(sbe_bytes, cursor);
      if (!orders) return std::unexpected(orders.error());
      return SbeBookOrders{
          .feed_seq = read_u64_le(blk, 0U),
          .release_t = read_u64_le(blk, 8U),
          .instrument = read_u32_le(blk, 16U),
          .inst_seq = read_u64_le(blk, 20U),
          .part = read_u32_le(blk, 28U),
          .last_part = blk[32U] != 0U,
          .orders = std::move(*orders),
      };
    }
    default:
      return std::unexpected(Error::make(ErrorCode::Unsupported, "unknown SBE-MD template id"));
  }
}

// ============================================================================
// SBE-OE Encoding / Decoding (Schema 22617, Version 6, IDs 100..130)
// ============================================================================

namespace {

Result<std::optional<PositionSide>> decode_v5_position_side(const SbeHeader& hdr,
                                                            std::span<const uint8_t> blk,
                                                            size_t offset) {
  if (hdr.version < 5U || hdr.block_length <= offset) {
    return std::nullopt;
  }
  return position_side_from_sbe(blk[offset]);
}

}  // namespace

std::vector<uint8_t> encode_sbe_credentials(const SbeCredentials& msg) {
  auto buf = begin_sbe_message(5U, 100U, kXynthexSchemaId, kXynthexVersion);
  write_u32_le(buf, kSbeHeaderSize + 0U, msg.account);
  buf[kSbeHeaderSize + 4U] = static_cast<uint8_t>(msg.cod);
  append_var_string(buf, msg.secret);
  return buf;
}

std::vector<uint8_t> encode_sbe_new_order(const SbeNewOrder& msg) {
  auto buf = begin_sbe_message(48U, 101U, kXynthexSchemaId, kXynthexVersion);
  write_u64_le(buf, kSbeHeaderSize + 0U, msg.cl_ord_id);
  write_u32_le(buf, kSbeHeaderSize + 8U, msg.instrument);
  buf[kSbeHeaderSize + 12U] = sbe_wire_side(msg.side);
  write_u64_le(buf, kSbeHeaderSize + 13U, msg.qty);
  buf[kSbeHeaderSize + 21U] = sbe_wire_ord_type(msg.ord_type);
  write_ticks128(buf, kSbeHeaderSize + 22U, msg.price);
  buf[kSbeHeaderSize + 38U] = sbe_wire_tif(msg.tif);
  const uint8_t exec_inst =
      static_cast<uint8_t>(msg.exec_inst | position_side_to_exec_inst(msg.position_side));
  buf[kSbeHeaderSize + 39U] = exec_inst;
  write_u64_le(buf, kSbeHeaderSize + 40U, msg.display_qty);
  return buf;
}

Result<SbeNewOrder> decode_sbe_new_order(std::span<const uint8_t> sbe_bytes) {
  auto hdr = decode_sbe_header(sbe_bytes);
  if (!hdr) return std::unexpected(hdr.error());
  if (hdr->schema_id != kXynthexSchemaId || hdr->template_id != 101U) {
    return std::unexpected(Error::make(ErrorCode::ProtocolError, "expected SBE NewOrder (101)"));
  }
  if (auto ok = require_block(*hdr, sbe_bytes, 39U); !ok) return std::unexpected(ok.error());
  const auto blk = sbe_bytes.subspan(kSbeHeaderSize, hdr->block_length);

  Side side = Side::Buy;
  if (blk[12U] == 0U) {
    side = Side::Buy;
  } else if (blk[12U] == 1U) {
    side = Side::Sell;
  } else {
    return std::unexpected(Error::make(ErrorCode::ParseError, "invalid SBE NewOrder side"));
  }

  OrdType ord_type = OrdType::Limit;
  if (blk[21U] == 0U) {
    ord_type = OrdType::Limit;
  } else if (blk[21U] == 1U) {
    ord_type = OrdType::Market;
  } else {
    return std::unexpected(Error::make(ErrorCode::ParseError, "invalid SBE NewOrder ordType"));
  }

  TimeInForce tif = TimeInForce::Gtc;
  if (blk[38U] == 0U) {
    tif = TimeInForce::Gtc;
  } else if (blk[38U] == 1U) {
    tif = TimeInForce::Ioc;
  } else if (blk[38U] == 2U) {
    tif = TimeInForce::Fok;
  } else {
    return std::unexpected(Error::make(ErrorCode::ParseError, "invalid SBE NewOrder tif"));
  }

  const uint8_t exec_inst = hdr->block_length >= 40U ? blk[39U] : uint8_t{0U};
  std::optional<PositionSide> pos_side;
  if (hdr->version >= 5U && hdr->block_length >= 40U) {
    auto ps = position_side_from_exec_inst(exec_inst);
    if (!ps) return std::unexpected(ps.error());
    pos_side = *ps;
  }
  const uint64_t display_qty =
      (hdr->version >= 6U && hdr->block_length >= 48U) ? read_u64_le(blk, 40U) : 0ULL;

  return SbeNewOrder{
      .cl_ord_id = read_u64_le(blk, 0U),
      .instrument = read_u32_le(blk, 8U),
      .side = side,
      .qty = read_u64_le(blk, 13U),
      .ord_type = ord_type,
      .price = read_ticks128(blk, 22U),
      .tif = tif,
      .exec_inst = exec_inst,
      .position_side = pos_side,
      .display_qty = display_qty,
  };
}

std::vector<uint8_t> encode_sbe_cancel_order(const SbeCancelOrder& msg) {
  auto buf = begin_sbe_message(17U, 102U, kXynthexSchemaId, kXynthexVersion);
  buf[kSbeHeaderSize + 0U] = sbe_wire_cancel_by(msg.by);
  write_u64_le(buf, kSbeHeaderSize + 1U, msg.order_id);
  write_u64_le(buf, kSbeHeaderSize + 9U, msg.cl_ord_id);
  return buf;
}

std::vector<uint8_t> encode_sbe_replace_order(const SbeReplaceOrder& msg) {
  auto buf = begin_sbe_message(41U, 103U, kXynthexSchemaId, kXynthexVersion);
  buf[kSbeHeaderSize + 0U] = sbe_wire_cancel_by(msg.by);
  write_u64_le(buf, kSbeHeaderSize + 1U, msg.order_id);
  write_u64_le(buf, kSbeHeaderSize + 9U, msg.cl_ord_id);
  write_ticks128(buf, kSbeHeaderSize + 17U, msg.price);
  write_u64_le(buf, kSbeHeaderSize + 33U, msg.qty);
  return buf;
}

std::vector<uint8_t> encode_sbe_report_replay_request(uint64_t from) {
  auto buf = begin_sbe_message(8U, 104U, kXynthexSchemaId, kXynthexVersion);
  write_u64_le(buf, kSbeHeaderSize + 0U, from);
  return buf;
}

std::vector<uint8_t> encode_sbe_place_trigger(const SbePlaceTrigger& msg) {
  auto buf = begin_sbe_message(67U, 105U, kXynthexSchemaId, kXynthexVersion);
  write_u64_le(buf, kSbeHeaderSize + 0U, msg.cl_ord_id);
  write_u32_le(buf, kSbeHeaderSize + 8U, msg.instrument);
  buf[kSbeHeaderSize + 12U] = sbe_wire_side(msg.side);
  write_u64_le(buf, kSbeHeaderSize + 13U, msg.qty);
  buf[kSbeHeaderSize + 21U] = sbe_wire_trigger_source(msg.source);
  buf[kSbeHeaderSize + 22U] = sbe_wire_trigger_op(msg.op);
  write_ticks128(buf, kSbeHeaderSize + 23U, msg.level);
  buf[kSbeHeaderSize + 39U] = sbe_wire_ord_type(msg.ord_type);
  write_ticks128(buf, kSbeHeaderSize + 40U, msg.price);
  buf[kSbeHeaderSize + 56U] = sbe_wire_tif(msg.tif);
  buf[kSbeHeaderSize + 57U] = msg.reduce_only ? 1U : 0U;
  write_u64_le(buf, kSbeHeaderSize + 58U, msg.oco);
  buf[kSbeHeaderSize + 66U] = position_side_to_sbe(msg.position_side);
  return buf;
}

std::vector<uint8_t> encode_sbe_cancel_trigger(uint64_t cl_ord_id) {
  auto buf = begin_sbe_message(8U, 106U, kXynthexSchemaId, kXynthexVersion);
  write_u64_le(buf, kSbeHeaderSize + 0U, cl_ord_id);
  return buf;
}

std::vector<uint8_t> encode_sbe_mass_cancel(const SbeMassCancel& msg) {
  auto buf = begin_sbe_message(7U, 107U, kXynthexSchemaId, kXynthexVersion);
  buf[kSbeHeaderSize + 0U] = static_cast<uint8_t>(msg.scope);
  write_u32_le(buf, kSbeHeaderSize + 1U, msg.instrument);
  buf[kSbeHeaderSize + 5U] = static_cast<uint8_t>(msg.side);
  buf[kSbeHeaderSize + 6U] = msg.triggers ? 1U : 0U;
  return buf;
}

Result<SbeOeMessage> decode_sbe_oe_message(std::span<const uint8_t> sbe_bytes) {
  auto hdr = decode_sbe_header(sbe_bytes);
  if (!hdr) return std::unexpected(hdr.error());

  if (hdr->schema_id == kFixpSchemaId) {
    auto fixp = decode_fixp_message(sbe_bytes);
    if (!fixp) return std::unexpected(fixp.error());
    return SbeOeMessage(std::move(*fixp));
  }
  if (hdr->schema_id != kXynthexSchemaId) {
    return std::unexpected(Error::make(ErrorCode::ProtocolError, "unexpected SBE-OE schema id"));
  }

  size_t cursor = kSbeHeaderSize + static_cast<size_t>(hdr->block_length);
  if (cursor > sbe_bytes.size()) {
    return std::unexpected(Error::make(ErrorCode::BufferTooShort, "truncated SBE-OE root block"));
  }
  const auto blk = sbe_bytes.subspan(kSbeHeaderSize, hdr->block_length);

  switch (hdr->template_id) {
    case 110U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 30U); !ok) return std::unexpected(ok.error());
      return SbeSessionInfo{read_u32_le(blk, 0U), read_u32_le(blk, 4U), blk[8U],
                            read_u32_le(blk, 9U), read_dec128(blk, 13U)};
    }
    case 111U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 115U); !ok) return std::unexpected(ok.error());
      auto ps = decode_v5_position_side(*hdr, blk, 115U);
      if (!ps) return std::unexpected(ps.error());
      const uint64_t display_qty =
          (hdr->version >= 6U && hdr->block_length >= 124U) ? read_u64_le(blk, 116U) : 0ULL;
      return SbeOrderAccepted{read_ord_hdr(blk), read_u64_le(blk, 87U), read_u32_le(blk, 95U),
                              read_ticks128(blk, 99U), *ps, display_qty};
    }
    case 112U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 103U); !ok) return std::unexpected(ok.error());
      auto ps = decode_v5_position_side(*hdr, blk, 103U);
      if (!ps) return std::unexpected(ps.error());
      auto text = read_var_string(sbe_bytes, cursor);
      if (!text) return std::unexpected(text.error());
      return SbeOrderRejected{read_ord_hdr(blk),   read_u64_le(blk, 87U), read_u32_le(blk, 95U),
                              read_u16_le(blk, 99U), read_u16_le(blk, 101U), std::move(*text), *ps};
    }
    case 113U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 136U); !ok) return std::unexpected(ok.error());
      auto ps = decode_v5_position_side(*hdr, blk, 136U);
      if (!ps) return std::unexpected(ps.error());
      return SbeFill{read_ord_hdr(blk), read_u64_le(blk, 87U), blk[95U], read_ticks128(blk, 96U),
                     read_u64_le(blk, 112U), read_quanta128(blk, 120U), *ps};
    }
    case 114U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 89U); !ok) return std::unexpected(ok.error());
      uint64_t req_ref = 0ULL;
      uint32_t req_session = 0U;
      std::optional<PositionSide> ps;
      if (hdr->version >= 5U && hdr->block_length >= 102U) {
        req_ref = read_u64_le(blk, 89U);
        req_session = read_u32_le(blk, 97U);
        auto parsed_ps = position_side_from_sbe(blk[101U]);
        if (!parsed_ps) return std::unexpected(parsed_ps.error());
        ps = *parsed_ps;
      }
      return SbeOrderDone{read_ord_hdr(blk), blk[87U], blk[88U], req_ref, req_session, ps};
    }
    case 115U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 123U); !ok) return std::unexpected(ok.error());
      auto ps = decode_v5_position_side(*hdr, blk, 123U);
      if (!ps) return std::unexpected(ps.error());
      return SbeOrderReplaced{read_ord_hdr(blk), read_u64_le(blk, 87U), read_u32_le(blk, 95U),
                              read_ticks128(blk, 99U), read_u64_le(blk, 115U), *ps};
    }
    case 116U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 103U); !ok) return std::unexpected(ok.error());
      auto ps = decode_v5_position_side(*hdr, blk, 103U);
      if (!ps) return std::unexpected(ps.error());
      return SbeReplaceRejected{read_ord_hdr(blk), read_u64_le(blk, 87U), read_u32_le(blk, 95U),
                                read_u16_le(blk, 99U), read_u16_le(blk, 101U), *ps};
    }
    case 117U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 101U); !ok) return std::unexpected(ok.error());
      auto ps = decode_v5_position_side(*hdr, blk, 101U);
      if (!ps) return std::unexpected(ps.error());
      return SbeCancelRejected{read_ord_hdr(blk), read_u64_le(blk, 87U), read_u32_le(blk, 95U),
                               read_u16_le(blk, 99U), *ps};
    }
    case 118U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 28U); !ok) return std::unexpected(ok.error());
      auto text = read_var_string(sbe_bytes, cursor);
      if (!text) return std::unexpected(text.error());
      return SbeEdgeReject{read_u16_le(blk, 0U),  read_u64_le(blk, 2U), read_u64_le(blk, 10U),
                           read_u64_le(blk, 18U), read_u16_le(blk, 26U), std::move(*text)};
    }
    case 119U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 8U); !ok) return std::unexpected(ok.error());
      return SbeReplayGap{read_u64_le(blk, 0U)};
    }
    case 120U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 16U); !ok) return std::unexpected(ok.error());
      return SbeReplayComplete{read_u64_le(blk, 0U), read_u64_le(blk, 8U)};
    }
    case 121U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 38U); !ok) return std::unexpected(ok.error());
      return SbeSessionClosed{read_rpt_hdr(blk), blk[33U], read_u32_le(blk, 34U)};
    }
    case 122U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 71U); !ok) return std::unexpected(ok.error());
      auto ps = decode_v5_position_side(*hdr, blk, 71U);
      if (!ps) return std::unexpected(ps.error());
      return SbeAdlClose{read_rpt_hdr(blk), read_u32_le(blk, 33U), blk[37U],
                         read_u64_le(blk, 38U), read_i64_le(blk, 46U),
                         read_quanta128(blk, 54U), blk[70U] != 0U, *ps};
    }
    case 123U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 35U); !ok) return std::unexpected(ok.error());
      return SbeLiquidationStatus{read_rpt_hdr(blk), blk[33U], blk[34U]};
    }
    case 124U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 8U); !ok) return std::unexpected(ok.error());
      return SbeOrderRunEnded{read_u64_le(blk, 0U)};
    }
    case 125U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 119U); !ok) return std::unexpected(ok.error());
      auto ps = decode_v5_position_side(*hdr, blk, 119U);
      if (!ps) return std::unexpected(ps.error());
      return SbeTriggerAccepted{
          .rpt = read_rpt_hdr(blk),
          .req_ref = read_u64_le(blk, 33U),
          .req_session = read_u32_le(blk, 41U),
          .trigger_id = read_u64_le(blk, 45U),
          .cl_ord_id = read_u64_le(blk, 53U),
          .instrument = read_u32_le(blk, 61U),
          .side = blk[65U],
          .qty = read_u64_le(blk, 66U),
          .source = blk[74U],
          .op = blk[75U],
          .level = read_ticks128(blk, 76U),
          .ord_type = blk[92U],
          .price = read_ticks128(blk, 93U),
          .tif = blk[109U],
          .reduce_only = blk[110U] != 0U,
          .oco = read_u64_le(blk, 111U),
          .position_side = *ps,
      };
    }
    case 126U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 54U); !ok) return std::unexpected(ok.error());
      return SbeTriggerRejected{read_rpt_hdr(blk), read_u64_le(blk, 33U), read_u32_le(blk, 41U),
                                read_u64_le(blk, 45U), blk[53U]};
    }
    case 127U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 57U); !ok) return std::unexpected(ok.error());
      return SbeTriggerFired{read_rpt_hdr(blk), read_u64_le(blk, 33U), read_u64_le(blk, 41U),
                             read_u64_le(blk, 49U)};
    }
    case 128U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 54U); !ok) return std::unexpected(ok.error());
      return SbeTriggerCancelled{read_rpt_hdr(blk), read_u64_le(blk, 33U), read_u32_le(blk, 41U),
                                 read_u64_le(blk, 45U), blk[53U]};
    }
    case 129U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 41U); !ok) return std::unexpected(ok.error());
      return SbeTriggerDeferred{read_rpt_hdr(blk), read_u64_le(blk, 33U)};
    }
    case 130U: {
      if (auto ok = require_block(*hdr, sbe_bytes, 63U); !ok) return std::unexpected(ok.error());
      if (blk[45U] > 1U) {
        return std::unexpected(Error::make(ErrorCode::ParseError, "invalid MassCancelReport scope"));
      }
      if (blk[50U] > 2U) {
        return std::unexpected(Error::make(ErrorCode::ParseError, "invalid MassCancelReport side"));
      }
      if (blk[52U] > 1U) {
        return std::unexpected(Error::make(ErrorCode::ParseError, "invalid MassCancelReport outcome"));
      }
      return SbeMassCancelReport{
          .rpt = read_rpt_hdr(blk),
          .req_ref = read_u64_le(blk, 33U),
          .req_session = read_u32_le(blk, 41U),
          .scope = static_cast<MassCancelScope>(blk[45U]),
          .instrument = read_u32_le(blk, 46U),
          .side = static_cast<MassCancelSide>(blk[50U]),
          .triggers = blk[51U] != 0U,
          .outcome = static_cast<MassCancelOutcome>(blk[52U]),
          .orders = read_u32_le(blk, 53U),
          .triggers_cancelled = read_u32_le(blk, 57U),
          .reason = read_u16_le(blk, 61U),
      };
    }
    default:
      return std::unexpected(Error::make(ErrorCode::Unsupported, "unknown SBE-OE template id"));
  }
}

// ============================================================================
// SbeMdClient
// ============================================================================

SbeMdClient::SbeMdClient(std::unique_ptr<ByteStream> stream) noexcept
    : stream_(std::move(stream)) {}

Result<SbeMdClient> SbeMdClient::connect(std::string_view host, uint16_t port,
                                         const TlsConfig& tls_config) {
  auto tls = TlsStream::connect(host, port, tls_config);
  if (!tls) return std::unexpected(tls.error());
  return SbeMdClient(std::unique_ptr<ByteStream>(std::move(*tls)));
}

SbeMdClient SbeMdClient::from_stream(std::unique_ptr<ByteStream> stream) {
  return SbeMdClient(std::move(stream));
}

Result<void> SbeMdClient::send_raw(std::span<const uint8_t> sbe_payload) {
  if (stream_ == nullptr || closed_) {
    return std::unexpected(Error::make(ErrorCode::ConnectionClosed, "sbe-md stream is closed"));
  }
  const auto framed = encode_le4_frame(sbe_payload);
  auto wr = stream_->write_all(framed);
  if (!wr && wr.error().code != ErrorCode::Timeout) {
    closed_ = true;
  }
  return wr;
}

Result<SbeMdLogonAck> SbeMdClient::logon(std::string_view token) {
  const auto payload = encode_sbe_md_logon(token);
  if (auto wr = send_raw(payload); !wr) return std::unexpected(wr.error());
  auto resp = read_message();
  if (!resp) return std::unexpected(resp.error());
  if (auto* ack = std::get_if<SbeMdLogonAck>(&*resp)) {
    return *ack;
  }
  if (auto* rej = std::get_if<SbeMdLogonReject>(&*resp)) {
    return std::unexpected(
        Error::make(ErrorCode::AuthRejected, "sbe-md logon rejected", rej->reason));
  }
  return std::unexpected(Error::make(ErrorCode::ProtocolError, "unexpected response to MdLogon"));
}

Result<void> SbeMdClient::subscribe(uint32_t request_id, SubScope scope,
                                    std::span<const uint32_t> instruments, bool orders) {
  SbeMdSubscribe req{request_id, scope,
                     std::vector<uint32_t>(instruments.begin(), instruments.end()), orders};
  return send_raw(encode_sbe_md_subscribe(req));
}

Result<void> SbeMdClient::subscribe(uint32_t request_id, SubScope scope, bool orders) {
  return subscribe(request_id, scope, {}, orders);
}

Result<void> SbeMdClient::unsubscribe(uint32_t request_id, SubScope scope,
                                      std::span<const uint32_t> instruments) {
  SbeMdSubscribe req{request_id, scope,
                     std::vector<uint32_t>(instruments.begin(), instruments.end())};
  return send_raw(encode_sbe_md_unsubscribe(req));
}

Result<SbeMdMessage> SbeMdClient::read_message() {
  if (stream_ == nullptr || closed_) {
    return std::unexpected(Error::make(ErrorCode::ConnectionClosed, "sbe-md stream is closed"));
  }
  if (auto ok = fill_rx_buffer_to(*stream_, rx_buffer_, 4U); !ok) {
    if (ok.error().code != ErrorCode::Timeout) {
      closed_ = true;
    }
    return std::unexpected(ok.error());
  }
  const uint32_t len = read_u32_le(rx_buffer_, 0U);
  if (len < kSbeHeaderSize) {
    return std::unexpected(Error::make(ErrorCode::BufferTooShort, "SBE-MD frame shorter than header"));
  }
  if (len > kSbeMdMaxFrameBytes) {
    return std::unexpected(Error::make(ErrorCode::FrameTooLarge, "SBE-MD frame exceeds 65536 B limit"));
  }
  const size_t total = 4U + static_cast<size_t>(len);
  if (auto ok = fill_rx_buffer_to(*stream_, rx_buffer_, total); !ok) {
    if (ok.error().code != ErrorCode::Timeout) {
      closed_ = true;
    }
    return std::unexpected(ok.error());
  }
  std::vector<uint8_t> payload(rx_buffer_.begin() + 4,
                               rx_buffer_.begin() + static_cast<std::ptrdiff_t>(total));
  rx_buffer_.erase(rx_buffer_.begin(), rx_buffer_.begin() + static_cast<std::ptrdiff_t>(total));
  return decode_sbe_md_message(payload);
}

void SbeMdClient::close() noexcept {
  closed_ = true;
  if (stream_ != nullptr) {
    stream_->close();
    stream_.reset();
  }
}

// ============================================================================
// SbeOeClient
// ============================================================================

SbeOeClient::SbeOeClient(std::unique_ptr<ByteStream> stream) noexcept
    : stream_(std::move(stream)) {}

Result<SbeOeClient> SbeOeClient::connect(std::string_view host, uint16_t port,
                                         const TlsConfig& tls_config) {
  auto tls = TlsStream::connect(host, port, tls_config);
  if (!tls) return std::unexpected(tls.error());
  return SbeOeClient(std::unique_ptr<ByteStream>(std::move(*tls)));
}

SbeOeClient SbeOeClient::from_stream(std::unique_ptr<ByteStream> stream) {
  return SbeOeClient(std::move(stream));
}

Result<void> SbeOeClient::send_raw(std::span<const uint8_t> sbe_payload) {
  if (stream_ == nullptr || closed_) {
    return std::unexpected(Error::make(ErrorCode::ConnectionClosed, "sbe-oe stream is closed"));
  }
  if (kSofhHeaderSize + sbe_payload.size() > kSbeOeMaxFrameBytes) {
    return std::unexpected(
        Error::make(ErrorCode::FrameTooLarge, "sbe-oe frame exceeds 4096 B limit"));
  }
  const auto framed = encode_sofh_frame(sbe_payload);
  auto wr = stream_->write_all(framed);
  if (!wr && wr.error().code != ErrorCode::Timeout) {
    closed_ = true;
  }
  return wr;
}

Result<FixpEstablishmentAck> SbeOeClient::handshake(uint32_t account_id, std::string_view token,
                                                    CancelOnDisconnect cod, uint32_t keepalive_ms,
                                                    FixpFlowType flow) {
  if (RAND_bytes(session_id_.data(), static_cast<int>(session_id_.size())) != 1) {
    return std::unexpected(Error::make(ErrorCode::TlsError, "RAND_bytes failed for FIXP sessionId"));
  }

  const auto creds = encode_sbe_credentials(SbeCredentials{account_id, cod, std::string(token)});
  const uint64_t ts = now_ns();

  // 1. Negotiate
  const auto neg = encode_fixp_negotiate(
      FixpNegotiate{session_id_, ts, static_cast<uint8_t>(flow), creds});
  if (auto wr = send_raw(neg); !wr) return std::unexpected(wr.error());

  auto neg_reply = read_message();
  if (!neg_reply) return std::unexpected(neg_reply.error());
  auto* fixp_neg = std::get_if<FixpMessage>(&*neg_reply);
  if (fixp_neg == nullptr) {
    return std::unexpected(Error::make(ErrorCode::ProtocolError, "expected FIXP NegotiationResponse"));
  }
  if (auto* rej = std::get_if<FixpNegotiationReject>(fixp_neg)) {
    return std::unexpected(Error::make(
        ErrorCode::AuthRejected,
        format_fixp_reject("Negotiate", fixp_negotiation_reject_known_name(rej->code), rej->code,
                           rej->reason),
        static_cast<uint16_t>(rej->code)));
  }
  if (!std::holds_alternative<FixpNegotiationResponse>(*fixp_neg)) {
    return std::unexpected(Error::make(ErrorCode::ProtocolError, "unexpected FIXP negotiate reply"));
  }

  flow_ = flow;
  next_seq_no_ = 1ULL;

  // 2. Establish
  const auto est =
      encode_fixp_establish(FixpEstablish{session_id_, now_ns(), keepalive_ms, 1ULL, creds});
  if (auto wr = send_raw(est); !wr) return std::unexpected(wr.error());

  auto est_reply = read_message();
  if (!est_reply) return std::unexpected(est_reply.error());
  auto* fixp_est = std::get_if<FixpMessage>(&*est_reply);
  if (fixp_est == nullptr) {
    return std::unexpected(Error::make(ErrorCode::ProtocolError, "expected FIXP EstablishmentAck"));
  }
  if (auto* rej = std::get_if<FixpEstablishmentReject>(fixp_est)) {
    return std::unexpected(Error::make(
        ErrorCode::AuthRejected,
        format_fixp_reject("Establish", fixp_establishment_reject_known_name(rej->code), rej->code,
                           rej->reason),
        static_cast<uint16_t>(rej->code)));
  }
  if (auto* ack = std::get_if<FixpEstablishmentAck>(fixp_est)) {
    return *ack;
  }
  return std::unexpected(Error::make(ErrorCode::ProtocolError, "unexpected FIXP establish reply"));
}

Result<void> SbeOeClient::send_app(std::span<const uint8_t> sbe_payload) {
  auto sent = send_raw(sbe_payload);
  if (sent) ++next_seq_no_;
  return sent;
}

Result<void> SbeOeClient::new_order(const SbeNewOrder& req) {
  return send_app(encode_sbe_new_order(req));
}

Result<void> SbeOeClient::cancel_order(const SbeCancelOrder& req) {
  return send_app(encode_sbe_cancel_order(req));
}

Result<void> SbeOeClient::replace_order(const SbeReplaceOrder& req) {
  return send_app(encode_sbe_replace_order(req));
}

Result<void> SbeOeClient::report_replay_request(uint64_t from) {
  return send_app(encode_sbe_report_replay_request(from));
}

Result<void> SbeOeClient::place_trigger(const SbePlaceTrigger& req) {
  return send_app(encode_sbe_place_trigger(req));
}

Result<void> SbeOeClient::cancel_trigger(uint64_t cl_ord_id) {
  return send_app(encode_sbe_cancel_trigger(cl_ord_id));
}

Result<void> SbeOeClient::mass_cancel(const SbeMassCancel& req) {
  return send_app(encode_sbe_mass_cancel(req));
}

Result<void> SbeOeClient::send_sequence(uint64_t next_seq_no) {
  return send_raw(encode_fixp_sequence(FixpSequence{next_seq_no}));
}

Result<void> SbeOeClient::send_heartbeat() {
  if (flow_ == FixpFlowType::Unsequenced) return send_raw(encode_fixp_unsequenced_heartbeat());
  return send_sequence(next_seq_no_);
}

Result<void> SbeOeClient::terminate(uint8_t code, std::string_view reason) {
  return send_raw(encode_fixp_terminate(FixpTerminate{session_id_, code, std::string(reason)}));
}

Result<SbeOeMessage> SbeOeClient::read_message() {
  if (stream_ == nullptr || closed_) {
    return std::unexpected(Error::make(ErrorCode::ConnectionClosed, "sbe-oe stream is closed"));
  }
  if (auto ok = fill_rx_buffer_to(*stream_, rx_buffer_, kSofhHeaderSize); !ok) {
    if (ok.error().code != ErrorCode::Timeout) {
      closed_ = true;
    }
    return std::unexpected(ok.error());
  }
  const uint32_t total_len = (static_cast<uint32_t>(rx_buffer_[0]) << 24U) |
                             (static_cast<uint32_t>(rx_buffer_[1]) << 16U) |
                             (static_cast<uint32_t>(rx_buffer_[2]) << 8U) |
                             static_cast<uint32_t>(rx_buffer_[3]);
  const uint16_t encoding =
      static_cast<uint16_t>((static_cast<uint16_t>(rx_buffer_[4]) << 8U) | rx_buffer_[5]);
  if (encoding != kSofhEncodingSbeLe) {
    return std::unexpected(Error::make(ErrorCode::ProtocolError, "invalid SOFH encoding type"));
  }
  if (total_len < kSofhHeaderSize + kSbeHeaderSize) {
    return std::unexpected(Error::make(ErrorCode::BufferTooShort, "SOFH frame shorter than SBE header"));
  }
  if (total_len > kSbeOeMaxFrameBytes) {
    return std::unexpected(Error::make(ErrorCode::FrameTooLarge, "SOFH frame exceeds 4096 B limit"));
  }
  if (auto ok = fill_rx_buffer_to(*stream_, rx_buffer_, total_len); !ok) {
    if (ok.error().code != ErrorCode::Timeout) {
      closed_ = true;
    }
    return std::unexpected(ok.error());
  }
  std::vector<uint8_t> payload(rx_buffer_.begin() + static_cast<std::ptrdiff_t>(kSofhHeaderSize),
                               rx_buffer_.begin() + static_cast<std::ptrdiff_t>(total_len));
  rx_buffer_.erase(rx_buffer_.begin(), rx_buffer_.begin() + static_cast<std::ptrdiff_t>(total_len));
  auto msg = decode_sbe_oe_message(payload);
  if (msg) {
    if (const auto* fixp = std::get_if<FixpMessage>(&*msg)) {
      if (std::holds_alternative<FixpTerminate>(*fixp)) {
        closed_ = true;
      }
    }
  }
  return msg;
}

void SbeOeClient::close() noexcept {
  closed_ = true;
  if (stream_ != nullptr) {
    stream_->close();
    stream_.reset();
  }
}

}  // namespace xynthex
