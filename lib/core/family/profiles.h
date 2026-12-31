#pragma once
// Profiles ("Kids"): what some devices may do, on top of the rules for everyone. Each device
// belongs to one; id 0 is the built-in "Everyone", which limits nothing.
//
// Plain data in one block (makeProfileTable(): PSRAM). A table in use changes only in its place
// for what devices do themselves; an edit makes a copy, which is saved and then takes over
// (profile_store.h).
//
// The file /profiles.txt, one fact per line; a name has no line break, so nothing in it can be
// mistaken for another line:
//   profiles 1
//   p <id> <safe search 0|1> <YouTube 0|1|2> <paused until: Unix time, 0 no, -1 until ended> <name>
//   h <id>                may pause the block list on the help page
//   s <id> <service id>
//   b <id> <days as bits, 1 = Sunday> <start minute> <end minute>
//   + <id> <domain>      allowed        - <id> <domain>      blocked
//   d <id> <MAC> <last address> <address it was made for> shared     "-" for each that isn't
// Lines that don't fit are skipped, and parse() says so: limits may be missing then, and saving what
// was read would lose the rest (a damaged file, or one from newer firmware).

#include <cstddef>
#include <cstdint>
#include <memory>

#include "blocklist/matcher.h"
#include "clients/device_list.h"
#include "dns/query_policy.h"
#include "family/safe_search.h"
#include "family/schedule.h"
#include "util/block.h"

namespace family {

constexpr const char* kEveryone = "Everyone";
constexpr uint8_t kEveryoneId = 0;
constexpr int64_t kUntilEnded = -1;  // Profile::pausedUntil
constexpr uint32_t kMaxPauseMinutes = 7 * 24 * 60;

enum class Status : uint8_t {
  kOk,
  kBadName,
  kNameTaken,
  kTooManyProfiles,
  kNotFound,
  kNotTheSame,  // another name than the caller expects: an id is used again after a removal
  kBadRule,
  kRuleInBothLists,
  kTooManyRules,
  kBadBedtime,
  kTooManyBedtimes,
  kUnknownService,
  kBadProfile,  // not JSON, or a key of the wrong kind
  kBadDevice,
  kSharedDevice,  // several devices have this MAC address
  kTooManyDevices,
  kBadPause,
  kNoClock,    // a pause with an end needs the time
  kNotLoaded,  // the file can't be read: an edit would lose what else is in it
  kNotSaved,
  kNoMemory,
};
const char* statusMessage(Status s);  // "" for kOk; else words for the user

struct Profile {
  static constexpr size_t kMaxRules = 64;       // allowed and blocked together
  static constexpr size_t kMaxRuleText = 3072;  // so that any profile fits a request of 8 KB
  static constexpr size_t kMaxBedtimes = kMaxWindows;

  uint8_t id = 0;
  uint8_t nameLen = 0;
  char name[clients::kMaxNameBytes + 1] = {0};
  bool safeSearch = false;
  YoutubeMode youtube = YoutubeMode::kAny;
  uint32_t services = 0;    // blocked ones, bits of family::Service
  bool helpPause = false;   // its devices may pause the block list for themselves (lib/core/help)
  int64_t pausedUntil = 0;  // Unix time, 0 = not paused, kUntilEnded
  uint8_t bedtimes = 0;
  Bedtime bedtime[kMaxBedtimes];

  Status setName(const char* text, size_t len);
  Status addRule(bool allow, const char* text, size_t len);  // any form; twice in one list: kOk
  void clearRules() { ruleCount_ = allowCount_ = 0, ruleBytes_ = 0; }
  Status addService(const char* id, size_t len);
  Status addBedtime(const Bedtime& b);

  size_t rules() const { return ruleCount_; }
  // fn(allow, name, len) for each rule, in the order they were added.
  template <typename Fn>
  void forEachRule(Fn fn) const {
    for (size_t i = 0; i < ruleBytes_;) {
      const size_t n = static_cast<uint8_t>(ruleText_[i + 1]);
      fn(ruleText_[i] == '+', ruleText_ + i + 2, n);
      i += n + 2;
    }
  }
  bool limits() const { return safeSearch || youtube != YoutubeMode::kAny || services || ruleCount_; }
  bool allows(uint64_t hash) const { return has(allow_, allowCount_, hash); }
  bool blocks(uint64_t hash) const { return has(block_, blockCount(), hash); }

 private:
  static bool has(const uint64_t* sorted, size_t n, uint64_t hash);
  size_t blockCount() const { return static_cast<size_t>(ruleCount_ - allowCount_); }

  uint8_t ruleCount_ = 0, allowCount_ = 0;
  uint16_t ruleBytes_ = 0;
  char ruleText_[kMaxRuleText] = {0};  // per rule: '+' or '-', length, name
  uint64_t allow_[kMaxRules] = {0}, block_[kMaxRules] = {0};
};

// A device as the owner chose it, found again as bans are (clients/device_list.h): by its MAC once
// that is known, else by address; several behind one MAC by the address they were chosen for.
struct Device : clients::DeviceTie {
  uint8_t profile = 0;
};
// "aa:bb:cc:dd:ee:ff" or "192.168.1.20", an address that a device can have.
bool parseDevice(const char* text, size_t len, clients::DeviceKey& out);
// The same form, for the page: an address if the device goes by that.
void formatDevice(const Device& d, char (&out)[clients::kMacText]);

class ProfileTable {
 public:
  static constexpr size_t kMaxProfiles = 8, kMaxDevices = 96;  // both without "Everyone"
  static constexpr size_t kMaxTextBytes =
      16 +
      kMaxProfiles * (40 + clients::kMaxNameBytes + 32 * 24 + Profile::kMaxBedtimes * 20 +
                      Profile::kMaxRuleText + Profile::kMaxRules * 4) +
      kMaxDevices * (4 + clients::DeviceList::kBanLine);

  size_t size() const { return count_; }
  const Profile& at(size_t i) const { return profiles_[i]; }
  int indexOf(uint8_t id) const;                    // -1: none (also for "Everyone")
  int indexOf(const char* name, size_t len) const;  // capitals don't count (ASCII)

  // `p.id` 0: a new one, `id` gets its number. Otherwise replaces that one.
  Status put(const Profile& p, uint8_t& id);
  Status remove(uint8_t id, size_t& devices);  // its devices are back at "Everyone"
  void setPause(size_t i, int64_t until) { profiles_[i].pausedUntil = until; }

  size_t devices() const { return deviceCount_; }
  const Device& device(size_t i) const { return devices_[i]; }
  // `k`: as seen on the network, or as formatDevice() wrote it. An entry that is there keeps the
  // address it was made for. Profile 0: takes it out.
  Status assign(uint8_t profile, const clients::DeviceKey& k);
  // Exactly these for profile `id`. One that another profile has moves; one that it loses is back
  // at "Everyone".
  Status setDevices(uint8_t id, const clients::DeviceKey* list, size_t n);
  // The entry for a device as seen on the network. Null: "Everyone".
  const Device* match(const clients::DeviceKey& k) const;
  uint8_t profileOf(const clients::DeviceKey& k) const {
    const Device* d = match(k);
    return d ? d->profile : kEveryoneId;
  }
  bool shared(const uint8_t* mac) const;                // an entry says so
  bool onlyFor(const uint8_t* mac, uint32_t ip) const;  // every entry of `mac` was made for `ip`
  // What was found out about a device, as DeviceList::learn().
  enum class News : uint8_t { kNone, kMoved, kFound };  // kFound: an address is now tied to a MAC
  News learn(const clients::DeviceKey& k, bool settled);
  bool endSharing(const uint8_t* mac);

  size_t serialize(char* out, size_t cap) const;  // whole lines; kMaxTextBytes is always enough
  bool parse(const char* text, size_t len);       // into an empty table; false: not all of it

 private:
  int entryOf(const clients::DeviceKey& k) const;  // the one that assign() changes, -1 = a new one
  bool parseLine(const char* text, size_t len);
  void dropDevice(size_t i) { devices_[i] = devices_[--deviceCount_]; }

  uint8_t count_ = 0;
  size_t deviceCount_ = 0;
  Profile profiles_[kMaxProfiles];
  Device devices_[kMaxDevices];
};

// In `memory`; null if there is no room.
using ProfileTablePtr = std::shared_ptr<ProfileTable>;
ProfileTablePtr makeProfileTable(util::Memory memory, const ProfileTable* copyOf = nullptr);

// Why a profile has no internet.
struct Closure {
  enum class By : uint8_t { kNothing, kPause, kBedtime };
  By by = By::kNothing;
  int64_t until = 0;         // Unix time, 0: no end known
  char untilText[12] = {0};  // local: "07:00", a day or more away "Mon 07:00", "" for no end
  // A pause that ends in a bedtime: the internet is back when that ends.
  bool thenBedtime = false;
  int64_t backAt = 0;       // as `until`
  char backText[12] = {0};  // as `untilText`
};
// Both can hold at once: the one that lasts longer comes first, as the internet is back after it.
struct Closed : Closure {
  Closure other;
  int64_t checkAt = 0;  // when to ask again
};
// "paused until 22:00, then bedtime until 07:00", "" for kNothing.
void closureText(const Closure& c, char* out, size_t cap);
// Without the time only a pause until it is ended counts. One that ends later than any can was made
// while the clock was ahead: it is over.
Closed closedNow(const Profile& p, const hal::IClock& clock);
bool pausedByMistake(const Profile& p, const hal::IClock& clock);  // such a pause

// Names that a device needs to notice that the network is there (without, a phone leaves the
// Wi-Fi for mobile data, where nothing here applies), and to set its clock.
bool essentialName(const char* name, size_t len);

enum class Layer : uint8_t { kNone, kPause, kBedtime, kAllow, kBlock, kService, kSafeSearch, kRelay };

// For GET /api/why: what decided, and what to leave out. Real queries pass none.
struct Trace {
  static constexpr size_t kNoRule = static_cast<size_t>(-1);
  // In:
  bool skipServices = false, skipSafeSearch = false;
  size_t skipAllow = kNoRule, skipBlock = kNoRule;  // the rule for the parent at this offset
  // Out:
  Layer layer = Layer::kNone;
  size_t offset = 0;      // of the parent that the rule or service names
  uint32_t services = 0;  // kService: those that the name belongs to
};

// What the profile says. The hot path: no allocation, and each parent of the name is hashed
// once, then looked up in two lists of at most 64 rules and in the services (binary searches).
// iCloud Private Relay, which resolves names elsewhere, is off for every profile: a pause
// can come at any time, and a device that goes through it wouldn't notice.
dns::FamilyStep judge(const Profile& p, Closed::By closed, const char* name, size_t len,
                      dns::RewriteAnswer& rewrite, Trace* trace = nullptr);

// The rules, blocked services and Private Relay alone, for a name that an answer leads to
// (dns/answer_check.h). What is closed now and safe search are about the name that was asked for.
dns::ProfileStep judgeTarget(const Profile& p, const char* name, size_t len, Trace* trace = nullptr);

// judge() for GET /api/why, in words.
struct Explained {
  // In: what to leave out.
  Trace trace;
  Closure::By skip = Closure::By::kNothing;
  bool skipClosed = false;  // a pause and a bedtime
  // Out:
  uint8_t id = kEveryoneId;
  char profile[clients::kMaxNameBytes + 1] = {0};
  Closure closure;  // Layer::kPause, kBedtime
};
dns::FamilyStep explain(const Profile& p, const Closed& closed, const char* name, size_t len,
                        dns::RewriteAnswer& rewrite, Explained& out);

}  // namespace family
