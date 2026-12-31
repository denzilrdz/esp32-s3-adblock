// A simulated second blocker for a computer: the routes of the dashboard that following needs, on top
// of tools/sim_board/board.h. tools/test_sim_board.py runs two of them against each other,
// tools/follow_board.py one against a real board. Built by tools/sim_board/build.py.
//
// It is a test tool: one request at a time, no DNS, no Wi-Fi. What is not in the firmware is below /sim/.

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <chrono>
#include <csignal>
#include <cstdarg>
#include <ctime>
#include <random>

#include "board.h"
#include "disk.h"

namespace {

struct Options {
  std::string state, hostname = "s3adblock-sim", version = "1.0.0", password, connect, bind = "127.0.0.1",
                                                                                      ip = "192.168.99.2";
  int port = 0, speed = 1, uptime = 3600, dieAfter = -1;
} opt;

struct Clock final : hal::IClock {
  std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
  int64_t from = time(nullptr);
  uint64_t extraMs = 0;
  uint64_t monotonicMs() const override {
    const auto real =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
    return static_cast<uint64_t>(real.count()) * static_cast<uint64_t>(opt.speed) + extraMs;
  }
  bool wallClockSynced() const override { return true; }
  int64_t unixTime() const override { return from + static_cast<int64_t>(monotonicMs() / 1000); }
  util::CivilTime localTimeAt(int64_t t) const override { return util::civilFromUnix(t, 0); }
};

struct Random final : hal::IRandom {
  std::random_device device;
  uint32_t next32() override { return device(); }
};

struct Log final : hal::ILogger {
  void vlog(hal::LogLevel, const char* tag, const char* fmt, va_list args) override {
    fprintf(stderr, "[%s] ", tag);
    vfprintf(stderr, fmt, args);
    fputc('\n', stderr);
  }
  bool enabled(hal::LogLevel) const override { return true; }
};

void setTimeouts(int fd) {
  const timeval t = {1, 0};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof(t));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &t, sizeof(t));
}

// Port 80 of the main board, or what --connect says instead.
struct Link final : hal::ILink {
  int fd = -1;
  bool resolve(const char* name, uint32_t& ip) override {
    addrinfo hints = {}, *found = nullptr;
    hints.ai_family = AF_INET;
    if (getaddrinfo(name, nullptr, &hints, &found) != 0 || !found) return false;
    ip = ntohl(reinterpret_cast<sockaddr_in*>(found->ai_addr)->sin_addr.s_addr);
    freeaddrinfo(found);
    return true;
  }
  bool open(uint32_t ip) override {
    sockaddr_in to = {};
    to.sin_family = AF_INET;
    to.sin_addr.s_addr = htonl(ip);
    to.sin_port = htons(80);
    if (!opt.connect.empty()) {
      const size_t colon = opt.connect.find(':');
      inet_pton(AF_INET, opt.connect.substr(0, colon).c_str(), &to.sin_addr);
      to.sin_port = htons(static_cast<uint16_t>(atoi(opt.connect.c_str() + colon + 1)));
    }
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;
    const int flags = fcntl(fd, F_GETFL);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    if (connect(fd, reinterpret_cast<sockaddr*>(&to), sizeof(to)) != 0) {
      pollfd p = {fd, POLLOUT, 0};
      int error = 0;
      socklen_t n = sizeof(error);
      if (errno != EINPROGRESS || ::poll(&p, 1, 3000) != 1 ||
          getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &n) != 0 || error) {
        close();
        return false;
      }
    }
    fcntl(fd, F_SETFL, flags);
    setTimeouts(fd);
    return true;
  }
  static int result(ssize_t n) {
    if (n >= 0) return static_cast<int>(n);
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR ? kNothingYet : kError;
  }
  int write(const char* data, size_t len) override { return result(send(fd, data, len, 0)); }
  int read(char* data, size_t cap) override { return result(recv(fd, data, cap, 0)); }
  void close() override {
    if (fd >= 0) ::close(fd);
    fd = -1;
  }
};

struct Request {
  std::string method, path, body, authorization;
  bool ownPage = false;  // X-Requested-With: adblock
  uint32_t from = 0;
};
struct Response {
  int code = 200;
  std::string body = {}, type = "text/plain", extra = {};
};

std::string arg(const std::string& form, const std::string& key) {
  size_t at = 0;
  while (at <= form.size()) {
    size_t end = form.find('&', at);
    if (end == std::string::npos) end = form.size();
    if (form.compare(at, key.size() + 1, key + "=") == 0) {
      std::string out;
      for (size_t i = at + key.size() + 1; i < end; i++) {
        if (form[i] == '%' && i + 2 < end) {
          out += static_cast<char>(strtol(form.substr(i + 1, 2).c_str(), nullptr, 16));
          i += 2;
        } else {
          out += form[i] == '+' ? ' ' : form[i];
        }
      }
      return out;
    }
    at = end + 1;
  }
  return "";
}

std::string base64(const std::string& s) {
  static const char* digits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  for (size_t i = 0; i < s.size(); i += 3) {
    uint32_t v = 0;
    for (size_t k = 0; k < 3; k++) v = v << 8 | (i + k < s.size() ? static_cast<uint8_t>(s[i + k]) : 0);
    for (size_t k = 0; k < 4; k++) out += i + k > s.size() ? '=' : digits[v >> (18 - 6 * k) & 63];
  }
  return out;
}

struct Text {  // for util::CompactJson
  std::string s;
  size_t length() const { return s.size(); }
  bool reserve(size_t) { return true; }
  bool concat(const char* d, size_t n) {
    s.append(d, n);
    return true;
  }
};

class Server {
 public:
  Server() : files_(opt.state + "/files"), settings_(opt.state + "/settings") {
    clock_.extraMs = static_cast<uint64_t>(opt.uptime) * 1000;
    boot();
  }

  void boot() {
    board_.reset();
    board_ = std::make_unique<sim::Board>(files_, settings_, clock_, random_, link_, log_,
                                          util::Memory{malloc, free}, opt.version.c_str(), opt.hostname.c_str());
    board_->begin();
    board_->beforeSave = [](follow::Part) {
      if (opt.dieAfter == 0) _exit(9);  // the power fails after so many parts of a copy
      opt.dieAfter -= opt.dieAfter > 0;
      return true;
    };
  }

  // What the two tasks of a board do in between.
  void tasks() {
    in_addr own;
    inet_pton(AF_INET, opt.ip.c_str(), &own);
    board_->follower.poll(ntohl(own.s_addr));
    if (!board_->follower.tick(*board_)) return;
    restarts_++;
    boot();
  }

  Response handle(const Request& r) {
    if (r.path == "/api/follow/pull" && r.method == "POST") return pull(r);
    if (!opt.password.empty() && r.authorization != "Basic " + base64("admin:" + opt.password))
      return {401, "log in first"};
    if (r.method == "GET") return get(r.path);
    if (!r.ownPage) return {403, "missing header"};
    return post(r);
  }

 private:
  static Response said(const follow::Said& s) { return {s.code, s.text}; }

  Response pull(const Request& r) {
    if (!r.ownPage) return {403, "missing header"};  // as postChecks() of the firmware
    util::TextBlock out(util::Memory{malloc, free});
    const std::string m = arg(r.body, "m");
    const follow::Said s = board_->service.pull(r.from, m.data(), m.size(), *board_, out);
    if (s.code != 200) return said(s);
    Response a{200, std::string(out.data(), out.size()), "application/octet-stream"};
    if (tamper_ == "flip") a.body[a.body.size() / 2] ^= 1;
    if (tamper_ == "record") recorded_ = a.body, tamper_ = "replay";
    if (tamper_ == "replay") a.body = recorded_;
    if (tamper_ == "cut") a.extra = "cut";
    if (tamper_ == "redirect") a.code = 302, a.extra = "Location: http://192.168.99.9/\r\n";
    return a;
  }

  Response get(const std::string& path) {
    if (path == "/api/follow") {
      Text t;
      board_->service.writeStatus(t);
      return {200, t.s, "application/json"};
    }
    if (path == "/api/settings/export") {
      follow::Collected c;
      board_->collect(c);
      util::TextBlock t(util::Memory{malloc, free});
      config::BackupMeta meta;
      meta.firmware = opt.version.c_str();
      meta.hostname = opt.hostname.c_str();
      config::writeBackup(c.data, meta, t);
      return {200, std::string(t.data(), t.size()), "application/json"};
    }
    if (path == "/api/health")
      return {200, board_->follower.stale() ? "{\"issues\":[\"follow_stale\"]}" : "{\"issues\":[]}",
              "application/json"};
    if (path == "/sim/restarts") return {200, std::to_string(restarts_)};
    return {404, "not found"};
  }

  Response post(const Request& r) {
    follow::Service& f = board_->service;
    const auto locked = [&] { return f.locked(); };
    f.changed();
    if (r.path == "/api/follow/key") {
      char key[follow::kKeyText];
      const follow::Said s = f.makeKey(*board_, key);
      return s.code == 200 ? Response{200, std::string("{\"key\":\"") + key + "\"}", "application/json"} : said(s);
    }
    if (r.path == "/api/follow/key/remove") return said(f.removeKey());
    if (r.path == "/api/follow/start") {
      in_addr own;
      inet_pton(AF_INET, opt.ip.c_str(), &own);
      return said(f.start(*board_, arg(r.body, "address").c_str(), arg(r.body, "key").c_str(),
                          ntohl(own.s_addr), opt.hostname.c_str()));
    }
    if (r.path == "/api/follow/stop") return said(f.stop());
    if (r.path == "/api/follow/now") return said(f.now(arg(r.body, "empty") == "1"));
    if (r.path == "/api/rules/add" || r.path == "/api/rules/remove") {
      if (locked()) return {409, follow::kLocked};
      const std::string d = arg(r.body, "d");
      const bool allow = arg(r.body, "list") == "allow";
      const auto st = r.path == "/api/rules/add" ? board_->store.add(allow, {d.data(), d.size()})
                                                 : board_->store.remove(allow, {d.data(), d.size()});
      return st == rules::RuleStatus::kOk ? Response{200, "ok"} : Response{400, "refused"};
    }

    if (r.path == "/api/settings/import") {  // a multipart form with only that file, as curl -F sends it
      if (locked()) return {409, follow::kLocked};
      const size_t from = r.body.find("\r\n\r\n"), to = r.body.rfind("\r\n--");
      if (from == std::string::npos || to == std::string::npos || to < from + 4) return {400, "no file"};
      const std::string file = r.body.substr(from + 4, to - from - 4);
      config::Backup b;
      char why[config::kMaxWhy];
      if (!config::parseBackup(file.data(), file.size(), board_->config, b, why, sizeof(why),
                               util::Memory{malloc, free}))
        return {400, why};
      for (size_t i = 0; i < follow::kParts; i++) {
        const bool there[] = {b.hasSettings, b.hasBlocklistUrl, b.hasBlocklistTime, b.hasBlockRules && b.hasAllowRules,
                              b.hasBans,     b.hasNames,        b.hasRewrites,      b.hasProfiles};
        if (there[i] && !board_->save(static_cast<follow::Part>(i), b)) return {500, "not saved"};
      }
      return {200, "ok"};
    }

    if (r.path == "/api/rewrites/reset" || r.path == "/api/bans/reset" || r.path == "/api/devices/reset" ||
        r.path == "/api/profiles/reset") {
      if (locked()) return {409, follow::kLocked};
      bool lost = false;
      const bool begun = f.startAgain([&] {
        bool readable = false;
        if (r.path == "/api/rewrites/reset")
          return lost = board_->rewrites.startAgain() == rules::RewriteStore::StartAgain::kDone;
        if (r.path == "/api/profiles/reset")
          return lost = board_->profiles.startAgain() == family::ProfileStore::StartAgain::kDone;
        const auto st = board_->devices.startAgain(r.path == "/api/bans/reset", readable);
        return lost = st == clients::DeviceStatus::kOk && !readable;
      });
      if (!begun) return {507, "not saved"};
      return lost ? Response{200, std::string("started again") + f.pairAgain()} : Response{409, "not started"};
    }

    // Not in the firmware.
    if (r.path == "/sim/set") {
      if (config::setField(board_->config, arg(r.body, "k").c_str(), arg(r.body, "v").c_str()) !=
              config::SetResult::kOk ||
          !config::save(settings_, board_->config))
        return {400, "refused"};
      return {200, "ok"};
    }
    if (r.path == "/sim/restart") {
      boot();
      return {200, "ok"};
    }
    if (r.path == "/sim/tamper") {
      tamper_ = arg(r.body, "how");  // flip, record, cut, redirect or nothing
      return {200, "ok"};
    }
    if (r.path == "/sim/storage") {
      board_->storage = arg(r.body, "ok") == "1";
      return {200, "ok"};
    }
    if (r.path == "/sim/trial") {
      board_->trial = arg(r.body, "on") == "1";
      return {200, "ok"};
    }
    return {404, "not found"};
  }

  sim::DiskFiles files_;
  sim::DiskSettings settings_;
  Clock clock_;
  Random random_;
  Link link_;
  Log log_;
  std::unique_ptr<sim::Board> board_;
  int restarts_ = 0;
  std::string tamper_, recorded_;
};

bool readRequest(int fd, Request& r) {
  std::string in;
  size_t head = std::string::npos, length = 0;
  char buf[4096];
  const time_t until = time(nullptr) + 10;
  while (head == std::string::npos || in.size() < head + 4 + length) {
    const ssize_t n = recv(fd, buf, sizeof(buf), 0);
    if (n <= 0 || time(nullptr) > until || in.size() > config::kMaxBackupBytes + 8192) return false;
    in.append(buf, static_cast<size_t>(n));
    if (head != std::string::npos || (head = in.find("\r\n\r\n")) == std::string::npos) continue;
    std::string lines = in.substr(0, head);
    for (char& c : lines) c = static_cast<char>(tolower(c));
    const size_t at = lines.find("\r\ncontent-length:");
    if (at != std::string::npos) length = strtoul(lines.c_str() + at + 17, nullptr, 10);
    if (length > config::kMaxBackupBytes) return false;
    r.ownPage = lines.find("\r\nx-requested-with: adblock") != std::string::npos;
    const size_t auth = lines.find("\r\nauthorization: ");
    if (auth != std::string::npos) r.authorization = in.substr(auth + 17, in.find("\r\n", auth + 2) - auth - 17);
  }
  const size_t a = in.find(' '), b = in.find(' ', a + 1);
  if (a == std::string::npos || b == std::string::npos) return false;
  r.method = in.substr(0, a);
  r.path = in.substr(a + 1, b - a - 1);
  r.body = in.substr(head + 4, length);
  return true;
}

void answer(int fd, const Response& r) {
  const bool cut = r.extra == "cut";
  std::string out = "HTTP/1.1 " + std::to_string(r.code) + " X\r\nContent-Type: " + r.type +
                    "\r\nContent-Length: " + std::to_string(r.body.size()) + "\r\n" + (cut ? "" : r.extra) +
                    "Connection: close\r\n\r\n";
  out += cut ? r.body.substr(0, r.body.size() / 2) : r.body;
  for (size_t at = 0; at < out.size();) {
    const ssize_t n = send(fd, out.data() + at, out.size() - at, 0);
    if (n <= 0) return;
    at += static_cast<size_t>(n);
  }
}

}  // namespace

int main(int argc, char** argv) {
  const std::map<std::string, std::string*> texts = {
      {"--state", &opt.state},     {"--hostname", &opt.hostname}, {"--version", &opt.version},
      {"--connect", &opt.connect}, {"--bind", &opt.bind},         {"--ip", &opt.ip}};
  const std::map<std::string, int*> numbers = {
      {"--port", &opt.port},
                                              {"--speed", &opt.speed},
                                              {"--uptime", &opt.uptime},
                                              {"--die-after", &opt.dieAfter}};
  for (int i = 1; i + 1 < argc; i += 2) {
    if (texts.count(argv[i]))
      *texts.at(argv[i]) = argv[i + 1];
    else if (numbers.count(argv[i]))
      *numbers.at(argv[i]) = atoi(argv[i + 1]);
    else
      return fprintf(stderr, "unknown option %s\n", argv[i]), 2;
  }
  // Not an option: everybody on this computer can read those.
  if (const char* p = getenv("SIM_BOARD_PASSWORD")) opt.password = p;
  if (opt.state.empty()) return fprintf(stderr, "--state <folder> is needed\n"), 2;
  if (opt.bind != "127.0.0.1" && opt.password.empty())
    return fprintf(stderr, "outside of this computer only with SIM_BOARD_PASSWORD\n"), 2;
  signal(SIGPIPE, SIG_IGN);

  const int listening = socket(AF_INET, SOCK_STREAM, 0);
  const int on = 1;
  setsockopt(listening, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
  sockaddr_in at = {};
  at.sin_family = AF_INET;
  at.sin_port = htons(static_cast<uint16_t>(opt.port));
  if (inet_pton(AF_INET, opt.bind.c_str(), &at.sin_addr) != 1 ||
      bind(listening, reinterpret_cast<sockaddr*>(&at), sizeof(at)) != 0 || listen(listening, 8) != 0)
    return perror("listen"), 1;
  socklen_t n = sizeof(at);
  getsockname(listening, reinterpret_cast<sockaddr*>(&at), &n);
  printf("port %d\n", ntohs(at.sin_port));
  fflush(stdout);

  static Server server;
  for (;;) {
    pollfd p = {listening, POLLIN, 0};
    if (::poll(&p, 1, 20) == 1) {
      sockaddr_in from = {};
      socklen_t size = sizeof(from);
      const int fd = accept(listening, reinterpret_cast<sockaddr*>(&from), &size);
      if (fd < 0) continue;
      setTimeouts(fd);
      Request r;
      r.from = ntohl(from.sin_addr.s_addr);
      if (readRequest(fd, r)) answer(fd, server.handle(r));
      close(fd);
    }
    server.tasks();
  }
}
