// Profiles for some devices (ARCHITECTURE.md §5.11): HTTP only. What the page may send, and what
// it gets, is in lib/core/family, where it is tested.

#include <memory>
#include <new>
#include <type_traits>

#include "family/profile_json.h"
#include "platform/psram.h"
#include "web/dashboard.h"

namespace web {

namespace {

using family::Status;

int httpCode(Status st) {
  switch (st) {
    case Status::kOk: return 200;
    case Status::kNotFound: return 404;
    case Status::kNameTaken:
    case Status::kNotTheSame:
    case Status::kTooManyProfiles:
    case Status::kTooManyDevices:
    case Status::kNoClock: return 409;
    case Status::kNotLoaded:  // as for the other lists
    case Status::kNotSaved:
    case Status::kNoMemory: return 507;
    default: return 400;
  }
}

bool readId(const String& s, uint8_t& id) {
  if (!s.length() || s.length() > 3) return false;
  uint32_t v = 0;
  for (size_t i = 0; i < s.length(); i++) {
    if (s[i] < '0' || s[i] > '9') return false;
    v = v * 10 + static_cast<uint32_t>(s[i] - '0');
  }
  id = static_cast<uint8_t>(v);
  return v <= 255;
}

// "0" to "10080", or "until_resumed".
bool readMinutes(const String& s, uint32_t& minutes) {
  if (s == "until_resumed") {
    minutes = family::ProfileStore::kUntilResumed;
    return true;
  }
  if (!s.length() || s.length() > 5) return false;
  for (size_t i = 0; i < s.length(); i++)
    if (s[i] < '0' || s[i] > '9') return false;
  minutes = static_cast<uint32_t>(s.toInt());
  return minutes <= family::kMaxPauseMinutes;
}

// False: no memory.
bool writeList(const DashboardContext& ctx, util::TextBlock& text) {
  const family::ProfileTablePtr t = ctx.profiles->copy();
  std::unique_ptr<family::Closed[]> closed(new (std::nothrow)
                                               family::Closed[family::ProfileTable::kMaxProfiles]);
  if (!t || !closed) return false;
  const family::ProfileStore& store = ctx.profiles->store();
  for (size_t i = 0; i < t->size(); i++) closed[i] = store.closed(i);
  family::Now now;
  now.clock = ctx.clock->wallClockSynced();
  now.incomplete = store.incomplete();
  now.closed = closed.get();
  text.reserve(16 * 1024);  // more only with many rules
  util::JsonWriter w(text);
  family::writeProfiles(w, *t, now);
  return text.ok();
}

}  // namespace

// Says what children may do and when: a login is needed, and nothing may cache the answer.
void Dashboard::handleProfiles() {
  if (!guard(Access::kRead)) return;
  util::TextBlock text(platform::kLargeMemory);
  if (!writeList(ctx_, text)) {
    sendText(503, "not enough memory for the profiles");
    return;
  }
  ctx_.server->sendHeader("Cache-Control", "no-store");
  sendBody(text.data(), text.size(), "application/json", false);
}

// Every change starts with it: without storage the table is empty, and "there is no such profile"
// would be false.
bool Dashboard::profilesWritable() {
  if (!guard(Access::kAuth)) return false;
  if (storageOk()) return true;
  sendText(507, kNoStorage);
  return false;
}

void Dashboard::sendProfileError(Status st, const char* why) {
  // The one that is missing may be in the part that can't be read.
  if (st == Status::kNotFound && ctx_.profiles->store().incomplete()) st = Status::kNotLoaded, why = nullptr;
  const int code = httpCode(st);
  if (code == 507) ctx_.log->log(hal::LogLevel::kError, "family", "profiles: %s", family::statusMessage(st));
  sendText(code, why && *why ? why : family::statusMessage(st));
}

void Dashboard::handleProfileSet() {
  if (!profilesWritable()) return;
  if (!mayEdit()) return;
  char why[160] = "";
  uint8_t id = 0;
  Status st = Status::kNoMemory;
  // Not on the stack: the input alone is 5.6 KB.
  const platform::LargeBuffer room = platform::makeLargeBuffer(sizeof(family::ProfileInput));
  const family::ProfileTablePtr now = ctx_.profiles->copy();
  if (room && now) {
    static_assert(std::is_trivially_destructible<family::ProfileInput>::value, "never destroyed");
    auto* const in = new (room.get()) family::ProfileInput();
    const String& body = ctx_.server->arg("plain");
    st = family::readEdit(body.c_str(), body.length(), *now, *in, why, sizeof(why));
    if (st == Status::kOk)
      st = ctx_.profiles->store().identify(ctx_.clients->devices(), in->device, in->devices);
    if (st == Status::kOk)
      st = ctx_.profiles->put(in->profile, id, in->hasDevices ? in->device : nullptr, in->devices,
                              in->hasWas ? in->was : nullptr);
  }
  if (st != Status::kOk) {
    sendProfileError(st, why);
    return;
  }
  ctx_.server->send(200, "application/json", "{\"id\":" + String(id) + "}");
}

// id= and was= of a form. False: answered.
bool Dashboard::readProfileId(uint8_t& id, String& was, const char*& expected) {
  WebServer& s = *ctx_.server;
  if (!readId(s.arg("id"), id)) {
    sendText(400, "id must be the number of a profile");
    return false;
  }
  was = s.arg("was");
  expected = s.hasArg("was") ? was.c_str() : nullptr;
  return true;
}

void Dashboard::handleProfileRemove() {
  if (!profilesWritable()) return;
  if (!mayEdit()) return;
  uint8_t id;
  String was;
  const char* expected;
  if (!readProfileId(id, was, expected)) return;
  const String name = ctx_.profiles->nameOf(id);
  size_t n = 0;
  const Status st = ctx_.profiles->remove(id, n, expected);
  if (st != Status::kOk) {
    sendProfileError(st);
    return;
  }
  String msg = name + " removed";
  if (n)
    msg += "; " + String(n) + (n == 1 ? " device is" : " devices are") + " back at Everyone, without limits";
  sendText(200, msg);
}

void Dashboard::handleProfilePause() {
  if (!profilesWritable()) return;
  uint8_t id;
  String was;
  const char* expected;
  uint32_t minutes = 0;
  if (!readProfileId(id, was, expected)) return;
  Status st = readMinutes(ctx_.server->arg("minutes"), minutes) ? Status::kOk : Status::kBadPause;
  if (st == Status::kOk) st = ctx_.profiles->pause(id, minutes, expected);
  if (st != Status::kOk) {
    sendProfileError(st);
    return;
  }
  family::Closure now;
  const String name = ctx_.profiles->describe(id, now);
  char closure[64];
  family::closureText(now, closure, sizeof(closure));
  sendText(200, *closure ? name + " has no internet: " + closure : name + " has internet");
}

void Dashboard::handleProfileDevice() {
  if (!profilesWritable()) return;
  if (!mayEdit()) return;
  uint8_t id;
  String was;
  const char* expected;
  if (!readProfileId(id, was, expected)) return;
  const String device = ctx_.server->arg("device");
  clients::DeviceKey who;
  Status st = family::parseDevice(device.c_str(), device.length(), who) ? Status::kOk : Status::kBadDevice;
  if (st == Status::kOk) st = ctx_.profiles->store().identify(ctx_.clients->devices(), &who, 1);
  if (st == Status::kOk) st = ctx_.profiles->assign(id, who, expected);
  if (st != Status::kOk)
    sendProfileError(st);
  else
    sendText(200, id ? "the device now belongs to " + ctx_.profiles->nameOf(id)
                     : String("the device is at Everyone, without limits"));
}

// The way out while the stored profiles can't be read: edits are refused until then.
void Dashboard::handleProfilesReset() {
  if (!profilesWritable()) return;
  if (!mayEdit()) return;
  using Result = family::ProfileStore::StartAgain;
  Result result = Result::kNotNeeded;
  if (!startAgain([&]() { return (result = ctx_.profiles->startAgain()) == Result::kDone; })) return;
  switch (result) {
    case Result::kNotNeeded: sendText(409, "not needed: the saved profiles were read completely"); break;
    case Result::kReadable:
      sendText(200, "the saved profiles could be read completely this time; none is lost");
      break;
    case Result::kDone: {
      const size_t n = ctx_.profiles->store().size();
      sendText(200, (n ? "started again with the " + String(n) + " profile" + (n == 1 ? "" : "s") +
                             " that could be read; check their limits and devices: the rest is lost"
                       : String("started again without profiles: none could be read")) +
                        pairAgain());
      break;
    }
    case Result::kNotSaved: sendText(507, "not saved: storage is full or failing"); break;
    case Result::kNoMemory: sendText(507, "not enough free memory to read the saved profiles"); break;
  }
}

}  // namespace web
