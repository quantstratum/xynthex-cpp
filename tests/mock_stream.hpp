// SPDX-License-Identifier: MIT

#pragma once

#include "xynthex/tls.hpp"

#include <algorithm>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace xynthex::test {

class MockStream final : public ByteStream {
 public:
  void push_rx(std::span<const uint8_t> data) {
    rx_.insert(rx_.end(), data.begin(), data.end());
  }

  void push_rx_str(std::string_view text) {
    rx_.insert(rx_.end(), reinterpret_cast<const uint8_t*>(text.data()),
               reinterpret_cast<const uint8_t*>(text.data() + text.size()));
  }

  [[nodiscard]] std::string tx_str() const {
    return std::string(reinterpret_cast<const char*>(tx_.data()), tx_.size());
  }

  [[nodiscard]] const std::vector<uint8_t>& tx_bytes() const noexcept { return tx_; }

  Result<void> read_exact(std::span<uint8_t> buf) override {
    if (rx_pos_ + buf.size() > rx_.size()) {
      return std::unexpected(Error::make(ErrorCode::ConnectionClosed, "mock eof"));
    }
    std::copy_n(rx_.begin() + static_cast<std::ptrdiff_t>(rx_pos_), buf.size(), buf.begin());
    rx_pos_ += buf.size();
    return {};
  }

  Result<size_t> read_some(std::span<uint8_t> buf) override {
    if (rx_pos_ >= rx_.size()) {
      return 0U;
    }
    const size_t avail = rx_.size() - rx_pos_;
    const size_t n = std::min(avail, buf.size());
    std::copy_n(rx_.begin() + static_cast<std::ptrdiff_t>(rx_pos_), n, buf.begin());
    rx_pos_ += n;
    return n;
  }

  Result<void> write_all(std::span<const uint8_t> buf) override {
    tx_.insert(tx_.end(), buf.begin(), buf.end());
    return {};
  }

  void close() noexcept override { closed_ = true; }

 private:
  std::vector<uint8_t> rx_;
  size_t rx_pos_{0};
  std::vector<uint8_t> tx_;
  bool closed_{false};
};

}  // namespace xynthex::test
