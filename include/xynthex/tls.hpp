// SPDX-License-Identifier: MIT

#pragma once

#include "xynthex/types.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace xynthex {

/// Abstract synchronous byte stream used by all protocol clients.
/// Production code uses TlsStream; unit tests may inject in-memory streams.
class ByteStream {
 public:
  virtual ~ByteStream() = default;

  /// Read exactly `buf.size()` bytes unless EOF or an I/O error occurs.
  [[nodiscard]] virtual Result<void> read_exact(std::span<uint8_t> buf) = 0;

  /// Read at least 1 byte and at most `buf.size()` bytes; returns 0 on clean EOF.
  [[nodiscard]] virtual Result<size_t> read_some(std::span<uint8_t> buf) = 0;

  /// Write all bytes in `buf`.
  [[nodiscard]] virtual Result<void> write_all(std::span<const uint8_t> buf) = 0;

  /// Gracefully close the stream.
  virtual void close() noexcept = 0;
};

/// TLS connection configuration.
struct TlsConfig {
  bool verify_peer{true};
  std::string ca_file;
  uint32_t timeout_ms{10000};
};

/// RAII TLS stream over POSIX TCP socket + OpenSSL 3.
class TlsStream final : public ByteStream {
 public:
  TlsStream() = default;
  ~TlsStream() override;

  TlsStream(const TlsStream&) = delete;
  TlsStream& operator=(const TlsStream&) = delete;
  TlsStream(TlsStream&& other) noexcept;
  TlsStream& operator=(TlsStream&& other) noexcept;

  /// Open a TCP connection and perform a TLS handshake with SNI and hostname verification.
  [[nodiscard]] static Result<std::unique_ptr<TlsStream>> connect(
      std::string_view host, uint16_t port, const TlsConfig& config = {});

  [[nodiscard]] Result<void> read_exact(std::span<uint8_t> buf) override;
  [[nodiscard]] Result<size_t> read_some(std::span<uint8_t> buf) override;
  [[nodiscard]] Result<void> write_all(std::span<const uint8_t> buf) override;
  void close() noexcept override;

  [[nodiscard]] bool is_open() const noexcept;

 private:
  struct Impl;
  explicit TlsStream(std::unique_ptr<Impl> impl) noexcept;
  std::unique_ptr<Impl> impl_;
};

}  // namespace xynthex
