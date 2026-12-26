// SPDX-License-Identifier: MIT

#include "xynthex/tls.hpp"

#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <limits>

namespace xynthex {
namespace {

struct SslCtxDeleter {
  void operator()(SSL_CTX* ctx) const noexcept {
    if (ctx != nullptr) {
      SSL_CTX_free(ctx);
    }
  }
};

struct SslDeleter {
  void operator()(SSL* ssl) const noexcept {
    if (ssl != nullptr) {
      SSL_free(ssl);
    }
  }
};

struct AddrInfoDeleter {
  void operator()(addrinfo* ai) const noexcept {
    if (ai != nullptr) {
      freeaddrinfo(ai);
    }
  }
};

std::string openssl_last_error() {
  const unsigned long err = ERR_get_error();
  if (err == 0UL) {
    return "unknown openssl error";
  }
  char buf[256];
  ERR_error_string_n(err, buf, sizeof(buf));
  return std::string(buf);
}

void set_socket_timeout(int fd, uint32_t timeout_ms) noexcept {
  if (timeout_ms == 0U) {
    return;
  }
  timeval tv{};
  tv.tv_sec = static_cast<time_t>(timeout_ms / 1000U);
  tv.tv_usec = static_cast<suseconds_t>((timeout_ms % 1000U) * 1000U);
  (void)::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  (void)::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

#if !defined(SO_NOSIGPIPE) && defined(MSG_NOSIGNAL)
struct BioMethDeleter {
  void operator()(BIO_METHOD* meth) const noexcept {
    if (meth != nullptr) {
      BIO_meth_free(meth);
    }
  }
};

int bio_fd(const BIO* b) noexcept {
  return static_cast<int>(reinterpret_cast<intptr_t>(BIO_get_data(const_cast<BIO*>(b))));
}

void set_bio_fd(BIO* b, int fd) noexcept {
  BIO_set_data(b, reinterpret_cast<void*>(static_cast<intptr_t>(fd)));
}

int nosigpipe_bio_create(BIO* b) {
  BIO_set_init(b, 0);
  BIO_set_shutdown(b, BIO_NOCLOSE);
  set_bio_fd(b, -1);
  return 1;
}

int nosigpipe_bio_destroy(BIO* b) {
  if (b == nullptr) {
    return 0;
  }
  if (BIO_get_shutdown(b) != 0) {
    if (BIO_get_init(b) != 0) {
      const int fd = bio_fd(b);
      if (fd >= 0) {
        (void)::close(fd);
      }
    }
    BIO_set_init(b, 0);
    set_bio_fd(b, -1);
  }
  return 1;
}

int nosigpipe_bio_read(BIO* b, char* out, int outl) {
  if (out == nullptr || outl <= 0) {
    return 0;
  }
  const int fd = bio_fd(b);
  if (fd < 0) {
    return -1;
  }
  BIO_clear_retry_flags(b);
  errno = 0;
  const ssize_t ret = ::recv(fd, out, static_cast<size_t>(outl), 0);
  if (ret == 0) {
    BIO_set_flags(b, BIO_FLAGS_IN_EOF);
    return 0;
  }
  if (ret < 0) {
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
      BIO_set_retry_read(b);
    }
    return -1;
  }
  return static_cast<int>(ret);
}

int nosigpipe_bio_write(BIO* b, const char* in, int inl) {
  if (in == nullptr || inl <= 0) {
    return 0;
  }
  const int fd = bio_fd(b);
  if (fd < 0) {
    return -1;
  }
  BIO_clear_retry_flags(b);
  errno = 0;
  const ssize_t ret = ::send(fd, in, static_cast<size_t>(inl), MSG_NOSIGNAL);
  if (ret < 0) {
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
      BIO_set_retry_write(b);
    }
    return -1;
  }
  return static_cast<int>(ret);
}

long nosigpipe_bio_ctrl(BIO* b, int cmd, long num, void* ptr) {
  switch (cmd) {
    case BIO_C_SET_FD:
      (void)nosigpipe_bio_destroy(b);
      if (ptr != nullptr) {
        set_bio_fd(b, *static_cast<const int*>(ptr));
      }
      BIO_set_shutdown(b, static_cast<int>(num));
      BIO_set_init(b, 1);
      return 1L;
    case BIO_C_GET_FD:
      if (BIO_get_init(b) != 0) {
        const int fd = bio_fd(b);
        if (ptr != nullptr) {
          *static_cast<int*>(ptr) = fd;
        }
        return static_cast<long>(fd);
      }
      return -1L;
    case BIO_CTRL_GET_CLOSE:
      return static_cast<long>(BIO_get_shutdown(b));
    case BIO_CTRL_SET_CLOSE:
      BIO_set_shutdown(b, static_cast<int>(num));
      return 1L;
    case BIO_CTRL_EOF:
      return (BIO_get_flags(b) & BIO_FLAGS_IN_EOF) != 0 ? 1L : 0L;
    case BIO_CTRL_DUP:
    case BIO_CTRL_FLUSH:
      return 1L;
    default:
      return 0L;
  }
}

const BIO_METHOD* nosigpipe_socket_bio_method() noexcept {
  static const std::unique_ptr<BIO_METHOD, BioMethDeleter> method = []() {
    std::unique_ptr<BIO_METHOD, BioMethDeleter> m(BIO_meth_new(
        BIO_get_new_index() | BIO_TYPE_SOURCE_SINK | BIO_TYPE_DESCRIPTOR,
        "xynthex_nosigpipe_socket"));
    if (m != nullptr) {
      (void)BIO_meth_set_write(m.get(), nosigpipe_bio_write);
      (void)BIO_meth_set_read(m.get(), nosigpipe_bio_read);
      (void)BIO_meth_set_ctrl(m.get(), nosigpipe_bio_ctrl);
      (void)BIO_meth_set_create(m.get(), nosigpipe_bio_create);
      (void)BIO_meth_set_destroy(m.get(), nosigpipe_bio_destroy);
    }
    return m;
  }();
  return method.get();
}
#endif

}  // namespace

struct TlsStream::Impl {
  int fd{-1};
  uint32_t timeout_ms{0};
  bool closed{false};
  std::unique_ptr<SSL_CTX, SslCtxDeleter> ctx;
  std::unique_ptr<SSL, SslDeleter> ssl;

  ~Impl() { close(); }

  void close() noexcept {
    if (ssl != nullptr) {
      if (!closed) {
        (void)SSL_shutdown(ssl.get());
      }
      ssl.reset();
    }
    closed = true;
    ctx.reset();
    if (fd >= 0) {
      (void)::close(fd);
      fd = -1;
    }
  }
};

TlsStream::TlsStream(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}

TlsStream::~TlsStream() { close(); }

TlsStream::TlsStream(TlsStream&& other) noexcept = default;
TlsStream& TlsStream::operator=(TlsStream&& other) noexcept = default;

bool TlsStream::is_open() const noexcept {
  return impl_ != nullptr && !impl_->closed && impl_->fd >= 0 && impl_->ssl != nullptr;
}

void TlsStream::close() noexcept {
  if (impl_ != nullptr) {
    impl_->close();
  }
}

int TlsStream::poll_fd() const noexcept {
  return is_open() ? impl_->fd : -1;
}

bool TlsStream::has_pending_read() const noexcept {
  return is_open() && SSL_pending(impl_->ssl.get()) > 0;
}

uint32_t TlsStream::read_timeout_ms() const noexcept {
  return impl_ != nullptr ? impl_->timeout_ms : 0U;
}

Result<std::unique_ptr<TlsStream>> TlsStream::connect(std::string_view host, uint16_t port,
                                                      const TlsConfig& config) {
  if (host.empty() || port == 0U) {
    return std::unexpected(
        Error::make(ErrorCode::InvalidArgument, "host must be non-empty and port > 0"));
  }

  const std::string host_str(host);
  const std::string port_str = std::to_string(port);

  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;

  addrinfo* raw_res = nullptr;
  const int gai_rc = ::getaddrinfo(host_str.c_str(), port_str.c_str(), &hints, &raw_res);
  if (gai_rc != 0 || raw_res == nullptr) {
    return std::unexpected(
        Error::make(ErrorCode::IoError, std::string("dns resolution failed: ") + gai_strerror(gai_rc)));
  }
  std::unique_ptr<addrinfo, AddrInfoDeleter> res(raw_res);

  int sock_fd = -1;
  for (addrinfo* cur = res.get(); cur != nullptr; cur = cur->ai_next) {
    const int fd = ::socket(cur->ai_family, cur->ai_socktype, cur->ai_protocol);
    if (fd < 0) {
      continue;
    }
    set_socket_timeout(fd, config.timeout_ms);
#ifdef SO_NOSIGPIPE
    const int one = 1;
    (void)::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    if (::connect(fd, cur->ai_addr, cur->ai_addrlen) == 0) {
      sock_fd = fd;
      break;
    }
    (void)::close(fd);
  }

  if (sock_fd < 0) {
    return std::unexpected(
        Error::make(ErrorCode::IoError, "tcp connect failed: " + std::string(std::strerror(errno))));
  }

  auto impl = std::make_unique<Impl>();
  impl->fd = sock_fd;
  impl->timeout_ms = config.timeout_ms;

  impl->ctx.reset(SSL_CTX_new(TLS_client_method()));
  if (impl->ctx == nullptr) {
    return std::unexpected(Error::make(ErrorCode::TlsError, "SSL_CTX_new failed: " + openssl_last_error()));
  }

  if (SSL_CTX_set_min_proto_version(impl->ctx.get(), TLS1_2_VERSION) != 1) {
    return std::unexpected(
        Error::make(ErrorCode::TlsError, "failed to set minimum TLS 1.2: " + openssl_last_error()));
  }

  if (config.verify_peer) {
    SSL_CTX_set_verify(impl->ctx.get(), SSL_VERIFY_PEER, nullptr);
    if (!config.ca_file.empty()) {
      if (SSL_CTX_load_verify_locations(impl->ctx.get(), config.ca_file.c_str(), nullptr) != 1) {
        return std::unexpected(
            Error::make(ErrorCode::TlsError, "failed to load CA file: " + openssl_last_error()));
      }
    } else if (SSL_CTX_set_default_verify_paths(impl->ctx.get()) != 1) {
      return std::unexpected(
          Error::make(ErrorCode::TlsError, "failed to set default verify paths: " + openssl_last_error()));
    }
  } else {
    SSL_CTX_set_verify(impl->ctx.get(), SSL_VERIFY_NONE, nullptr);
  }

  impl->ssl.reset(SSL_new(impl->ctx.get()));
  if (impl->ssl == nullptr) {
    return std::unexpected(Error::make(ErrorCode::TlsError, "SSL_new failed: " + openssl_last_error()));
  }

  if (SSL_set_tlsext_host_name(impl->ssl.get(), host_str.c_str()) != 1) {
    return std::unexpected(Error::make(ErrorCode::TlsError, "SNI setup failed: " + openssl_last_error()));
  }

  if (config.verify_peer) {
    X509_VERIFY_PARAM* param = SSL_get0_param(impl->ssl.get());
    X509_VERIFY_PARAM_set_hostflags(param, X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS);
    if (X509_VERIFY_PARAM_set1_host(param, host_str.c_str(), host_str.size()) != 1) {
      return std::unexpected(
          Error::make(ErrorCode::TlsError, "hostname verification setup failed: " + openssl_last_error()));
    }
  }

#if !defined(SO_NOSIGPIPE) && defined(MSG_NOSIGNAL)
  const BIO_METHOD* bio_meth = nosigpipe_socket_bio_method();
  if (bio_meth == nullptr) {
    return std::unexpected(
        Error::make(ErrorCode::TlsError, "BIO_meth_new failed: " + openssl_last_error()));
  }
  BIO* bio = BIO_new(bio_meth);
  if (bio == nullptr) {
    return std::unexpected(
        Error::make(ErrorCode::TlsError, "BIO_new failed: " + openssl_last_error()));
  }
  (void)BIO_set_fd(bio, impl->fd, BIO_NOCLOSE);
  SSL_set_bio(impl->ssl.get(), bio, bio);
#else
  if (SSL_set_fd(impl->ssl.get(), impl->fd) != 1) {
    return std::unexpected(Error::make(ErrorCode::TlsError, "SSL_set_fd failed: " + openssl_last_error()));
  }
#endif

  if (SSL_connect(impl->ssl.get()) != 1) {
    return std::unexpected(
        Error::make(ErrorCode::TlsError, "tls handshake failed: " + openssl_last_error()));
  }

  return std::unique_ptr<TlsStream>(new TlsStream(std::move(impl)));
}

Result<size_t> TlsStream::read_some(std::span<uint8_t> buf) {
  if (!is_open()) {
    return std::unexpected(Error::make(ErrorCode::ConnectionClosed, "tls stream is closed"));
  }
  if (buf.empty()) {
    return 0U;
  }
  ERR_clear_error();
  errno = 0;
  const int chunk = static_cast<int>(
      std::min<size_t>(buf.size(), static_cast<size_t>(std::numeric_limits<int>::max())));
  const int rc = SSL_read(impl_->ssl.get(), buf.data(), chunk);
  if (rc > 0) {
    return static_cast<size_t>(rc);
  }
  const int saved_errno = errno;
  const int err = SSL_get_error(impl_->ssl.get(), rc);
  if (err == SSL_ERROR_ZERO_RETURN) {
    impl_->closed = true;
    return 0U;
  }
  if (err == SSL_ERROR_WANT_READ ||
      (err == SSL_ERROR_SYSCALL &&
       (saved_errno == EAGAIN || saved_errno == EWOULDBLOCK || saved_errno == ETIMEDOUT))) {
    return std::unexpected(Error::make(ErrorCode::Timeout, "tls read timed out"));
  }
  if (err == SSL_ERROR_SYSCALL && saved_errno == 0) {
    impl_->closed = true;
    return std::unexpected(
        Error::make(ErrorCode::ConnectionClosed, "tls peer closed connection unexpectedly"));
  }
  if (err == SSL_ERROR_SYSCALL) {
    if (saved_errno == ECONNRESET || saved_errno == EPIPE) {
      impl_->closed = true;
      return std::unexpected(Error::make(
          ErrorCode::ConnectionClosed, "tls read failed: " + std::string(std::strerror(saved_errno))));
    }
    return std::unexpected(Error::make(
        ErrorCode::IoError, "tls read failed: " + std::string(std::strerror(saved_errno))));
  }
  return std::unexpected(Error::make(ErrorCode::TlsError, "tls read failed: " + openssl_last_error()));
}

Result<void> TlsStream::read_exact(std::span<uint8_t> buf) {
  size_t offset = 0;
  while (offset < buf.size()) {
    auto n = read_some(buf.subspan(offset));
    if (!n) {
      return std::unexpected(n.error());
    }
    if (*n == 0U) {
      return std::unexpected(
          Error::make(ErrorCode::ConnectionClosed, "unexpected eof while reading tls stream"));
    }
    offset += *n;
  }
  return {};
}

Result<void> TlsStream::write_all(std::span<const uint8_t> buf) {
  if (!is_open()) {
    return std::unexpected(Error::make(ErrorCode::ConnectionClosed, "tls stream is closed"));
  }
  size_t offset = 0;
  while (offset < buf.size()) {
    ERR_clear_error();
    errno = 0;
    const int chunk = static_cast<int>(std::min<size_t>(
        buf.size() - offset, static_cast<size_t>(std::numeric_limits<int>::max())));
    const int rc = SSL_write(impl_->ssl.get(), buf.data() + offset, chunk);
    if (rc <= 0) {
      const int saved_errno = errno;
      const int err = SSL_get_error(impl_->ssl.get(), rc);
      if (err == SSL_ERROR_WANT_WRITE ||
          (err == SSL_ERROR_SYSCALL &&
           (saved_errno == EAGAIN || saved_errno == EWOULDBLOCK || saved_errno == ETIMEDOUT))) {
        return std::unexpected(Error::make(ErrorCode::Timeout, "tls write timed out"));
      }
      if (err == SSL_ERROR_ZERO_RETURN ||
          (err == SSL_ERROR_SYSCALL &&
           (saved_errno == 0 || saved_errno == EPIPE || saved_errno == ECONNRESET))) {
        impl_->closed = true;
        return std::unexpected(
            Error::make(ErrorCode::ConnectionClosed, "tls write failed: connection closed"));
      }
      if (err == SSL_ERROR_SYSCALL) {
        return std::unexpected(Error::make(
            ErrorCode::IoError, "tls write failed: " + std::string(std::strerror(saved_errno))));
      }
      return std::unexpected(
          Error::make(ErrorCode::TlsError, "tls write failed: " + openssl_last_error()));
    }
    offset += static_cast<size_t>(rc);
  }
  return {};
}

}  // namespace xynthex
