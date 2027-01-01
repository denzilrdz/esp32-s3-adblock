#pragma once
// What the dashboard's /api/follow routes decide and say (ARCHITECTURE.md §8.7), for the device
// (src/web/dashboard_follow.cpp) and the simulated board (tools/sim_board). A board has one role: with
// a key it is a main board and only answers, with a main board it follows and only asks. So there are
// no chains and no circles. Web task only.

#include "follow/follower.h"
#include "follow/source.h"
#include "util/compact_json.h"

namespace follow {

constexpr const char* kLocked =
    "this blocker follows another one, so change this on the main blocker, or stop following first; "
    "nothing changed";  // with 409

// Behind the text of a "start again" that has lost entries, on a board with a key.
constexpr const char* kPairAgain =
    "; a second blocker gets nothing from here until you make a new key: it still has its full list, so "
    "export the settings there first, then pair again";

struct Said {
  int code;
  const char* text;
};

class Service {
 public:
  Service(Source& source, Follower& follower, const hal::IClock& clock)
      : source_(source), follower_(follower), clock_(clock) {}

  void begin() {
    source_.begin();
    follower_.begin();
  }

  // Copied things can't be edited here: 409 with kLocked.
  bool locked() const { return follower_.on(); }
  bool stale() const { return follower_.stale(); }
  const char* role() const { return follower_.on() ? "follower" : source_.hasKey() ? "main" : "none"; }
  void changed() { source_.changed(); }
  uint32_t retryAfterSeconds(uint32_t clientIp) { return source_.retryAfterSeconds(clientIp); }
  // Between two requests; true: restart now for what was copied (Follower::tick()).
  bool tick(IBoard& board) { return follower_.tick(board); }

  // A list that can't be read is started again with what could be read. After that it counts as complete, and
  // a follower would drop the rest, perhaps the last good copy: so none gets anything before there is a
  // new key. `start` does it and returns whether entries are lost. False: not started, nothing changed.
  template <typename Start>
  bool startAgain(Start start) {
    if (!source_.holdBack()) return false;
    if (!start()) source_.goOn();
    return true;
  }
  const char* pairAgain() const { return source_.hasKey() ? kPairAgain : ""; }

  Said makeKey(IBoard& board, char (&key)[kKeyText]);
  Said removeKey();
  // `ownIp` in host byte order; `hostname` without .local.
  Said start(IBoard& board, const char* address, const char* key, uint32_t ownIp, const char* hostname);
  Said stop();
  Said now(bool takeEmpty);
  // The public route. 200: `out` is the answer, else `text`.
  Said pull(uint32_t clientIp, const char* hex, size_t len, IBoard& board, util::TextBlock& out);

  template <typename Buffer>
  bool writeStatus(Buffer& out) const;

 private:
  Source& source_;
  Follower& follower_;
  const hal::IClock& clock_;
};

template <typename Buffer>
bool Service::writeStatus(Buffer& out) const {
  const auto quoted = [](const char* s) { return util::JsonQuoted{s, strlen(s)}; };
  util::CompactJson<Buffer> j(out, 768);
  j << "{\"role\":\"" << role() << "\"";
  if (source_.hasKey()) {
    const Source::Seen& s = source_.seen();
    j << ",\"main\":{\"storageReset\":" << (source_.storageReset() ? "true" : "false") << ",\"seen\":";
    if (s.any) {
      char ip[16];
      snprintf(ip, sizeof(ip), "%u.%u.%u.%u", static_cast<unsigned>(s.ip >> 24),
               static_cast<unsigned>(s.ip >> 16 & 255), static_cast<unsigned>(s.ip >> 8 & 255),
               static_cast<unsigned>(s.ip & 255));
      j << "{\"ago\":" << static_cast<uint32_t>((clock_.monotonicMs() - s.atMs) / 1000) << ",\"ip\":\"" << ip
        << "\",\"host\":" << quoted(s.host) << ",\"version\":" << quoted(s.version)
        << ",\"upToDate\":" << (s.upToDate ? "true" : "false")
        << ",\"refused\":" << (s.refused != Reason::kNone ? "true" : "false") << "}";
    } else {
      j << "null";
    }
    j << "}";
  }
  if (follower_.on() || follower_.connecting()) {
    const Follower::Status s = follower_.status();
    j << ",\"follow\":{\"address\":" << quoted(s.address)
      << ",\"connecting\":" << (follower_.connecting() ? "true" : "false") << ",\"state\":\""
      << noteCode(s.note) << "\",\"text\":" << quoted(noteText(s.note)) << ",\"okAgo\":";
    if (s.everOk)
      j << s.okAgoS;
    else
      j << "null";
    j << ",\"changedAgo\":";
    if (s.changed)
      j << s.changedAgoS;
    else
      j << "null";
    j << ",\"next\":" << s.nextS << ",\"stale\":" << (follower_.stale() ? "true" : "false")
      << ",\"mainVersion\":" << quoted(s.mainVersion)
      << ",\"mainUploaded\":" << (s.mainUploaded ? "true" : "false") << "}";
  }
  j << "}";
  return j.ok();
}

}  // namespace follow
