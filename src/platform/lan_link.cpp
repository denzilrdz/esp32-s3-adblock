#include "platform/lan_link.h"

#include <ESPmDNS.h>
#include <lwip/sockets.h>

#include <cerrno>
#include <cstring>

#include "platform/watchdog.h"

namespace platform {

namespace {

constexpr uint32_t kResolveMs = 2000;
constexpr uint32_t kConnectMs = 2000;
constexpr uint32_t kSliceMs = 1000;  // per call, so that the watchdog is fed

int result(int n) {
  if (n >= 0) return n;
  return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR ? hal::ILink::kNothingYet
                                                                   : hal::ILink::kError;
}

}  // namespace

bool LanLink::resolve(const char* name, uint32_t& ip) {
  const size_t len = strlen(name);
  if (len < 7 || len > 69) return false;
  char host[64];  // mDNS wants the name without .local
  memcpy(host, name, len - 6);
  host[len - 6] = 0;
  feedWatchdog();
  const IPAddress found = MDNS.queryHost(host, kResolveMs);
  feedWatchdog();
  ip = ntohl(static_cast<uint32_t>(found));
  return ip != 0;
}

bool LanLink::open(uint32_t ip) {
  close();
  struct sockaddr_in to;
  memset(&to, 0, sizeof(to));
  to.sin_family = AF_INET;
  to.sin_port = htons(80);
  to.sin_addr.s_addr = htonl(ip);
  fd_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (fd_ < 0) return false;
  const int flags = fcntl(fd_, F_GETFL, 0);
  fcntl(fd_, F_SETFL, flags | O_NONBLOCK);
  feedWatchdog();
  if (::connect(fd_, reinterpret_cast<struct sockaddr*>(&to), sizeof(to)) != 0) {
    fd_set writable;
    FD_ZERO(&writable);
    FD_SET(fd_, &writable);
    struct timeval wait = {kConnectMs / 1000, 0};
    int error = 0;
    socklen_t n = sizeof(error);
    if (errno != EINPROGRESS || select(fd_ + 1, nullptr, &writable, nullptr, &wait) <= 0 ||
        getsockopt(fd_, SOL_SOCKET, SO_ERROR, &error, &n) != 0 || error != 0) {
      close();
      feedWatchdog();
      return false;
    }
  }
  feedWatchdog();
  fcntl(fd_, F_SETFL, flags & ~O_NONBLOCK);
  const struct timeval slice = {kSliceMs / 1000, 0};
  setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &slice, sizeof(slice));
  setsockopt(fd_, SOL_SOCKET, SO_SNDTIMEO, &slice, sizeof(slice));
  return true;
}

int LanLink::write(const char* data, size_t len) {
  feedWatchdog();
  return result(::send(fd_, data, len, 0));
}

int LanLink::read(char* data, size_t cap) {
  feedWatchdog();
  return result(::recv(fd_, data, cap, 0));
}

void LanLink::close() {
  if (fd_ >= 0) ::close(fd_);
  fd_ = -1;
}

}  // namespace platform
