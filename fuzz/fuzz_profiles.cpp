// libFuzzer target: profiles for some devices (lib/core/family): the file read back from flash, also
// by the store that must not lose it, the JSON that the page sends or a settings file has, bedtimes,
// and the decision for a name.

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>

#include "fakes/mem_file_system.h"
#include "family/profile_json.h"
#include "family/profile_store.h"
#include "util/civil_time.h"

namespace {

constexpr util::Memory kHeap{malloc, free};

struct Clock final : hal::IClock {
  int64_t now = 1767225600;
  uint64_t monotonicMs() const override { return 0; }
  bool wallClockSynced() const override { return true; }
  int64_t unixTime() const override { return now; }
  util::CivilTime localTimeAt(int64_t t) const override {  // one clock change a day at the most
    return util::civilFromUnix(t, t / 86400 % 7 == 3 ? 19800 : 16200);
  }
};

struct NoLock final : hal::ILock {
  void lock() override {}
  void unlock() override {}
};
struct NoLogger final : hal::ILogger {
  void vlog(hal::LogLevel, const char*, const char*, va_list) override {}
  bool enabled(hal::LogLevel) const override { return false; }
};

void check(bool ok) {
  if (!ok) abort();
}

std::string save(const family::ProfileTable& t) {
  std::string s(family::ProfileTable::kMaxTextBytes, 0);
  s.resize(t.serialize(&s[0], s.size()));
  return s;
}

void use(const family::ProfileTable& t, const Clock& clock) {
  dns::RewriteAnswer answer;
  for (size_t i = 0; i < t.size(); i++) {
    const family::Closed closed = family::closedNow(t.at(i), clock);
    check(closed.checkAt > clock.now);
    for (const char* name : {"www.youtube.com", "www.google.de", "a.b.example.com", "x"}) {
      family::Explained e;
      const std::string n = name;
      const dns::FamilyStep step = family::explain(t.at(i), closed, n.data(), n.size(), answer, e);
      check(step == family::judge(t.at(i), closed.by, n.data(), n.size(), answer));
      check(e.trace.offset < n.size());
    }
  }
  // What is saved reads back the same.
  const family::ProfileTablePtr again = family::makeProfileTable(kHeap);
  const std::string saved = save(t);
  check(again->parse(saved.data(), saved.size()));
  check(save(*again) == saved);
}

void writeAll(const family::ProfileTable& t, const family::Closed* closed) {
  util::TextBlock out(kHeap);
  util::JsonWriter w(out);
  family::Now now;
  now.closed = closed;
  family::writeProfiles(w, t, now);
  check(out.ok() && out.size() < family::kMaxJsonBytes);
}

// A board that starts with this file.
void store(const std::string& text, const Clock& clock) {
  using family::Status;
  constexpr const char* kFile = "/profiles.txt";
  MemFileSystem fs;
  NoLock lock;
  NoLogger log;
  fs.put(kFile, MemFileSystem::Bytes(text.begin(), text.end()));
  const auto file = [&] {
    const MemFileSystem::Bytes* b = fs.get(kFile);
    return b ? std::string(b->begin(), b->end()) : std::string();
  };
  family::ProfileStore s(fs, {}, kHeap, lock, log, clock);
  check(s.begin() && file() == text);
  s.tick(true);
  family::Closed closed[family::ProfileTable::kMaxProfiles];
  for (size_t i = 0; i < s.size(); i++) closed[i] = s.closed(i);
  const std::string before = save(*s.copy());
  writeAll(*s.copy(), closed);

  family::Profile p;
  check(p.setName("Fuzz", 4) == Status::kOk);
  uint8_t id = 0;
  if (s.incomplete()) {  // nothing is lost until the owner says so
    check(s.put(p, id) == Status::kNotLoaded && file() == text);
    check(s.startAgain() == family::ProfileStore::StartAgain::kDone);
    check(file() == before);
  }
  const Status st = s.put(p, id);
  check(st == Status::kOk || st == Status::kNameTaken || st == Status::kTooManyProfiles);
  if (st == Status::kOk) check(s.pause(id, 5, "Fuzz") == Status::kOk);
  family::ProfileStore again(fs, {}, kHeap, lock, log, clock);
  check(again.begin() && !again.incomplete() && save(*again.copy()) == save(*s.copy()));
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size == 0) return 0;
  const std::string text(reinterpret_cast<const char*>(data) + 1, size - 1);
  Clock clock;
  clock.now += int64_t{data[0]} * 3517;
  const family::ProfileTablePtr t = family::makeProfileTable(kHeap);
  if (data[0] % 4 == 3) {
    store(text, clock);
    return 0;
  }
  if (data[0] % 4 == 1) {
    t->parse(text.data(), text.size());
  } else {
    static family::ProfileInput in;
    in = family::ProfileInput{};
    char why[160];
    util::JsonReader r(text.data(), text.size());
    const family::Source from = data[0] % 4 ? family::Source::kFile : family::Source::kPage;
    if (!family::readProfile(r, from, in, why, sizeof(why))) return 0;
    uint8_t id = 0;
    check(t->put(in.profile, id) == family::Status::kOk);
    check(t->setDevices(id, in.device, in.devices) == family::Status::kOk);
    util::TextBlock out(kHeap);
    util::JsonWriter w(out);
    family::writeProfile(w, *t, t->at(0));
    check(out.ok() && out.size() < family::kMaxJsonBytes);
  }
  use(*t, clock);
  return 0;
}
