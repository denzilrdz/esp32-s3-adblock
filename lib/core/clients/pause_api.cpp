#include "clients/pause_api.h"

#include <cstdio>
#include <cstring>

namespace clients {

PauseRequest readPauseRequest(const char* blocking, const char* minutes) {
  constexpr PauseRequest kNo{PauseRequest::kBad, 0};
  if (!blocking || !minutes) return kNo;
  if (strcmp(blocking, "on") == 0) return *minutes ? kNo : PauseRequest{PauseRequest::kResume, 0};
  const size_t len = strlen(minutes);
  if (strcmp(blocking, "off") != 0 || len == 0 || len > 4) return kNo;
  uint32_t n = 0;
  for (const char* p = minutes; *p; p++) {
    if (*p < '0' || *p > '9') return kNo;
    n = n * 10 + static_cast<uint32_t>(*p - '0');
  }
  return n >= 1 && n <= kMaxPauseKeyMinutes ? PauseRequest{PauseRequest::kPause, n} : kNo;
}

size_t writePauseJson(const PauseTimer::State& s, char* out, size_t cap) {
  char left[12] = "null";
  if (s.blocking || s.timed) snprintf(left, sizeof(left), "%lu", static_cast<unsigned long>(s.secondsLeft));
  const int n =
      snprintf(out, cap, "{\"blocking\":%s,\"secondsLeft\":%s}", s.blocking ? "true" : "false", left);
  return n > 0 && static_cast<size_t>(n) < cap ? static_cast<size_t>(n) : 0;
}

}  // namespace clients
