// Tests for lib/core/follow: a second blocker that copies the rules and settings of the first one. Both
// boards are tools/sim_board/board.h: the real stores and the real code on both sides, with a wire in
// between that can be cut, changed and recorded.

#include <unity.h>

#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "../../tools/sim_board/board.h"
#include "fakes/capturing_logger.h"
#include "fakes/fake_clock.h"
#include "fakes/fake_random.h"
#include "fakes/heap_memory.h"
#include "fakes/mem_file_system.h"
#include "fakes/mem_kv_store.h"
#include "follow/service.h"

using follow::Follower;
using follow::Note;
using follow::PairingKey;
using follow::Part;

namespace {

constexpr uint32_t kMainIp = 0xC0A80105, kOwnIp = 0xC0A80106;  // 192.168.1.5 and .6

std::vector<uint8_t> hex(const char* s) {
  std::vector<uint8_t> v;
  for (; *s; s += 2) v.push_back(static_cast<uint8_t>(std::stoi(std::string(s, 2), nullptr, 16)));
  return v;
}

uint32_t ip(unsigned last) {
  const uint8_t bytes[4] = {192, 168, 1, static_cast<uint8_t>(last)};
  uint32_t v;
  memcpy(&v, bytes, 4);
  return v;
}

// One connection to `server`, which gets the whole request and returns the whole response.
struct Wire final : hal::ILink {
  std::function<std::string(const std::string&)> server;
  std::function<void()> onRead;
  std::map<std::string, uint32_t> names;
  uint32_t openedIp = 0;
  int opened = 0, closed = 0;
  bool reachable = true;
  size_t chunk = 700, cutAt = SIZE_MAX;
  std::string request, response;
  size_t sent = 0;

  bool resolve(const char* name, uint32_t& out) override {
    const auto it = names.find(name);
    if (it == names.end()) return false;
    out = it->second;
    return true;
  }
  bool open(uint32_t to) override {
    openedIp = to;
    if (!reachable) return false;
    opened++;
    request.clear();
    response.clear();
    sent = 0;
    return true;
  }
  int write(const char* data, size_t len) override {
    const size_t n = len < chunk ? len : chunk;
    request.append(data, n);
    return static_cast<int>(n);
  }
  int read(char* data, size_t cap) override {
    if (onRead) onRead();
    if (response.empty()) response = server ? server(request) : "";
    const size_t end = response.size() < cutAt ? response.size() : cutAt;
    size_t n = end - sent;
    if (n > cap) n = cap;
    if (n > chunk) n = chunk;
    memcpy(data, response.data() + sent, n);
    sent += n;
    return static_cast<int>(n);  // 0: closed
  }
  void close() override { closed++; }
};

std::string http(int code, const std::string& body) {
  return "HTTP/1.1 " + std::to_string(code) +
         " X\r\nContent-Type: application/octet-stream\r\nContent-Length: " + std::to_string(body.size()) +
         "\r\nConnection: close\r\n\r\n" + body;
}

struct Device {  // what outlasts a restart, and a board on it
  MemFileSystem fs;
  MemKvStore kv;
  FakeClock clock;
  FakeRandom random;
  CapturingLogger log;
  Wire wire;
  const char* version;
  const char* hostname;
  std::unique_ptr<sim::Board> b;

  Device(const char* v, const char* host, uint32_t seed) : version(v), hostname(host) {
    for (uint32_t i = 0; i < seed; i++) random.next32();
    clock.setSynced(true);
    clock.setLocal(2026, 12, 30, 12, 0);
    boot();
    clock.advanceSeconds(3600);
  }
  void boot() {
    b.reset();
    b = std::make_unique<sim::Board>(fs, kv, clock, random, wire, log, HeapMemory::get(), version, hostname);
    b->begin();
  }
  void rule(const char* name, bool allow = false) {
    TEST_ASSERT_TRUE(b->store.add(allow, {name, strlen(name)}) == rules::RuleStatus::kOk);
    b->service.changed();
  }
  bool has(const char* name, bool allow = false) const {
    return b->store.list(allow)->contains({name, strlen(name)});
  }
  void name(uint32_t at, const char* n) {
    clients::DeviceKey k;
    k.ip = at;
    b->devices.checkBanned(at);  // only one that has been seen can get a name
    const clients::DeviceType type = clients::DeviceType::kNone;
    TEST_ASSERT_TRUE(b->devices.setName(k, n, strlen(n), &type) == clients::DeviceStatus::kOk);
    b->service.changed();
  }
  void rewrite(const char* from, const char* to) {
    bool failed = false;
    TEST_ASSERT_TRUE(b->rewrites.add(from, to, rules::RewriteTable::kForGood, failed) ==
                     rules::RewriteStatus::kAdded);
    b->service.changed();
  }
  void set(const char* key, const char* value) {
    TEST_ASSERT_TRUE(config::setField(b->config, key, value) == config::SetResult::kOk);
    TEST_ASSERT_TRUE(config::save(kv, b->config));
    b->service.changed();
  }
  std::string text() {  // everything it has, as a settings file
    follow::Collected c;
    b->collect(c);
    config::BackupMeta meta;
    meta.keep = follow::sentSetting;
    util::TextBlock t(HeapMemory::get());
    config::writeBackup(c.data, meta, t);
    return str(t);
  }
};

struct Pair {
  Device main{"1.0.0", "s3adblock", 0}, second{"1.0.0", "s3adblock-2", 1000};
  char key[follow::kKeyText] = "";
  int served = 0;
  std::string lastRequest;                       // the form body
  std::function<void(std::string&)> onResponse;  // on the way back

  Pair() {
    second.wire.server = [this](const std::string& r) { return serve(r); };
    second.wire.names["s3adblock.local"] = kMainIp;
  }
  std::string serve(const std::string& r) {
    served++;
    TEST_ASSERT_EQUAL(0, r.find("POST /api/follow/pull HTTP/1.1\r\nHost: "));
    lastRequest = r.substr(r.find("\r\n\r\n") + 4);
    return answer(lastRequest);
  }
  std::string answer(const std::string& form, uint32_t from = kOwnIp) {
    TEST_ASSERT_EQUAL(0, form.find("m="));
    util::TextBlock out(HeapMemory::get());
    const follow::Said s = main.b->service.pull(from, form.data() + 2, form.size() - 2, *main.b, out);
    std::string response = http(s.code, s.code == 200 ? str(out) : s.text);
    if (onResponse) onResponse(response);
    return response;
  }
  void makeKey() { TEST_ASSERT_EQUAL(200, main.b->service.makeKey(*main.b, key).code); }
  follow::Said start(const char* address = "192.168.1.5") {
    return second.b->service.start(*second.b, address, key, kOwnIp, second.hostname);
  }
  // Both clocks, then what the two tasks of the follower do. True: it wants to restart.
  bool pass(uint32_t seconds = 0) {
    main.clock.advanceSeconds(seconds);
    second.clock.advanceSeconds(seconds);
    second.b->follower.poll(kOwnIp);
    return second.b->follower.tick(*second.b);
  }
  bool now(bool empty = false) {
    second.b->service.now(empty);
    return pass(6);  // not sooner than Source::kCopyEveryMs
  }
  void pair() {
    makeKey();
    TEST_ASSERT_EQUAL(200, start().code);
    pass();
    expect(Note::kNone);
  }
  void expect(Note n) const {
    TEST_ASSERT_EQUAL_STRING(follow::noteCode(n), follow::noteCode(second.b->follower.status().note));
  }
};

std::string status(sim::Board& b) {
  struct Out {
    std::string s;
    size_t length() const { return s.size(); }
    bool reserve(size_t) { return true; }
    bool concat(const char* d, size_t n) {
      s.append(d, n);
      return true;
    }
  } out;
  TEST_ASSERT_TRUE(b.service.writeStatus(out));
  return out.s;
}

void has(const std::string& text, const char* part) {
  TEST_ASSERT_TRUE_MESSAGE(text.find(part) != std::string::npos, (std::string(part) + " in " + text).c_str());
}

}  // namespace

void setUp() {
  HeapMemory::reset();
}
void tearDown() {}

// ---- Key and format

// The test cases 13 to 16 of the GCM specification (McGrew and Viega), all for 256-bit keys.
void test_software_gcm_against_published_vectors() {
  struct Case {
    const char *key, *nonce, *aad, *plain, *cipher, *tag;
  };
  const char* zeroKey = "0000000000000000000000000000000000000000000000000000000000000000";
  const char* key = "feffe9928665731c6d6a8f9467308308feffe9928665731c6d6a8f9467308308";
  const char* plain =
      "d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a721c3c0c95956809532fcf0e2449a6b525"
      "b16aedf5aa0de657ba637b391aafd255";
  const char* cipher =
      "522dc1f099567d07f47f37a32a84427d643a8cdcbfe5c0c97598a2bd2555d1aa8cb08e48590dbb3da7b08b1056828838"
      "c5f61e6393ba7a0abcc9f662898015ad";
  const std::string plain60(plain, 120), cipher60(cipher, 120);
  const Case cases[] = {
      {zeroKey, "000000000000000000000000", "", "", "", "530f8afbc74536b9a963b4f1c4cb738b"},
      {zeroKey, "000000000000000000000000", "", "00000000000000000000000000000000",
       "cea7403d4d606b6e074ec5d3baf39d18", "d0d1c8a799996bf0265b98b5d48ab919"},
      {key, "cafebabefacedbaddecaf888", "", plain, cipher, "b094dac5d93471bdec1a502270e3cc6c"},
      {key, "cafebabefacedbaddecaf888", "feedfacedeadbeeffeedfacedeadbeefabaddad2", plain60.c_str(),
       cipher60.c_str(), "76fc6ece0f4e1768cddf8853bb2d551b"},
  };
  sim::SoftGcm gcm;
  for (const Case& c : cases) {
    const auto k = hex(c.key), n = hex(c.nonce), a = hex(c.aad), want = hex(c.cipher), tag = hex(c.tag);
    auto data = hex(c.plain);
    const auto clear = data;
    uint8_t t[16];
    TEST_ASSERT_TRUE(gcm.seal(k.data(), n.data(), a.data(), a.size(), data.data(), data.size(), t));
    TEST_ASSERT_TRUE(data == want);
    TEST_ASSERT_EQUAL_MEMORY(tag.data(), t, 16);
    TEST_ASSERT_TRUE(gcm.open(k.data(), n.data(), a.data(), a.size(), data.data(), data.size(), t));
    TEST_ASSERT_TRUE(data == clear);
    t[15] ^= 1;
    data = want;
    TEST_ASSERT_FALSE(gcm.open(k.data(), n.data(), a.data(), a.size(), data.data(), data.size(), t));
    for (const uint8_t v : data) TEST_ASSERT_EQUAL(0, v);
  }
}

void test_key_text() {
  FakeRandom random;
  for (int i = 0; i < 50; i++) {
    const PairingKey key = follow::makeKey(random);
    char text[follow::kKeyText];
    follow::formatKey(key, text);
    TEST_ASSERT_EQUAL(34, strlen(text));
    PairingKey back;
    TEST_ASSERT_TRUE(follow::parseKey(text, strlen(text), back));
    TEST_ASSERT_EQUAL_MEMORY(key.bytes, back.bytes, 16);
    // As people type it.
    std::string typed = " ";
    for (const char c : std::string(text)) {
      if (c == '-')
        typed += "  ";
      else if (c == '0')
        typed += 'o';
      else if (c == '1')
        typed += i % 2 ? 'I' : 'l';
      else
        typed += static_cast<char>(tolower(c));
    }
    typed += "\n";
    PairingKey again;
    TEST_ASSERT_TRUE(follow::parseKey(typed.data(), typed.size(), again));
    TEST_ASSERT_EQUAL_MEMORY(key.bytes, again.bytes, 16);
    // One wrong character is noticed (12 check bits: all but one in 4096).
    std::string wrong = text;
    wrong[0] = wrong[0] == 'A' ? 'B' : 'A';
    PairingKey untouched = key;
    TEST_ASSERT_FALSE(follow::parseKey(wrong.data(), wrong.size(), untouched));
    TEST_ASSERT_EQUAL_MEMORY(key.bytes, untouched.bytes, 16);
    TEST_ASSERT_FALSE(follow::parseKey(text, strlen(text) - 1, back));
    TEST_ASSERT_FALSE(follow::parseKey((std::string(text) + "0").data(), 35, back));
  }
  PairingKey k;
  TEST_ASSERT_FALSE(follow::parseKey("", 0, k));
  TEST_ASSERT_FALSE(follow::parseKey("U", 1, k));  // not one of the 32
  TEST_ASSERT_FALSE(follow::parseKey("\0", 1, k));
}

void test_the_two_directions_have_their_own_keys() {
  const PairingKey a = {{1}}, b = {{2}};
  const follow::DirectionKeys x = follow::deriveKeys(a), y = follow::deriveKeys(b);
  TEST_ASSERT_TRUE(memcmp(x.request, x.reply, 32) != 0);
  TEST_ASSERT_TRUE(memcmp(x.request, y.request, 32) != 0);
}

void test_request_and_reply() {
  sim::SoftGcm gcm;
  FakeRandom random;
  const follow::DirectionKeys keys = follow::deriveKeys(follow::makeKey(random));
  follow::Request q, got;
  memset(q.challenge, 7, 16);
  memset(q.token, 8, 16);
  memset(q.revision, 9, 32);
  q.counter = 0x1122334455667788ULL;
  strcpy(q.version, "1.0.0");
  strcpy(q.host, "bad\"\n<name>");
  char text[follow::kRequestHex + 1];
  TEST_ASSERT_TRUE(follow::sealRequest(gcm, keys, random, q, text));
  TEST_ASSERT_TRUE(follow::openRequest(gcm, keys, text, follow::kRequestHex, got));
  TEST_ASSERT_EQUAL_MEMORY(q.challenge, got.challenge, 16);
  TEST_ASSERT_EQUAL_MEMORY(q.token, got.token, 16);
  TEST_ASSERT_EQUAL_MEMORY(q.revision, got.revision, 32);
  TEST_ASSERT_TRUE(q.counter == got.counter);
  TEST_ASSERT_EQUAL_STRING("1.0.0", got.version);
  TEST_ASSERT_EQUAL_STRING("bad\"?<name>", got.host);  // printable only; the page still has to escape it
  // Every single character matters, and so does the length.
  for (size_t i = 0; i < follow::kRequestHex; i++) {
    std::string bad = text;
    bad[i] = bad[i] == '0' ? '1' : '0';
    TEST_ASSERT_FALSE(follow::openRequest(gcm, keys, bad.data(), bad.size(), got));
    bad[i] = 'x';
    TEST_ASSERT_FALSE(follow::openRequest(gcm, keys, bad.data(), bad.size(), got));
  }
  TEST_ASSERT_FALSE(follow::openRequest(gcm, keys, text, follow::kRequestHex - 2, got));

  util::TextBlock out(HeapMemory::get());
  follow::ReplyHead head, read;
  head.reply = follow::Reply::kData;
  head.flags = follow::ReplyHead::kUploaded;
  head.uptimeS = 77;
  head.counter = 5;
  strcpy(head.version, "1.0.1");
  TEST_ASSERT_TRUE(follow::beginReply(out, 5));
  TEST_ASSERT_TRUE(out.append("hello", 5));
  TEST_ASSERT_TRUE(follow::sealReply(gcm, keys, random, q.challenge, head, out));
  const std::string sealed = str(out);
  TEST_ASSERT_EQUAL(follow::kReplyOverhead + 5, sealed.size());
  TEST_ASSERT_TRUE(sealed.find("hello") == std::string::npos);
  const auto opens = [&](std::string m, const uint8_t (&challenge)[16]) {
    const char* t = nullptr;
    size_t n = 0;
    const bool ok = follow::openReply(gcm, keys, challenge, &m[0], m.size(), read, t, n);
    return ok && std::string(t, n) == "hello";
  };
  TEST_ASSERT_TRUE(opens(sealed, q.challenge));
  TEST_ASSERT_EQUAL(77, read.uptimeS);
  TEST_ASSERT_EQUAL_STRING("1.0.1", read.version);
  TEST_ASSERT_TRUE(read.flags == follow::ReplyHead::kUploaded && read.counter == 5);
  for (size_t i = 0; i < sealed.size(); i++) {
    std::string bad = sealed;
    bad[i] ^= 4;
    TEST_ASSERT_FALSE(opens(bad, q.challenge));
  }
  TEST_ASSERT_FALSE(opens(sealed.substr(0, sealed.size() - 1), q.challenge));
  TEST_ASSERT_FALSE(opens(sealed.substr(0, 20), q.challenge));
  uint8_t other[16];
  memset(other, 6, 16);
  TEST_ASSERT_FALSE(opens(sealed, other));  // the answer to another request
}

void test_addresses() {
  const auto parsed = [](const std::string& s) {
    char out[follow::kMaxAddress + 1];
    return follow::parseAddress(s.data(), s.size(), out) ? std::string(out) : std::string();
  };
  const auto is = [&](const char* typed, const char* want) {
    TEST_ASSERT_EQUAL_STRING_MESSAGE(want, parsed(typed).c_str(), typed);
  };
  is("192.168.1.5", "192.168.1.5");
  is(" http://192.168.1.5/ ", "192.168.1.5");
  is("10.0.0.1", "10.0.0.1");
  is("172.16.0.1", "172.16.0.1");
  is("S3AdBlock.local", "s3adblock.local");
  is("s3adblock", "s3adblock.local");
  for (const char* bad : {"",
                          " ",
                          "8.8.8.8",
                          "172.32.0.1",
                          "127.0.0.1",
                          "0.0.0.0",
                          "1.2.3",
                          "12345",
                          "example.com",
                          ".local",
                          "a.b.local",
                          "-a.local",
                          "a-.local",
                          "a b",
                          "a@b.local",
                          "https://192.168.1.5",
                          "192.168.1.5:8080",
                          "192.168.1.5/x",
                          "a\r\nX: y",
                          "192.168.1.5\r\nX"})
    is(bad, "");
  is(std::string(57, 'a').c_str(), (std::string(57, 'a') + ".local").c_str());
  is(std::string(58, 'a').c_str(), "");
}

void test_http_head() {
  int status = 0;
  size_t length = 0;
  const auto parse = [&](const std::string& s) {
    return follow::parseHead(s.data(), s.size(), status, length);
  };
  TEST_ASSERT_TRUE(parse("HTTP/1.1 200 OK\r\ncontent-LENGTH:  123 \r\n\r\n"));
  TEST_ASSERT_EQUAL(200, status);
  TEST_ASSERT_EQUAL(123, length);
  for (const char* bad :
       {"", "HTTP/1.1 200 OK\r\n\r\n", "HTTP/2 200 OK\r\nContent-Length: 1\r\n\r\n",
        "HTTP/1.1 2x0 OK\r\nContent-Length: 1\r\n\r\n", "HTTP/1.1 200 OK\r\nContent-Length: -1\r\n\r\n",
        "HTTP/1.1 200 OK\r\nContent-Length: 1x\r\n\r\n", "HTTP/1.1 200 OK\r\nContent-Length:\r\n\r\n",
        "HTTP/1.1 200 OK\r\nContent-Length: 9999999999\r\n\r\n",
        "HTTP/1.1 200 OK\r\nContent-Length: 1\r\nContent-Length: 2\r\n\r\n",
        "HTTP/1.1 200 OK\r\nContent-Length: 1\r\nTransfer-Encoding: chunked\r\n\r\n"})
    TEST_ASSERT_FALSE_MESSAGE(parse(bad), bad);
}

// ---- What is copied

void test_every_setting_is_sorted() {
  // A new key of config::kKeys: decide in lib/core/follow/copy.cpp whether a second blocker takes it.
  // Never a password, a key or anything else secret.
  for (size_t i = 0; i < config::kKeyCount; i++)
    TEST_ASSERT_TRUE_MESSAGE(follow::knownSetting(config::kKeys[i]), config::kKeys[i]);
  for (const char* k :
       {"hostname", "ip_mode", "ip_addr", "log", "auth_pw", "ff_key", "fm_key", "btn_pause", "cpu_mhz"})
    TEST_ASSERT_FALSE_MESSAGE(follow::copiedSetting(k), k);
  TEST_ASSERT_TRUE(follow::copiedSetting("stale"));
  TEST_ASSERT_TRUE(follow::copiedSetting("find_names"));  // off at home means off on both
}

void test_the_two_boards_never_do_it_at_the_same_time() {
  const auto distance = [](int from, int to) { return ((to - from) % 1440 + 1440) % 1440; };
  for (int list = 0; list < 1440; list += 5)
    for (int reboot = 0; reboot < 1440; reboot += 5) {
      const int s = static_cast<int>(follow::shiftMinutes(list, reboot, true));
      TEST_ASSERT_TRUE(s >= 90 && s <= 330 && s % 60 == 30);
      // A restart comes up to 60 minutes after its time, a list needs up to 20.
      for (const auto& p : {std::pair<int, int>{reboot, list + s}, {reboot + s, list}}) {
        TEST_ASSERT_TRUE(distance(p.first, p.second) >= 60);  // the list after the restart
        TEST_ASSERT_TRUE(distance(p.second, p.first) >= 20);  // the restart after the list
      }
    }
  TEST_ASSERT_EQUAL(90, follow::shiftMinutes(120, 120, false));
}

void test_shifted_times() {
  config::Backup in;
  in.blocklistHour = 23;
  in.blocklistMinute = 10;
  in.settings.reboot = {sched::RebootMode::kWeekly, 6, 23, 0};
  strcpy(in.settings.hostname, "other");
  in.settings.logLevel = 3;
  in.settings.cpuMhz = 240;
  in.settings.blockedTtl = 99;
  config::AppConfig own;
  own.cpuMhz = 160;
  TEST_ASSERT_FALSE(follow::sameCopied(in.settings, own));
  config::AppConfig onlyCpu = own;
  onlyCpu.cpuMhz = 240;
  TEST_ASSERT_TRUE(follow::sameCopied(onlyCpu, own));
  follow::adapt(in, own);
  const uint32_t s = follow::shiftMinutes(23 * 60 + 10, 23 * 60, true);
  TEST_ASSERT_EQUAL((23 * 60 + 10 + s) % 1440, in.blocklistHour * 60 + in.blocklistMinute);
  TEST_ASSERT_EQUAL((23 * 60 + s) % 1440, in.settings.reboot.hour * 60 + in.settings.reboot.minute);
  TEST_ASSERT_EQUAL(0, in.settings.reboot.weekday);  // Saturday night becomes Sunday
  TEST_ASSERT_EQUAL_STRING("s3adblock", in.settings.hostname);
  TEST_ASSERT_EQUAL(2, in.settings.logLevel);
  TEST_ASSERT_EQUAL(160, in.settings.cpuMhz);
  TEST_ASSERT_EQUAL(99, in.settings.blockedTtl);
}

void test_everything_is_copied() {
  Pair p;
  p.main.set("cpu_mhz", "160");
  TEST_ASSERT_TRUE(p.main.text().find("cpu_mhz") == std::string::npos);
  p.main.rule("blocked.example");
  p.main.rule("allowed.example", true);
  p.main.name(ip(20), "Tablet");
  clients::DeviceKey k;
  k.ip = ip(21);
  p.main.b->devices.checkBanned(k.ip);
  bool banned = false;
  TEST_ASSERT_TRUE(p.main.b->devices.toggleBan(k, banned) == clients::DeviceStatus::kOk);
  p.main.rewrite("nas.home", "192.168.1.9");
  family::Profile kids;
  kids.setName("Kids", 4);
  kids.addRule(false, "games.example", 13);
  kids.addRule(true, "school.example", 14);
  kids.bedtimes = 1;
  kids.bedtime[0] = {0x3e, 21 * 60, 7 * 60};
  uint8_t id = 0;
  clients::DeviceKey tablet;
  tablet.ip = ip(20);
  TEST_ASSERT_TRUE(p.main.b->profiles.put(kids, id, &tablet, 1) == family::Status::kOk);
  p.main.set("help", "true");
  p.main.set("log", "3");
  p.main.b->url = "https://lists.example/mine.bin";
  p.main.b->hour = 4;
  p.main.b->uploaded = true;
  p.second.rule("own.example");  // replaced: the follower has what the main board has
  p.pair();

  sim::Board& b = *p.second.b;
  TEST_ASSERT_TRUE(p.second.has("blocked.example") && p.second.has("allowed.example", true));
  TEST_ASSERT_FALSE(p.second.has("own.example"));
  clients::DeviceStatus st;
  TEST_ASSERT_EQUAL_STRING("Tablet", b.devices.completeNames(st)->name(0).name);
  TEST_ASSERT_TRUE(b.devices.isBanned(ip(21)));
  TEST_ASSERT_EQUAL(1, b.rewrites.count());
  TEST_ASSERT_EQUAL(1, b.profiles.size());
  TEST_ASSERT_TRUE(b.devices.profileOf(ip(20)) != 0);
  TEST_ASSERT_TRUE(b.config.helpPage);
  TEST_ASSERT_EQUAL(2, b.config.logLevel);
  TEST_ASSERT_EQUAL(240, b.config.cpuMhz);
  TEST_ASSERT_EQUAL_STRING("https://lists.example/mine.bin", b.url.c_str());
  TEST_ASSERT_EQUAL(5 * 60 + 30, b.hour * 60 + b.minute);
  TEST_ASSERT_TRUE(b.follower.status().mainUploaded);

  // Not one write more while nothing changes: not for a poll, not for a start, not for the daily
  // restart, however often.
  const size_t writes = p.second.kv.writes;
  const auto files = p.second.fs.files();
  int changes = 0;
  p.second.fs.onChange = [&] { changes++; };
  for (int i = 0; i < 300; i++) TEST_ASSERT_FALSE(p.pass(300));
  for (int i = 0; i < 3; i++) {
    p.second.boot();
    p.second.b->saved = 0;
    TEST_ASSERT_FALSE(p.pass(300));
    p.expect(Note::kNone);
    TEST_ASSERT_EQUAL(0, p.second.b->saved);
  }
  TEST_ASSERT_EQUAL(writes, p.second.kv.writes);
  TEST_ASSERT_EQUAL(0, changes);
  TEST_ASSERT_TRUE(files == p.second.fs.files());
  // And a poll is cheap for the main board: it made one copy an hour.
  TEST_ASSERT_TRUE(p.main.b->collected < 40);
}

void test_patterns_are_copied_once() {
  Pair p;
  p.main.rule("ads*");
  p.main.rule("a.example");  // the copy has the patterns at the end: no reason to copy again
  p.main.rule("*good*", true);
  p.pair();
  TEST_ASSERT_TRUE(p.second.has("ads*") && p.second.has("a.example") && p.second.has("*good*", true));
  p.second.b->saved = 0;
  p.main.rewrite("nas.home", "192.168.1.9");
  p.pass(300);
  TEST_ASSERT_EQUAL(follow::partBit(Part::kRewrites), p.second.b->saved);
  TEST_ASSERT_TRUE(p.main.b->store.remove(false, {"ads*", 4}) == rules::RuleStatus::kOk);
  p.main.b->service.changed();
  p.pass(300);
  TEST_ASSERT_FALSE(p.second.has("ads*"));
}

void test_an_edit_arrives_and_only_what_changed_is_saved() {
  Pair p;
  p.main.rule("a.example");
  p.main.rewrite("nas.home", "192.168.1.9");
  p.pair();
  p.second.b->saved = 0;
  p.main.rule("b.example");
  p.pass(300);
  TEST_ASSERT_TRUE(p.second.has("b.example"));
  TEST_ASSERT_EQUAL(follow::partBit(Part::kRules), p.second.b->saved);
  // A device that got another address by itself is no change.
  p.main.name(ip(20), "Phone");
  p.pass(300);
  p.second.b->saved = 0;
  p.main.b->arp.table[ip(20)] = 7;
  p.main.b->devices.checkBanned(ip(20));
  p.second.b->arp.table[ip(20)] = 7;
  p.second.b->devices.checkBanned(ip(20));
  p.main.b->arp.table.clear();
  p.main.b->arp.table[ip(33)] = 7;
  p.main.clock.advanceSeconds(10);
  p.main.b->devices.checkBanned(ip(33));
  p.main.b->service.changed();
  const int served = p.served;
  p.pass(300);
  TEST_ASSERT_TRUE(p.served > served);
  TEST_ASSERT_EQUAL(0, p.second.b->saved);
  p.expect(Note::kNone);
  // Removing everything but one: a list may shrink to nothing as long as the board isn't empty.
  TEST_ASSERT_TRUE(p.main.b->store.remove(false, {"a.example", 9}) == rules::RuleStatus::kOk);
  TEST_ASSERT_TRUE(p.main.b->store.remove(false, {"b.example", 9}) == rules::RuleStatus::kOk);
  p.main.b->service.changed();
  p.pass(300);
  TEST_ASSERT_EQUAL(0, p.second.b->store.list(false)->count());
  p.expect(Note::kNone);
}

// ---- Roles and pairing

void test_one_role_each() {
  Pair p;
  TEST_ASSERT_EQUAL_STRING("none", p.main.b->service.role());
  p.makeKey();
  TEST_ASSERT_EQUAL_STRING("main", p.main.b->service.role());
  TEST_ASSERT_EQUAL(409, p.main.b->service.start(*p.main.b, "192.168.1.6", p.key, kMainIp, "s3adblock").code);
  TEST_ASSERT_EQUAL(200, p.start().code);
  char other[follow::kKeyText];
  TEST_ASSERT_EQUAL(409, p.second.b->service.makeKey(*p.second.b, other).code);  // already while it asks
  p.pass();
  TEST_ASSERT_EQUAL_STRING("follower", p.second.b->service.role());
  TEST_ASSERT_TRUE(p.second.b->service.locked());
  TEST_ASSERT_EQUAL(409, p.second.b->service.makeKey(*p.second.b, other).code);
  TEST_ASSERT_EQUAL(409, p.start().code);
  TEST_ASSERT_FALSE(p.main.b->service.locked());
  TEST_ASSERT_EQUAL(200, p.second.b->service.stop().code);
  TEST_ASSERT_EQUAL_STRING("none", p.second.b->service.role());
  TEST_ASSERT_EQUAL(200, p.second.b->service.makeKey(*p.second.b, other).code);
}

void test_not_itself() {
  Pair p;
  p.makeKey();
  for (const char* a : {"192.168.1.6", "s3adblock-2", "S3AdBlock-2.local"})
    TEST_ASSERT_EQUAL_STRING("that is the address of this blocker; enter the one of the main blocker",
                             p.start(a).text);
  p.second.wire.names["other.local"] = kOwnIp;
  TEST_ASSERT_EQUAL(200, p.start("other").code);
  p.pass();
  p.expect(Note::kSelf);
  TEST_ASSERT_EQUAL(0, p.second.wire.opened);
}

void test_only_addresses_at_home() {
  Pair p;
  p.makeKey();
  TEST_ASSERT_EQUAL(400, p.start("8.8.8.8").code);
  p.second.wire.names["evil.local"] = 0x08080808;
  TEST_ASSERT_EQUAL(200, p.start("evil.local").code);
  p.pass();
  p.expect(Note::kNotPrivate);
  p.second.b->service.now(false);
  p.second.wire.names["evil.local"] = 0x7f000001;
  p.pass();
  p.expect(Note::kNotPrivate);
  TEST_ASSERT_EQUAL(0, p.second.wire.opened);
  TEST_ASSERT_EQUAL(200, p.start("nobody.local").code);
  p.pass();
  p.expect(Note::kNoName);
  TEST_ASSERT_EQUAL(200, p.start("s3adblock").code);
  p.pass();
  p.expect(Note::kNone);
  TEST_ASSERT_EQUAL(kMainIp, p.second.wire.openedIp);
}

void test_nothing_is_kept_before_the_first_answer() {
  Pair p;
  p.second.rule("own.example");
  p.main.rule("a.example");
  p.makeKey();
  p.second.wire.reachable = false;
  TEST_ASSERT_EQUAL(200, p.start().code);
  p.pass();
  p.expect(Note::kNoAnswer);
  TEST_ASSERT_FALSE(p.second.b->service.locked());
  p.second.boot();
  TEST_ASSERT_EQUAL_STRING("none", p.second.b->service.role());
  TEST_ASSERT_FALSE(p.second.b->follower.connecting());
  TEST_ASSERT_TRUE(p.second.has("own.example"));
  // With a key of another board: the same.
  PairingKey wrong = {{9}};
  char key[follow::kKeyText];
  follow::formatKey(wrong, key);
  p.second.wire.reachable = true;
  TEST_ASSERT_EQUAL(200, p.second.b->service.start(*p.second.b, "192.168.1.5", key, kOwnIp, "x").code);
  p.pass();
  p.expect(Note::kWrongKey);
  TEST_ASSERT_FALSE(p.second.b->service.locked());
  TEST_ASSERT_TRUE(p.second.has("own.example"));
  // The pairing can't be saved: nothing is copied either.
  TEST_ASSERT_EQUAL(200, p.start().code);
  p.second.kv.failWrites = true;
  p.pass();
  p.expect(Note::kNotSaved);
  TEST_ASSERT_FALSE(p.second.b->service.locked());
  TEST_ASSERT_TRUE(p.second.has("own.example"));
  p.second.kv.failWrites = false;
  p.now();
  p.expect(Note::kNone);
  TEST_ASSERT_TRUE(p.second.has("a.example"));
}

void test_stop_keeps_everything() {
  Pair p;
  p.main.rule("a.example");
  p.pair();
  p.second.kv.failWrites = true;
  TEST_ASSERT_EQUAL(507, p.second.b->service.stop().code);
  TEST_ASSERT_TRUE(p.second.b->service.locked());
  p.second.kv.failWrites = false;
  TEST_ASSERT_EQUAL(200, p.second.b->service.stop().code);
  TEST_ASSERT_TRUE(p.second.has("a.example"));
  const int served = p.served;
  p.pass(3600);
  TEST_ASSERT_EQUAL(served, p.served);
  p.second.boot();
  TEST_ASSERT_EQUAL_STRING("none", p.second.b->service.role());
  TEST_ASSERT_TRUE(p.second.has("a.example"));
}

void test_stopped_while_a_copy_is_on_the_way() {
  Pair p;
  p.main.rule("a.example");
  p.pair();
  p.main.rule("b.example");
  p.second.clock.advanceSeconds(300);
  p.main.clock.advanceSeconds(300);
  p.second.b->follower.poll(kOwnIp);
  TEST_ASSERT_EQUAL(200, p.second.b->service.stop().code);
  TEST_ASSERT_FALSE(p.second.b->follower.tick(*p.second.b));
  TEST_ASSERT_FALSE(p.second.has("b.example"));
  // The same while the request is being answered.
  TEST_ASSERT_EQUAL(200, p.start().code);
  p.second.wire.onRead = [&] {
    p.second.wire.onRead = nullptr;
    p.second.b->service.stop();
  };
  p.pass(6);
  TEST_ASSERT_FALSE(p.second.has("b.example"));
  TEST_ASSERT_EQUAL_STRING("none", p.second.b->service.role());
}

void test_a_key_can_be_withdrawn() {
  Pair p;
  p.main.rule("a.example");
  p.pair();
  TEST_ASSERT_EQUAL(200, p.main.b->service.removeKey().code);
  p.main.rule("b.example");
  p.pass(300);
  p.expect(Note::kWrongKey);
  TEST_ASSERT_TRUE(p.second.has("a.example"));
  TEST_ASSERT_FALSE(p.second.has("b.example"));
  p.main.boot();
  TEST_ASSERT_EQUAL_STRING("none", p.main.b->service.role());
  // A new key: the old one doesn't work.
  char fresh[follow::kKeyText];
  TEST_ASSERT_EQUAL(200, p.main.b->service.makeKey(*p.main.b, fresh).code);
  p.now();
  p.expect(Note::kWrongKey);
  TEST_ASSERT_TRUE(p.second.b->service.locked());  // only its owner ends it
}

void test_key_that_cannot_be_saved() {
  Pair p;
  p.pair();
  char next[follow::kKeyText];
  p.main.kv.failWrites = true;
  TEST_ASSERT_EQUAL(507, p.main.b->service.makeKey(*p.main.b, next).code);
  TEST_ASSERT_EQUAL(507, p.main.b->service.removeKey().code);
  p.main.kv.failWrites = false;
  p.now();
  p.expect(Note::kNone);  // the old one goes on
  p.main.boot();
  p.now();
  p.expect(Note::kNone);
  p.main.fs.failOpenWrite = true;
  TEST_ASSERT_EQUAL(507, p.main.b->service.makeKey(*p.main.b, next).code);
  p.main.fs.failOpenWrite = false;
  p.now();
  p.expect(Note::kNone);
}

// ---- Attacks

void test_wrong_keys_are_limited_per_address() {
  Pair p;
  p.pair();
  const std::string junk = "m=" + std::string(follow::kRequestHex, '0');
  for (int i = 0; i < 5; i++) TEST_ASSERT_EQUAL(0, p.answer(junk, 99).find("HTTP/1.1 403"));
  TEST_ASSERT_EQUAL(0, p.answer(junk, 99).find("HTTP/1.1 429"));
  TEST_ASSERT_TRUE(p.main.b->source.retryAfterSeconds(99) > 0);
  p.now();
  p.expect(Note::kNone);  // the follower isn't affected
  // Without a key the answer is the same.
  p.main.b->service.removeKey();
  TEST_ASSERT_EQUAL(0, p.answer(junk, 98).find("HTTP/1.1 403"));
  // A later version of the format says so.
  TEST_ASSERT_EQUAL(0, p.answer("m=41424602" + std::string(100, '0'), 97).find("HTTP/1.1 426"));
}

void test_changed_answers_change_nothing() {
  Pair p;
  p.main.rule("a.example");
  p.pair();
  p.main.rule("b.example");
  p.onResponse = [](std::string& r) { r[r.size() - 40] ^= 1; };
  p.pass(300);
  p.expect(Note::kForeign);
  TEST_ASSERT_FALSE(p.second.has("b.example"));
  TEST_ASSERT_TRUE(p.second.has("a.example"));
  for (const size_t cut : {5u, 60u, 200u, 400u}) {
    p.onResponse = nullptr;
    p.second.wire.cutAt = cut;
    p.now();
    p.expect(Note::kBroken);
    TEST_ASSERT_FALSE(p.second.has("b.example"));
  }
  TEST_ASSERT_EQUAL(p.second.wire.opened, p.second.wire.closed);
  p.second.wire.cutAt = SIZE_MAX;
  p.now();
  p.expect(Note::kNone);
  TEST_ASSERT_TRUE(p.second.has("b.example"));
}

void test_recorded_answers_and_requests() {
  Pair p;
  p.main.rule("a.example");
  std::string recorded;
  p.onResponse = [&](std::string& r) { recorded = r; };
  p.pair();
  const std::string request = p.lastRequest, old = recorded;
  p.main.rule("b.example");
  // An older answer again and again: never taken.
  p.onResponse = [&](std::string& r) { r = old; };
  p.pass(300);
  p.expect(Note::kForeign);
  // The recorded request: a greeting without a copy, and no work for the main board.
  p.onResponse = nullptr;
  const int collected = p.main.b->collected;
  for (int i = 0; i < 20; i++) {
    const std::string r = p.answer(request, 77);
    TEST_ASSERT_EQUAL(0, r.find("HTTP/1.1 200"));
    TEST_ASSERT_TRUE(r.size() < 300);
  }
  TEST_ASSERT_EQUAL(collected, p.main.b->collected);
  // Also after a restart of the main board.
  p.main.boot();
  TEST_ASSERT_TRUE(p.answer(request, 77).size() < 300);
  TEST_ASSERT_EQUAL(0, p.main.b->collected);
  p.main.clock.advanceSeconds(3600);
  p.now();
  p.expect(Note::kNone);
  TEST_ASSERT_TRUE(p.second.has("b.example"));
}

void test_other_answers() {
  const std::pair<int, Note> codes[] = {
      {404, Note::kOldMain},    {426, Note::kOtherFormat}, {429, Note::kLimited},    {403, Note::kWrongKey},
      {507, Note::kMainMemory}, {302, Note::kNotBlocker},  {500, Note::kNotBlocker}, {200, Note::kForeign}};
  for (const auto& c : codes) {
    Pair p;
    p.main.rule("a.example");
    p.pair();
    p.onResponse = [&](std::string& r) { r = http(c.first, std::string(300, 'x')); };
    p.pass(300);
    p.expect(c.second);
    TEST_ASSERT_TRUE(p.second.has("a.example"));
    TEST_ASSERT_TRUE(p.second.b->service.locked());
  }
  Pair p;
  p.pair();
  for (const std::string& r : {std::string("junk"), std::string(5000, 'h'), http(200, "short"),
                               std::string("HTTP/1.1 200 OK\r\nContent-Length: 900000\r\n\r\nx"),
                               http(200, std::string(300, 'x')) + "y"}) {
    p.onResponse = [&](std::string& out) { out = r; };
    p.now();
    p.expect(Note::kBroken);
  }
}

void test_a_slow_answer_ends() {
  Pair p;
  p.pair();
  p.second.wire.chunk = 1;
  p.second.wire.onRead = [&] { p.second.clock.advanceMs(900); };
  const uint64_t from = p.second.clock.monotonicMs();
  p.second.b->service.now(false);
  p.pass();
  p.expect(Note::kBroken);
  TEST_ASSERT_TRUE(p.second.clock.monotonicMs() - from <= Follower::kPollMs + 1000);
}

void test_two_followers_with_one_key() {
  Pair p;
  p.main.rule("a.example");
  p.pair();
  Device third("1.0.0", "third", 5000);
  third.wire.server = [&](const std::string& r) { return p.serve(r); };
  TEST_ASSERT_EQUAL(200, third.b->service.start(*third.b, "192.168.1.5", p.key, 0xC0A80107, "third").code);
  p.main.clock.advanceSeconds(10);
  for (int i = 0; i < 4; i++) {
    third.clock.advanceSeconds(300);
    third.b->follower.poll(0xC0A80107);
    third.b->follower.tick(*third.b);
    TEST_ASSERT_EQUAL_STRING("ok", follow::noteCode(third.b->follower.status().note));
    p.pass(300);
    p.expect(Note::kNone);
  }
  TEST_ASSERT_TRUE(third.has("a.example"));
}

// ---- A main board that has lost something

// The owner took the last entry away. Lists that got lost by accident look different: they are incomplete,
// or the mark of the key is gone.
void test_the_last_entry_of_the_main_board_goes() {
  Pair p;
  p.main.rule("a.example");
  p.pair();
  TEST_ASSERT_TRUE(p.main.b->store.remove(false, {"a.example", 9}) == rules::RuleStatus::kOk);
  p.main.b->service.changed();
  p.second.boot();  // it doesn't forget that they are paired
  p.pass(300);
  p.expect(Note::kNone);
  TEST_ASSERT_FALSE(p.second.has("a.example"));
  p.main.rule("b.example");
  p.pass(300);
  TEST_ASSERT_TRUE(p.second.has("b.example"));
}

// The wrong way round: the board that is followed is the new, empty one.
void test_an_empty_main_board_at_the_first_copy() {
  Pair p;
  p.second.rule("a.example");
  p.makeKey();
  TEST_ASSERT_EQUAL(200, p.start().code);
  p.pass();
  p.expect(Note::kMainEmpty);
  p.pass(300);
  // Left over from another pairing: it doesn't count.
  TEST_ASSERT_TRUE(p.second.kv.setU32(follow::Follower::kProvenKey, 1));
  p.second.boot();
  p.pass(300);
  p.expect(Note::kMainEmpty);
  TEST_ASSERT_TRUE(p.second.has("a.example"));
  // The owner's "copy anyway" is for one attempt, also if that comes to nothing.
  p.second.wire.reachable = false;
  p.now(true);
  p.second.wire.reachable = true;
  p.pass(300);
  p.expect(Note::kMainEmpty);
  TEST_ASSERT_TRUE(p.second.has("a.example"));
  p.now(true);
  p.expect(Note::kNone);
  TEST_ASSERT_FALSE(p.second.has("a.example"));
  // A good copy counts for its pairing, not for the next one.
  TEST_ASSERT_EQUAL(200, p.second.b->service.stop().code);
  p.second.rule("b.example");
  p.makeKey();
  TEST_ASSERT_EQUAL(200, p.start().code);
  p.pass(6);
  p.expect(Note::kMainEmpty);
  TEST_ASSERT_TRUE(p.second.has("b.example"));
}

void test_a_good_copy_is_noted_once() {
  Pair p;
  p.main.rule("a.example");
  p.pair();
  const size_t writes = p.second.kv.writes;
  for (int i = 0; i < 20; i++) p.pass(300);
  TEST_ASSERT_EQUAL(writes, p.second.kv.writes);
}

void test_two_empty_boards_share_their_settings() {
  Pair p;
  p.main.set("help", "true");
  p.pair();
  TEST_ASSERT_TRUE(p.second.b->config.helpPage);
}

void test_the_main_board_refuses_to_serve_what_is_not_whole() {
  const char* const files[] = {"/custom.txt", "/banned.txt", "/devices.txt", "/rewrites.txt",
                               "/profiles.txt"};
  for (const char* file : files) {
    Pair p;
    p.main.rule("a.example");
    p.pair();
    if (!p.main.fs.get(file)) p.main.fs.put(file, {'x', '\n'});
    p.main.fs.failReadPath = file;
    p.main.boot();
    p.main.clock.advanceSeconds(3600);
    p.pass(300);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("main_incomplete", follow::noteCode(p.second.b->follower.status().note),
                                     file);
    TEST_ASSERT_TRUE(p.second.has("a.example"));
  }
  Pair p;
  p.main.rule("a.example");
  p.pair();
  p.main.b->storage = false;
  p.pass(300);
  p.expect(Note::kMainStorage);
  p.main.b->storage = true;
  // The storage was formatted: no rules, and the mark that belongs to the key is gone too.
  p.main.fs.restore({});
  p.main.boot();
  p.main.clock.advanceSeconds(3600);
  TEST_ASSERT_TRUE(p.main.b->source.storageReset());
  p.pass(300);
  p.expect(Note::kMainReset);
  // Not even with a few new rules, until the owner makes a new key.
  p.main.rule("new.example");
  p.now(true);
  p.expect(Note::kMainReset);
  TEST_ASSERT_TRUE(p.second.has("a.example"));
  has(status(*p.main.b), "\"storageReset\":true");
}

void test_a_loop_and_no_memory_on_the_main_board() {
  Pair p;
  p.main.rule("a.example");
  p.pair();
  p.main.rule("b.example");
  HeapMemory::limit = HeapMemory::used + 100;
  p.pass(300);
  TEST_ASSERT_FALSE(p.second.b->follower.status().note == Note::kNone);
  HeapMemory::limit = SIZE_MAX;
  TEST_ASSERT_TRUE(p.second.has("a.example"));
  p.now();
  p.expect(Note::kNone);
  TEST_ASSERT_TRUE(p.second.has("b.example"));
}

// ---- Versions

void test_a_newer_main_board() {
  Pair p;
  p.main.rule("a.example");
  p.pair();
  // It has an entry that this firmware doesn't know. Built with its key, as it would.
  sim::SoftGcm gcm;
  FakeRandom random;
  PairingKey key;
  TEST_ASSERT_TRUE(follow::parseKey(p.key, strlen(p.key), key));
  const follow::DirectionKeys keys = follow::deriveKeys(key);
  const auto serve = [&](const char* version, const std::string& extra, const char* without) {
    p.onResponse = [&, version, extra, without](std::string& r) {
      follow::Request q;
      TEST_ASSERT_TRUE(follow::openRequest(gcm, keys, p.lastRequest.data() + 2, follow::kRequestHex, q));
      std::string text = p.main.text();
      const std::string settings = "\"settings\": {";
      const size_t at = text.find(settings);
      TEST_ASSERT_TRUE(at != std::string::npos);
      text.insert(at + settings.size(), extra);
      TEST_ASSERT_TRUE(!*without || text.find(without) != std::string::npos);
      const size_t cut = *without ? text.find(without) : std::string::npos;
      if (cut != std::string::npos) text.replace(cut + 1, 1, "Q");
      follow::ReplyHead head;
      head.reply = follow::Reply::kData;
      head.uptimeS = 7200;
      snprintf(head.version, sizeof(head.version), "%s", version);
      util::TextBlock out(HeapMemory::get());
      follow::beginReply(out, text.size());
      out.append(text.data(), text.size());
      TEST_ASSERT_TRUE(follow::sealReply(gcm, keys, random, q.challenge, head, out));
      r = http(200, str(out));
    };
  };
  p.main.rule("b.example");
  serve("1.1.0", "\"brand_new\":\"1\",", "");
  p.pass(300);
  p.expect(Note::kNewerMain);
  for (const auto& l : p.second.log.lines)  // it was read, not refused as damaged
    TEST_ASSERT_TRUE(l.text.find("copy refused") == std::string::npos);
  TEST_ASSERT_FALSE(p.second.has("b.example"));
  // A part that is missing isn't an empty one.
  serve("1.0.0", "", "\"rewrites\"");
  p.now();
  p.expect(Note::kBadCopy);
  serve("1.1.0", "", "\"format\"");
  p.now();
  p.expect(Note::kNewerMain);
  TEST_ASSERT_FALSE(p.second.has("b.example"));
  // A newer one without anything unknown is fine.
  serve("1.1.0", "", "");
  p.now();
  p.expect(Note::kNone);
  TEST_ASSERT_TRUE(p.second.has("b.example"));
}

// A follower with 1.0.0 refuses a copy with a key it doesn't know, so the newer ones are only in it
// while they aren't at their default. And one that gets a copy without them takes the default.
void test_settings_that_1_0_0_does_not_know() {
  char value[32];
  TEST_ASSERT_TRUE(config::fieldText(config::AppConfig{}, "stale", value, sizeof(value)));
  TEST_ASSERT_FALSE(follow::sentSetting("stale", value));
  TEST_ASSERT_TRUE(follow::sentSetting("stale", "0"));
  TEST_ASSERT_TRUE(follow::sentSetting("cname", "1"));  // as in 1.0.0: always
  TEST_ASSERT_TRUE(follow::sentSetting("cname", "0"));
  TEST_ASSERT_FALSE(follow::sentSetting("led", "off"));  // never copied
  Pair p;
  p.main.rule("a.example");
  p.pair();
  TEST_ASSERT_TRUE(p.main.text().find("\"stale\"") == std::string::npos);
  TEST_ASSERT_TRUE(p.main.text().find("\"cname\"") != std::string::npos);
  // Off on the main board: both are off.
  p.main.set("stale", "0");
  TEST_ASSERT_TRUE(p.main.text().find("\"stale\": false") != std::string::npos);
  p.now();
  p.expect(Note::kNone);
  TEST_ASSERT_FALSE(p.second.b->config.serveStale);
  // On again there, which the copy says by leaving it out: on here, and it isn't a change each time.
  p.main.set("stale", "1");
  p.now();
  p.expect(Note::kNone);
  TEST_ASSERT_TRUE(p.second.b->config.serveStale);
  const size_t lines = p.second.log.lines.size();
  p.main.b->source.changed();
  p.now();
  p.expect(Note::kNone);
  TEST_ASSERT_EQUAL(lines, p.second.log.lines.size());
  // Its own "off" from before it followed is gone with the first copy.
  Pair q;
  q.second.set("stale", "0");
  q.main.rule("a.example");
  q.pair();
  TEST_ASSERT_TRUE(q.second.b->config.serveStale);
}

// ---- Restarts

void test_settings_that_need_a_restart() {
  Pair p;
  p.main.rule("a.example");
  p.pair();
  p.main.set("blk_ttl", "77");
  p.main.rule("b.example");
  // Not while new firmware is on trial, and then nothing at all is taken over.
  p.second.b->trial = true;
  TEST_ASSERT_FALSE(p.pass(300));
  p.expect(Note::kWaitTrial);
  TEST_ASSERT_FALSE(p.second.has("b.example"));
  p.second.b->trial = false;
  // Not when the main board has just started: the network needs one of them.
  p.main.clock = FakeClock();
  p.main.clock.setSynced(true);
  p.main.boot();
  TEST_ASSERT_FALSE(p.pass(300));
  p.expect(Note::kWaitMain);
  TEST_ASSERT_EQUAL(10, p.second.b->config.blockedTtl);
  TEST_ASSERT_TRUE(p.pass(300));
  TEST_ASSERT_TRUE(p.second.has("b.example"));
  p.second.boot();
  TEST_ASSERT_EQUAL(77, p.second.b->config.blockedTtl);
  for (int i = 0; i < 5; i++) TEST_ASSERT_FALSE(p.pass(300));
  p.expect(Note::kNone);
}

void test_never_two_restarts_for_the_same() {
  Pair p;
  p.main.rule("a.example");
  p.pair();
  p.main.set("blk_ttl", "77");
  TEST_ASSERT_TRUE(p.pass(300));
  // The flash forgets the setting.
  config::AppConfig old;
  config::save(p.second.kv, old);
  p.second.boot();
  for (int i = 0; i < 20; i++) TEST_ASSERT_FALSE(p.pass(3600));
  p.expect(Note::kNotSaved);
  // Other settings are another matter, and so is an owner who asks.
  p.second.b->service.now(false);
  TEST_ASSERT_TRUE(p.pass(300));
  p.second.boot();
  p.main.set("blk_ttl", "78");
  TEST_ASSERT_TRUE(p.pass(300));
}

void test_wrong_requests_never_lock_the_follower_out() {
  Pair p;
  p.main.rule("a.example");
  p.pair();
  const std::string junk = "m=" + std::string(follow::kRequestHex, '0'), good = p.lastRequest;
  // From its own address, and from more than the table of addresses holds.
  for (int i = 0; i < 50; i++) p.answer(junk, kOwnIp);
  TEST_ASSERT_EQUAL(0, p.answer(junk, kOwnIp).find("HTTP/1.1 429"));
  for (uint32_t from = 1000; from < 1100; from++)
    for (int i = 0; i < 8; i++) p.answer(junk, from);
  p.main.rule("b.example");
  p.pass(300);
  p.expect(Note::kNone);
  TEST_ASSERT_TRUE(p.second.has("b.example"));
  // A recording opens too, but gets no copy and doesn't make up for wrong ones: else five guesses, a
  // recording, five guesses ... would never end.
  for (int i = 0; i < 20; i++) {
    p.answer(junk, 99);
    const std::string r = p.answer(good, 99);
    TEST_ASSERT_EQUAL(0, r.find("HTTP/1.1 200"));
    TEST_ASSERT_TRUE(r.size() < 400);
  }
  TEST_ASSERT_EQUAL(0, p.answer(junk, 99).find("HTTP/1.1 429"));
}

void test_half_a_copy_is_no_revision() {
  Pair p;
  p.main.rule("a.example");
  p.pair();
  // Rules are saved, rewrites not, and then the main board has again what it had before.
  p.main.rule("b.example");
  p.main.rewrite("nas.home", "192.168.1.9");
  p.second.b->beforeSave = [](Part part) { return part != Part::kRewrites; };
  p.pass(300);
  p.expect(Note::kNotSaved);
  TEST_ASSERT_TRUE(p.second.has("b.example"));
  p.second.b->beforeSave = nullptr;
  TEST_ASSERT_TRUE(p.main.b->store.remove(false, {"b.example", 9}) == rules::RuleStatus::kOk);
  bool failed = false;
  TEST_ASSERT_TRUE(p.main.b->rewrites.remove("nas.home", "192.168.1.9", failed) ==
                   rules::RewriteStatus::kRemoved);
  p.main.b->service.changed();
  p.now();
  p.expect(Note::kNone);
  TEST_ASSERT_FALSE(p.second.has("b.example"));
}

void test_a_busy_main_board_is_asked_less_and_less_often() {
  Pair p;
  p.main.rule("a.example");
  p.pair();
  // Its clock stands still, so it is always too soon after the last copy.
  p.main.rule("b.example");
  p.main.rule("c.example");
  p.second.clock.advanceSeconds(300);
  p.served = 0;
  for (int i = 0; i < 360; i++) {  // an hour
    p.second.b->follower.poll(kOwnIp);
    p.second.b->follower.tick(*p.second.b);
    p.expect(Note::kMainBusy);
    p.second.clock.advanceSeconds(10);
  }
  TEST_ASSERT_TRUE_MESSAGE(p.served >= 12 && p.served <= 16, std::to_string(p.served).c_str());
  p.pass(300);
  p.expect(Note::kNone);
  TEST_ASSERT_TRUE(p.second.has("c.example"));
}

void test_what_cannot_be_saved_is_tried_less_and_less_often() {
  Pair p;
  p.main.rule("a.example");
  p.pair();
  p.main.rule("b.example");
  p.main.rewrite("nas.home", "192.168.1.9");
  int tries = 0;
  p.second.b->beforeSave = [&](Part part) {
    if (part != Part::kRules) return true;
    tries++;
    return false;
  };
  for (int i = 0; i < 12 * 24; i++) TEST_ASSERT_FALSE(p.pass(300));  // a day
  p.expect(Note::kNotSaved);
  TEST_ASSERT_TRUE_MESSAGE(tries >= 8 && tries <= 13, std::to_string(tries).c_str());
  TEST_ASSERT_EQUAL(1, p.second.b->rewrites.count());  // the other part is there
  p.second.b->beforeSave = nullptr;
  p.now();
  p.expect(Note::kNone);
  TEST_ASSERT_TRUE(p.second.has("b.example"));
  p.main.rule("c.example");
  p.pass(300);  // back to five minutes
  TEST_ASSERT_TRUE(p.second.has("c.example"));
}

void test_settings_that_cannot_be_saved_stop_the_rest() {
  Pair p;
  p.main.rule("a.example");
  p.pair();
  p.main.set("blk_ttl", "77");
  p.main.rule("b.example");
  bool broken = true;
  p.second.b->beforeSave = [&](Part part) { return part != Part::kSettings || !broken; };
  TEST_ASSERT_FALSE(p.pass(300));
  p.expect(Note::kNotSaved);
  TEST_ASSERT_FALSE(p.second.has("b.example"));
  p.second.boot();  // this failure isn't taken for a restart that didn't help
  TEST_ASSERT_TRUE(p.pass(300));
  TEST_ASSERT_TRUE(p.second.has("b.example"));
}

void test_a_restart_that_cannot_be_remembered_waits() {
  Pair p;
  p.main.rule("a.example");
  p.pair();
  p.main.set("blk_ttl", "77");
  p.second.b->beforeSave = [&](Part part) {
    // NVS is full after the settings.
    if (part == Part::kRules) p.second.kv.failWrites = true;
    return true;
  };
  p.main.rule("b.example");
  TEST_ASSERT_FALSE(p.pass(300));
  p.expect(Note::kNotSaved);
  p.second.kv.failWrites = false;
  TEST_ASSERT_TRUE(p.now());  // the settings are there already, the restart isn't forgotten
}

// The power fails after each change of the settings storage.
void test_power_cut_in_the_settings_storage() {
  for (size_t writes = 0; writes < 60; writes++) {
    Pair p;
    p.main.rule("a.example");
    p.pair();
    p.main.set("blk_ttl", "77");
    p.main.set("help", "true");
    p.main.b->hour = 7;
    p.main.rule("b.example");
    p.second.kv.failAfter = p.second.kv.writes + writes;
    const bool restart = p.pass(300);
    p.second.kv.failAfter = SIZE_MAX;
    p.second.boot();
    if (p.pass(300)) p.second.boot();
    p.pass(300);
    p.expect(Note::kNone);
    TEST_ASSERT_EQUAL(77, p.second.b->config.blockedTtl);
    TEST_ASSERT_TRUE(p.second.b->config.helpPage && p.second.has("b.example"));
    if (restart) {
      TEST_ASSERT_TRUE(writes > 2);
      return;
    }
  }
  TEST_FAIL_MESSAGE("never done");
}

// The power fails after each step of taking over a copy: the next start finishes it.
void test_power_cut_while_a_copy_is_taken_over() {
  for (size_t stop = 0; stop < 40; stop++) {
    Pair p;
    p.main.rule("a.example");
    p.pair();
    p.main.rule("b.example");
    p.main.rule("c.example", true);
    p.main.name(ip(20), "Tablet");
    p.main.rewrite("nas.home", "192.168.1.9");
    p.main.set("blk_ttl", "77");
    MemFileSystem::Files left;
    size_t step = 0;
    p.second.fs.onChange = [&] {
      if (step++ == stop) left = p.second.fs.files();
    };
    p.pass(300);
    p.second.fs.onChange = nullptr;
    if (step <= stop) {
      TEST_ASSERT_TRUE(stop > 8);  // all of them were tried
      break;
    }
    p.second.fs.restore(left);
    p.second.boot();
    p.pass(300);
    p.expect(Note::kNone);
    TEST_ASSERT_TRUE(p.second.has("a.example") && p.second.has("b.example") &&
                     p.second.has("c.example", true));
    TEST_ASSERT_EQUAL(1, p.second.b->rewrites.count());
    TEST_ASSERT_EQUAL(77, p.second.b->config.blockedTtl);
  }
}

void test_no_memory_on_the_follower() {
  Pair p;
  p.main.rule("a.example");
  p.pair();
  p.main.rule("b.example");
  p.second.clock.advanceSeconds(300);
  p.main.clock.advanceSeconds(300);
  p.second.b->follower.poll(kOwnIp);
  HeapMemory::limit = HeapMemory::used + 50;
  TEST_ASSERT_FALSE(p.second.b->follower.tick(*p.second.b));
  HeapMemory::limit = SIZE_MAX;
  p.expect(Note::kMemory);
  TEST_ASSERT_TRUE(p.second.has("a.example"));
  p.now();
  p.expect(Note::kNone);
  TEST_ASSERT_TRUE(p.second.has("b.example"));
}

void test_the_follower_cannot_read_its_own_lists() {
  Pair p;
  p.main.rule("a.example");
  p.pair();
  p.main.rule("b.example");
  p.second.b->storage = false;
  p.second.b->saved = 0;
  p.pass(300);
  p.expect(Note::kStorage);
  TEST_ASSERT_EQUAL(0, p.second.b->saved);
  p.second.b->storage = true;
  // The file is checked, then there is no room to look at its own lists.
  p.second.b->collectNoMemory = true;
  p.now();
  p.expect(Note::kMemory);
  TEST_ASSERT_EQUAL(0, p.second.b->saved);
  TEST_ASSERT_FALSE(p.second.has("b.example"));
  p.second.b->collectNoMemory = false;
  p.now();
  p.expect(Note::kNone);
  TEST_ASSERT_TRUE(p.second.has("b.example"));
}

void test_a_device_moves_to_another_profile() {
  Pair p;
  sim::Board& main = *p.main.b;
  sim::Board& second = *p.second.b;
  const auto add = [&](const char* name) {
    family::Profile x;
    x.nameLen = static_cast<uint8_t>(strlen(name));
    memcpy(x.name, name, x.nameLen);
    uint8_t id = 0;
    TEST_ASSERT_TRUE(main.profiles.put(x, id, nullptr, 0) == family::Status::kOk);
    return id;
  };
  const uint8_t kids = add("Kids"), guests = add("Guests");
  clients::DeviceKey phone, tablet;
  phone.ip = ip(30);
  tablet.ip = ip(31);
  TEST_ASSERT_TRUE(main.profiles.assign(kids, phone) == family::Status::kOk);
  TEST_ASSERT_TRUE(main.profiles.assign(guests, tablet) == family::Status::kOk);
  p.pair();
  const auto profileOf = [&](uint32_t address) -> std::string {
    const auto t = second.profiles.copy();
    for (size_t i = 0; i < t->devices(); i++)
      if (t->device(i).address() == address) {
        const family::Profile& x = t->at(static_cast<size_t>(t->indexOf(t->device(i).profile)));
        return std::string(x.name, x.nameLen);
      }
    return "";
  };
  TEST_ASSERT_EQUAL_STRING("Kids", profileOf(ip(30)).c_str());
  // The same profiles and as many devices as before, only at other places.
  TEST_ASSERT_TRUE(main.profiles.assign(guests, phone) == family::Status::kOk);
  TEST_ASSERT_TRUE(main.profiles.assign(kids, tablet) == family::Status::kOk);
  main.service.changed();
  p.pass(300);
  p.expect(Note::kNone);
  TEST_ASSERT_EQUAL_STRING("Guests", profileOf(ip(30)).c_str());
  TEST_ASSERT_EQUAL_STRING("Kids", profileOf(ip(31)).c_str());
}

void test_a_step_does_not_begin_after_the_deadline() {
  Wire wire;
  FakeClock clock;
  int asked = 0;
  wire.server = [&](const std::string&) {
    asked++;
    return std::string();
  };
  follow::Answer a;
  TEST_ASSERT_TRUE(follow::exchange(wire, clock, clock.monotonicMs(), "192.168.1.5", kOwnIp, "m=", 2,
                                    HeapMemory::get(), a) == follow::Exchange::kBroken);
  TEST_ASSERT_EQUAL(0, asked);
  TEST_ASSERT_EQUAL(0, wire.opened);
}

// ---- The main board is gone

void test_stale_after_a_day() {
  Pair p;
  p.main.rule("a.example");
  p.pair();
  const size_t writes = p.second.kv.writes;
  p.second.wire.reachable = false;
  for (int i = 0; i < 23; i++) p.pass(3600);
  TEST_ASSERT_FALSE(p.second.b->follower.stale());
  TEST_ASSERT_EQUAL(writes + 1, p.second.kv.writes);  // since when, once
  p.pass(3700);
  TEST_ASSERT_TRUE(p.second.b->follower.stale());
  TEST_ASSERT_TRUE(p.second.has("a.example"));
  p.expect(Note::kNoAnswer);
  // A restart doesn't begin the day anew.
  p.second.boot();
  p.pass(10);
  TEST_ASSERT_TRUE(p.second.b->follower.stale());
  has(status(*p.second.b), "\"stale\":true");
  p.second.wire.reachable = true;
  p.now();
  TEST_ASSERT_FALSE(p.second.b->follower.stale());
  TEST_ASSERT_EQUAL(writes + 2, p.second.kv.writes);
  p.pass(7200);
  TEST_ASSERT_FALSE(p.second.b->follower.stale());
}

void test_stale_without_a_clock_and_when_the_main_board_only_refuses() {
  Pair p;
  p.pair();
  p.second.clock.setSynced(false);
  p.main.b->storage = false;
  for (int i = 0; i < 25; i++) p.pass(3600);
  p.expect(Note::kMainStorage);
  TEST_ASSERT_TRUE(p.second.b->follower.stale());
  p.second.b->service.stop();
  TEST_ASSERT_FALSE(p.second.b->follower.stale());
}

// ---- What the dashboard is told

void test_status() {
  Pair p;
  TEST_ASSERT_EQUAL_STRING("{\"role\":\"none\"}", status(*p.main.b).c_str());
  p.makeKey();
  TEST_ASSERT_EQUAL_STRING("{\"role\":\"main\",\"main\":{\"storageReset\":false,\"seen\":null}}",
                           status(*p.main.b).c_str());
  p.start();
  has(status(*p.second.b), "\"role\":\"none\",\"follow\":{\"address\":\"192.168.1.5\",\"connecting\":true");
  p.pass();
  p.pass(300);
  has(status(*p.second.b), "\"connecting\":false,\"state\":\"ok\",\"text\":\"up to date\",\"okAgo\":0");
  has(status(*p.second.b), "\"mainVersion\":\"1.0.0\",\"mainUploaded\":false}}");
  has(status(*p.main.b),
      "\"ip\":\"192.168.1.6\",\"host\":\"s3adblock-2\",\"version\":\"1.0.0\",\"upToDate\":true");
  // The key is shown once: it is in no answer.
  const std::string all = status(*p.main.b) + status(*p.second.b);
  TEST_ASSERT_TRUE(all.find(p.key) == std::string::npos);
  for (const Device* d : {&p.main, &p.second})
    for (const auto& l : d->log.lines) TEST_ASSERT_TRUE(l.text.find(p.key) == std::string::npos);
}

void test_bad_input_of_the_owner() {
  Pair p;
  p.makeKey();
  TEST_ASSERT_EQUAL(400, p.start("").code);
  p.key[3] = p.key[3] == '0' ? '1' : '0';
  TEST_ASSERT_EQUAL(400, p.start().code);
  TEST_ASSERT_EQUAL(409, p.second.b->service.now(false).code);
  TEST_ASSERT_EQUAL(200, p.second.b->service.stop().code);
  p.second.b->storage = false;
  char key[follow::kKeyText];
  TEST_ASSERT_EQUAL(507, p.second.b->service.makeKey(*p.second.b, key).code);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_software_gcm_against_published_vectors);
  RUN_TEST(test_key_text);
  RUN_TEST(test_the_two_directions_have_their_own_keys);
  RUN_TEST(test_request_and_reply);
  RUN_TEST(test_addresses);
  RUN_TEST(test_http_head);
  RUN_TEST(test_every_setting_is_sorted);
  RUN_TEST(test_the_two_boards_never_do_it_at_the_same_time);
  RUN_TEST(test_shifted_times);
  RUN_TEST(test_everything_is_copied);
  RUN_TEST(test_patterns_are_copied_once);
  RUN_TEST(test_an_edit_arrives_and_only_what_changed_is_saved);
  RUN_TEST(test_one_role_each);
  RUN_TEST(test_not_itself);
  RUN_TEST(test_only_addresses_at_home);
  RUN_TEST(test_nothing_is_kept_before_the_first_answer);
  RUN_TEST(test_stop_keeps_everything);
  RUN_TEST(test_stopped_while_a_copy_is_on_the_way);
  RUN_TEST(test_a_key_can_be_withdrawn);
  RUN_TEST(test_key_that_cannot_be_saved);
  RUN_TEST(test_wrong_keys_are_limited_per_address);
  RUN_TEST(test_changed_answers_change_nothing);
  RUN_TEST(test_recorded_answers_and_requests);
  RUN_TEST(test_other_answers);
  RUN_TEST(test_a_slow_answer_ends);
  RUN_TEST(test_two_followers_with_one_key);
  RUN_TEST(test_the_last_entry_of_the_main_board_goes);
  RUN_TEST(test_an_empty_main_board_at_the_first_copy);
  RUN_TEST(test_a_good_copy_is_noted_once);
  RUN_TEST(test_two_empty_boards_share_their_settings);
  RUN_TEST(test_the_main_board_refuses_to_serve_what_is_not_whole);
  RUN_TEST(test_a_loop_and_no_memory_on_the_main_board);
  RUN_TEST(test_a_newer_main_board);
  RUN_TEST(test_settings_that_1_0_0_does_not_know);
  RUN_TEST(test_settings_that_need_a_restart);
  RUN_TEST(test_never_two_restarts_for_the_same);
  RUN_TEST(test_wrong_requests_never_lock_the_follower_out);
  RUN_TEST(test_half_a_copy_is_no_revision);
  RUN_TEST(test_a_busy_main_board_is_asked_less_and_less_often);
  RUN_TEST(test_what_cannot_be_saved_is_tried_less_and_less_often);
  RUN_TEST(test_settings_that_cannot_be_saved_stop_the_rest);
  RUN_TEST(test_a_restart_that_cannot_be_remembered_waits);
  RUN_TEST(test_power_cut_in_the_settings_storage);
  RUN_TEST(test_power_cut_while_a_copy_is_taken_over);
  RUN_TEST(test_no_memory_on_the_follower);
  RUN_TEST(test_the_follower_cannot_read_its_own_lists);
  RUN_TEST(test_a_device_moves_to_another_profile);
  RUN_TEST(test_a_step_does_not_begin_after_the_deadline);
  RUN_TEST(test_stale_after_a_day);
  RUN_TEST(test_stale_without_a_clock_and_when_the_main_board_only_refuses);
  RUN_TEST(test_status);
  RUN_TEST(test_bad_input_of_the_owner);
  return UNITY_END();
}
