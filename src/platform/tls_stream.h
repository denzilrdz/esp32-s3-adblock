#pragma once
// RAII TLS client over an lwIP socket using mbedTLS directly (not esp_tls), because
// the prebuilt esp_tls has no client session API and we want TLS session resumption:
// DoT servers drop idle connections after ~10 s, and a resumed handshake skips the
// ECDHE + certificate-chain cost of a full one.
//
// The server certificate is verified against the ESP-IDF CA bundle, and the name is
// always checked (we connect to an IP but verify the provider's hostname). The prebuilt
// mbedTLS 3.6 doesn't check certificate dates (no MBEDTLS_HAVE_TIME_DATE): once the
// wall clock is synced, connect() checks those of the server's own certificate itself.

#include <mbedtls/ssl.h>

#include "hal/clock.h"

#include <cstddef>
#include <cstdint>

namespace platform {

enum class StreamStatus { kOk, kTimeout, kClosed, kError };

class TlsStream {
 public:
  // `ipv4` like "1.1.1.1"; `verifyName` like "cloudflare-dns.com" (must outlive us).
  TlsStream(const char* ipv4, uint16_t port, const char* verifyName);
  ~TlsStream();
  TlsStream(const TlsStream&) = delete;
  TlsStream& operator=(const TlsStream&) = delete;

  // TCP connect + TLS handshake within timeoutMs. Reuses the saved session if any.
  bool connect(uint32_t timeoutMs);
  // The one-time TLS setup (config + CA bundle attach), done by the first connect()
  // otherwise. main.cpp runs it at boot for every upstream, before any other task
  // exists: the bundle attach then never runs in dns_up while the blocklist download
  // (loopTask) attaches/detaches ESP-IDF's global bundle (platform/ca_bundle.h).
  bool prepare() { return setupConfig(); }
  bool connected() const { return sslReady_; }
  // Writes everything or fails.
  StreamStatus writeAll(const uint8_t* data, size_t len, uint32_t timeoutMs);
  // Reads whatever is available (at least 1 byte) within timeoutMs.
  StreamStatus read(uint8_t* buf, size_t cap, size_t& got, uint32_t timeoutMs);
  // Sends close_notify (best effort) and frees the connection; keeps the session.
  void close();
  // The wall clock for certificate date checks (set once at boot; null = no checks).
  static void setWallClock(const hal::IClock* clock) { wallClock_ = clock; }
  // mbedTLS error of the last failed step (negative), 0 if none since connect().
  int lastError() const { return lastError_; }
  // Session ticket (upstream::ITransport::ticketLifetimeMs()/ticketIssuedMs()): the
  // server's lifetime hint, 0 = no ticket; when the full handshake behind the saved
  // session happened (esp_timer ms), 0 = none. Resumed handshakes keep both.
  uint32_t ticketLifetimeMs() const { return ticketLifetimeMs_; }
  uint64_t ticketIssuedMs() const { return ticketIssuedMs_; }
  // Drops the saved session: the next connect() does a full handshake.
  void forgetSession();

 private:
  static int bioSend(void* ctx, const unsigned char* buf, size_t len);
  static int bioRecv(void* ctx, unsigned char* buf, size_t len);
  bool openSocket(uint32_t timeoutMs);
  bool setupConfig();
  void closeSocket();
  bool peerDatesValid();  // false: the server's own certificate is expired / not yet valid

  static const hal::IClock* wallClock_;

  char ip_[16];
  uint16_t port_;
  const char* verifyName_;
  int fd_ = -1;
  bool confReady_ = false;
  bool sslReady_ = false;
  bool haveSession_ = false;
  uint32_t ticketLifetimeMs_ = 0;
  uint64_t ticketIssuedMs_ = 0;
  uint32_t lastHandshakeMs_ = 0;
  // While a handshake runs: bioRecv/bioSend fail once this passes (0 = no limit).
  uint64_t handshakeDeadlineMs_ = 0;
  int lastError_ = 0;
  mbedtls_ssl_config conf_;
  mbedtls_ssl_context ssl_;
  mbedtls_ssl_session session_;
};

}  // namespace platform
