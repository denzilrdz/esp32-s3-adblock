// The session's start time and ticket lifetime hint are private fields in mbedTLS 3.6
// with no getter for a TLS 1.2 client (forgetSession(), ticketLifetimeMs()).
#define MBEDTLS_ALLOW_PRIVATE_ACCESS
#include "platform/tls_stream.h"

#include "platform/ca_bundle.h"
#include "platform/perf_profile.h"

#include "platform/watchdog.h"

#include <esp_err.h>
#include <esp_system.h>
#include <esp_task_wdt.h>
#include <esp_timer.h>
#include <lwip/netdb.h>
#include <lwip/sockets.h>
#include <mbedtls/error.h>
#include <mbedtls/net_sockets.h>

#include <cerrno>
#include <cstring>

#include "util/cert_time.h"

namespace platform {

namespace {

uint64_t nowMs() {
  return static_cast<uint64_t>(esp_timer_get_time() / 1000);
}

// Hardware RNG as the mbedTLS random source (secure while Wi-Fi is on).
int hardwareRng(void*, unsigned char* out, size_t len) {
  esp_fill_random(out, len);
  return 0;
}

void setSocketTimeout(int fd, uint32_t ms) {
  struct timeval tv;
  tv.tv_sec = ms / 1000;
  tv.tv_usec = (ms % 1000) * 1000;
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

// Waits until fd is readable; returns 1 readable, 0 timeout, -1 error.
int waitReadable(int fd, uint32_t timeoutMs) {
  fd_set rfds;
  FD_ZERO(&rfds);
  FD_SET(fd, &rfds);
  struct timeval tv;
  tv.tv_sec = timeoutMs / 1000;
  tv.tv_usec = (timeoutMs % 1000) * 1000;
  const int r = select(fd + 1, &rfds, nullptr, nullptr, &tv);
  return r > 0 ? 1 : (r == 0 ? 0 : -1);
}

constexpr uint32_t kIoSliceMs = 1000;  // per-syscall timeout; lets us reset the watchdog
// TCP connect to Cloudflare/Quad9 takes well under 100 ms; an upstream that never
// answers the SYN (blocked port, dead address) should not eat the whole connect budget
// that the much slower TLS handshake needs (~1.5 s full handshake, measured).
constexpr uint32_t kTcpConnectMs = 1000;

}  // namespace

TlsStream::TlsStream(const char* ipv4, uint16_t port, const char* verifyName)
    : port_(port), verifyName_(verifyName) {
  strncpy(ip_, ipv4, sizeof(ip_) - 1);
  ip_[sizeof(ip_) - 1] = 0;
  mbedtls_ssl_config_init(&conf_);
  mbedtls_ssl_init(&ssl_);
  mbedtls_ssl_session_init(&session_);
}

TlsStream::~TlsStream() {
  close();
  mbedtls_ssl_session_free(&session_);
  mbedtls_ssl_config_free(&conf_);
}

bool TlsStream::setupConfig() {
  if (confReady_) return true;
  int rc = mbedtls_ssl_config_defaults(&conf_, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                       MBEDTLS_SSL_PRESET_DEFAULT);
  if (rc != 0) {
    lastError_ = rc;
    return false;
  }
  mbedtls_ssl_conf_authmode(&conf_, MBEDTLS_SSL_VERIFY_REQUIRED);
  mbedtls_ssl_conf_min_tls_version(&conf_, MBEDTLS_SSL_VERSION_TLS1_2);
  mbedtls_ssl_conf_rng(&conf_, hardwareRng, nullptr);
  mbedtls_ssl_conf_session_tickets(&conf_, MBEDTLS_SSL_SESSION_TICKETS_ENABLED);
  if (attachTrustedBundle(&conf_) != ESP_OK) {  // not ESP-IDF's own attach: ca_bundle.h
    lastError_ = -1;
    return false;
  }
  confReady_ = true;
  return true;
}

bool TlsStream::openSocket(uint32_t timeoutMs) {
  struct sockaddr_in addr;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port_);
  if (inet_pton(AF_INET, ip_, &addr.sin_addr) != 1) return false;

  fd_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (fd_ < 0) return false;
  int one = 1;
  setsockopt(fd_, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

  // Non-blocking connect so the timeout is ours, then back to blocking with slices.
  const int flags = fcntl(fd_, F_GETFL, 0);
  fcntl(fd_, F_SETFL, flags | O_NONBLOCK);
  int rc = ::connect(fd_, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr));
  if (rc != 0 && errno != EINPROGRESS) {
    closeSocket();
    return false;
  }
  if (rc != 0) {
    fd_set wfds;
    FD_ZERO(&wfds);
    FD_SET(fd_, &wfds);
    struct timeval tv;
    tv.tv_sec = timeoutMs / 1000;
    tv.tv_usec = (timeoutMs % 1000) * 1000;
    if (select(fd_ + 1, nullptr, &wfds, nullptr, &tv) <= 0) {
      closeSocket();
      return false;
    }
    int err = 0;
    socklen_t len = sizeof(err);
    if (getsockopt(fd_, SOL_SOCKET, SO_ERROR, &err, &len) != 0 || err != 0) {
      closeSocket();
      return false;
    }
  }
  fcntl(fd_, F_SETFL, flags & ~O_NONBLOCK);
  setSocketTimeout(fd_, kIoSliceMs);
  return true;
}

// Each socket call blocks at most kIoSliceMs, and the watchdog is fed after it: one
// mbedtls_ssl_handshake() call runs the whole handshake (two round trips, certificate
// check, key exchange) without returning, so feeding only between calls let a slow
// handshake on top of other work in the same poll exceed the 5 s task watchdog. The
// handshake deadline is enforced here too, so a peer trickling bytes can't keep the
// handshake alive past it.
int TlsStream::bioSend(void* ctx, const unsigned char* buf, size_t len) {
  auto* self = static_cast<TlsStream*>(ctx);
  if (self->handshakeDeadlineMs_ && nowMs() >= self->handshakeDeadlineMs_) return MBEDTLS_ERR_SSL_TIMEOUT;
  const int n = ::send(self->fd_, buf, len, 0);
  feedWatchdog();
  if (n >= 0) return n;
  if (errno == EAGAIN || errno == EWOULDBLOCK) return MBEDTLS_ERR_SSL_WANT_WRITE;
  if (errno == EPIPE || errno == ECONNRESET) return MBEDTLS_ERR_NET_CONN_RESET;
  return MBEDTLS_ERR_NET_SEND_FAILED;
}

int TlsStream::bioRecv(void* ctx, unsigned char* buf, size_t len) {
  auto* self = static_cast<TlsStream*>(ctx);
  if (self->handshakeDeadlineMs_ && nowMs() >= self->handshakeDeadlineMs_) return MBEDTLS_ERR_SSL_TIMEOUT;
  const int n = ::recv(self->fd_, buf, len, 0);
  feedWatchdog();
  if (n >= 0) return n;  // 0 = peer closed
  if (errno == EAGAIN || errno == EWOULDBLOCK) return MBEDTLS_ERR_SSL_WANT_READ;
  if (errno == EPIPE || errno == ECONNRESET) return MBEDTLS_ERR_NET_CONN_RESET;
  return MBEDTLS_ERR_NET_RECV_FAILED;
}

const hal::IClock* TlsStream::wallClock_ = nullptr;

bool TlsStream::peerDatesValid() {
  // Before NTP has synced the board doesn't know the date (no RTC): skip, as the
  // prebuilt mbedTLS always does. The CA bundle check and the name check still apply.
  if (!wallClock_ || !wallClock_->wallClockSynced()) return true;
  const int64_t now = wallClock_->unixTime();
  // The leaf only: the list the server sends may hold extra or stale intermediates
  // and cross-signs that aren't on the verified path (validators ignore those), and
  // one expired extra certificate must not take every encrypted upstream down. A
  // stolen or mis-issued leaf key is what the date check is for.
  if (const mbedtls_x509_crt* c = mbedtls_ssl_get_peer_cert(&ssl_)) {
    const util::CertTime from{c->valid_from.year, c->valid_from.mon, c->valid_from.day,
                              c->valid_from.hour, c->valid_from.min, c->valid_from.sec};
    const util::CertTime to{c->valid_to.year, c->valid_to.mon, c->valid_to.day,
                            c->valid_to.hour, c->valid_to.min, c->valid_to.sec};
    if (util::certValidity(from, to, now) != util::CertValidity::kValid) return false;
  }
  return true;
}

bool TlsStream::connect(uint32_t timeoutMs) {
  ADBLOCK_PERF_HEAP(connectProfile, "tls.connect");
  close();
  lastError_ = 0;
  const uint64_t start = nowMs();
  const uint64_t deadline = start + timeoutMs;
  if (!setupConfig() || !openSocket(timeoutMs < kTcpConnectMs ? timeoutMs : kTcpConnectMs)) return false;

  ADBLOCK_PERF_HEAP(setupProfile, "tls.setup");
  int rc = mbedtls_ssl_setup(&ssl_, &conf_);
  ADBLOCK_PERF_END(setupProfile);
  if (rc != 0) {
    lastError_ = rc;
    mbedtls_ssl_free(&ssl_);
    mbedtls_ssl_init(&ssl_);
    closeSocket();
    return false;
  }
  sslReady_ = true;
  mbedtls_ssl_set_hostname(&ssl_, verifyName_);
  mbedtls_ssl_set_bio(&ssl_, this, bioSend, bioRecv, nullptr);
  if (haveSession_) mbedtls_ssl_set_session(&ssl_, &session_);
  // mbedTLS sets a session's start time on a full handshake only; a resumed one keeps
  // the saved session's, so an unchanged start after the handshake means "resumed".
  const bool offeredSession = haveSession_;
  const mbedtls_time_t offeredStart = haveSession_ ? session_.MBEDTLS_PRIVATE(start) : 0;

  ADBLOCK_PERF_HEAP(handshakeProfile, "tls.handshake");
  handshakeDeadlineMs_ = deadline;
  while ((rc = mbedtls_ssl_handshake(&ssl_)) != 0) {
    if (rc != MBEDTLS_ERR_SSL_WANT_READ && rc != MBEDTLS_ERR_SSL_WANT_WRITE) break;
    if (nowMs() >= deadline) break;
    feedWatchdog();  // only if this task is watched
  }
  handshakeDeadlineMs_ = 0;
  ADBLOCK_PERF_END(handshakeProfile);
  if (rc != 0) {
    lastError_ = rc;
    // A rejected resumption must not poison later attempts.
    if (haveSession_) {
      forgetSession();
    }
    close();
    return false;
  }
  if (!peerDatesValid()) {
    lastError_ = MBEDTLS_ERR_X509_CERT_VERIFY_FAILED;  // logged by the forwarder with its code
    if (haveSession_) {
      forgetSession();
    }
    close();
    return false;
  }
  lastHandshakeMs_ = static_cast<uint32_t>(nowMs() - start);

  // Keep the session (ticket) for resumption on the next connect.
  mbedtls_ssl_session_free(&session_);
  mbedtls_ssl_session_init(&session_);
  haveSession_ = mbedtls_ssl_get_session(&ssl_, &session_) == 0;
  if (!haveSession_ || session_.MBEDTLS_PRIVATE(ticket_len) == 0) {
    ticketLifetimeMs_ = 0;  // no ticket: nothing to keep fresh
    ticketIssuedMs_ = 0;
  } else {
    const bool resumed = offeredSession && session_.MBEDTLS_PRIVATE(start) == offeredStart;
    if (!resumed || ticketIssuedMs_ == 0) ticketIssuedMs_ = start ? start : 1;
    const uint32_t hintS = session_.MBEDTLS_PRIVATE(ticket_lifetime);
    ticketLifetimeMs_ = (hintS > 7 * 86400 ? 7 * 86400 : hintS) * 1000u;  // RFC 5077 caps it at 7 days
  }
  return true;
}

void TlsStream::forgetSession() {
  if (haveSession_) {
    mbedtls_ssl_session_free(&session_);
    mbedtls_ssl_session_init(&session_);
  }
  haveSession_ = false;
  ticketLifetimeMs_ = 0;
  ticketIssuedMs_ = 0;
}

StreamStatus TlsStream::writeAll(const uint8_t* data, size_t len, uint32_t timeoutMs) {
  if (!sslReady_) return StreamStatus::kError;
  const uint64_t deadline = nowMs() + timeoutMs;
  size_t done = 0;
  while (done < len) {
    const int rc = mbedtls_ssl_write(&ssl_, data + done, len - done);
    if (rc > 0) {
      done += static_cast<size_t>(rc);
      continue;
    }
    if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
      if (nowMs() >= deadline) return StreamStatus::kTimeout;
      continue;
    }
    lastError_ = rc;
    return StreamStatus::kError;
  }
  return StreamStatus::kOk;
}

StreamStatus TlsStream::read(uint8_t* buf, size_t cap, size_t& got, uint32_t timeoutMs) {
  got = 0;
  if (!sslReady_) return StreamStatus::kError;
  if (mbedtls_ssl_get_bytes_avail(&ssl_) == 0) {
    const int r = waitReadable(fd_, timeoutMs);
    if (r == 0) return StreamStatus::kTimeout;
    if (r < 0) return StreamStatus::kError;
  }
  const int rc = mbedtls_ssl_read(&ssl_, buf, cap);
  if (rc > 0) {
    got = static_cast<size_t>(rc);
    return StreamStatus::kOk;
  }
  if (rc == 0 || rc == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || rc == MBEDTLS_ERR_NET_CONN_RESET)
    return StreamStatus::kClosed;
  if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) return StreamStatus::kTimeout;
  lastError_ = rc;
  return StreamStatus::kError;
}

void TlsStream::closeSocket() {
  if (fd_ >= 0) {
    ::close(fd_);
    fd_ = -1;
  }
}

void TlsStream::close() {
  if (sslReady_) {
    mbedtls_ssl_close_notify(&ssl_);
    mbedtls_ssl_free(&ssl_);
    mbedtls_ssl_init(&ssl_);
    sslReady_ = false;
  }
  closeSocket();
}

}  // namespace platform
