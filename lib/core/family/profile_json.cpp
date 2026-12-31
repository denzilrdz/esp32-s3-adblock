#include "family/profile_json.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "family/services.h"
#include "util/civil_time.h"

namespace family {

namespace {

constexpr const char* kYoutubeModes[] = {"any", "moderate", "strict"};

using Type = util::JsonReader::Type;

class Input {
 public:
  Input(util::JsonReader& r, Source source, ProfileInput& in, char* why, size_t cap)
      : r_(r), source_(source), in_(in), p_(in.profile), why_(why), cap_(cap) {}

  bool run() {
    if (!r_.beginObject()) return false;
    char key[16];
    bool allow = false, block = false;
    while (r_.nextKey(key, sizeof(key))) {
      bool ok = true;
      if (!strcmp(key, "id")) {
        uint32_t id = 0;  // the caller has looked it up; in a file it means nothing
        ok = r_.readU32(id);
      } else if (!strcmp(key, "name")) {
        char name[4 * clients::kMaxNameBytes];
        size_t n = 0;
        ok = r_.readString(name, sizeof(name), &n) && accept(p_.setName(name, n), name);
      } else if (!strcmp(key, "safeSearch")) {
        ok = r_.readBool(p_.safeSearch);
      } else if (!strcmp(key, "helpPause")) {
        ok = r_.readBool(p_.helpPause);
      } else if (!strcmp(key, "youtube")) {
        ok = youtube();
      } else if (!strcmp(key, "services")) {
        ok = services();
      } else if (!strcmp(key, "bedtimes")) {
        ok = bedtimes();
      } else if (!strcmp(key, "allow") || !strcmp(key, "block")) {
        if (!allow && !block) p_.clearRules();
        (*key == 'a' ? allow : block) = true;
        ok = rules(*key == 'a');
      } else if (!strcmp(key, "devices")) {
        ok = devices();
      } else {
        in_.ignored++;
        ok = r_.skipValue();
      }
      if (!ok) return false;
    }
    if (!r_.ok()) return false;
    if (allow != block) return say("\"allow\" and \"block\" are only read together");
    return p_.nameLen || accept(Status::kBadName, "");
  }

 private:
  __attribute__((format(printf, 2, 3))) bool say(const char* format, ...) {
    va_list ap;
    va_start(ap, format);
    vsnprintf(why_, cap_, format, ap);
    va_end(ap);
    return false;
  }
  bool accept(Status st, const char* what) {
    if (st == Status::kOk) return true;
    return *what ? say("\"%.60s\": %s", what, statusMessage(st)) : say("%s", statusMessage(st));
  }

  bool youtube() {
    char mode[12];
    if (!r_.readString(mode, sizeof(mode))) return false;
    for (size_t i = 0; i < 3; i++)
      if (!strcmp(mode, kYoutubeModes[i])) {
        p_.youtube = static_cast<YoutubeMode>(i);
        return true;
      }
    return say("\"youtube\" is any, moderate or strict");
  }

  bool services() {
    if (!r_.beginArray()) return false;
    p_.services = 0;
    while (r_.nextElement()) {
      char id[64];
      size_t n = 0;
      if (!r_.readString(id, sizeof(id), &n)) return false;
      const Status st = p_.addService(id, n);
      if (st == Status::kUnknownService && source_ == Source::kFile)
        in_.ignored++;  // from newer firmware
      else if (!accept(st, id))
        return false;
    }
    return r_.ok();
  }

  bool time(uint16_t& out) {
    char t[8];
    uint8_t h, m;
    if (!r_.readString(t, sizeof(t))) return false;
    if (!util::parseHhMm(t, h, m)) return say("a bedtime needs \"from\" and \"to\" as HH:MM");
    out = static_cast<uint16_t>(h * 60 + m);
    return true;
  }

  bool bedtimes() {
    if (!r_.beginArray()) return false;
    p_.bedtimes = 0;
    while (r_.nextElement()) {
      if (!r_.beginObject()) return false;
      Bedtime b;
      bool from = false, to = false;
      char key[16];
      while (r_.nextKey(key, sizeof(key))) {
        if (!strcmp(key, "from")) {
          from = true;
          if (!time(b.start)) return false;
        } else if (!strcmp(key, "to")) {
          to = true;
          if (!time(b.end)) return false;
        } else if (!strcmp(key, "days")) {
          if (!r_.beginArray()) return false;
          while (r_.nextElement()) {
            uint32_t day = 0;
            if (!r_.readU32(day)) return false;
            if (day > 6) return say("a day is 0 (Sunday) to 6 (Saturday)");
            b.days = static_cast<uint8_t>(b.days | 1u << day);
          }
        } else {
          in_.ignored++;
          if (!r_.skipValue()) return false;
        }
      }
      if (!r_.ok()) return false;
      if (!accept(from && to ? p_.addBedtime(b) : Status::kBadBedtime, "")) return false;
    }
    return r_.ok();
  }

  bool rules(bool allow) {
    if (!r_.beginArray()) return false;
    while (r_.nextElement()) {
      char name[300];
      size_t n = 0;
      if (!r_.readString(name, sizeof(name), &n) || !accept(p_.addRule(allow, name, n), name)) return false;
    }
    return r_.ok();
  }

  bool devices() {
    if (!r_.beginArray()) return false;
    in_.hasDevices = true;
    in_.devices = 0;
    while (r_.nextElement()) {
      char text[40];
      size_t n = 0;
      if (!r_.readString(text, sizeof(text), &n)) return false;
      if (in_.devices == ProfileTable::kMaxDevices) return accept(Status::kTooManyDevices, "");
      if (!parseDevice(text, n, in_.device[in_.devices])) return accept(Status::kBadDevice, text);
      in_.devices++;
    }
    return r_.ok();
  }

  util::JsonReader& r_;
  Source source_;
  ProfileInput& in_;
  Profile& p_;
  char* why_;
  size_t cap_;
};

void writeTime(util::JsonWriter& w, const char* key, unsigned minute) {
  char t[12];
  snprintf(t, sizeof(t), "%02u:%02u", minute / 60, minute % 60);
  w.key(key);
  w.value(t);
}

void writeRules(util::JsonWriter& w, const Profile& p, bool allow) {
  w.key(allow ? "allow" : "block");
  w.beginArray();
  p.forEachRule([&](bool allowed, const char* name, size_t n) {
    if (allowed == allow) w.value(name, n);
  });
  w.endArray();
}

void writeEnd(util::JsonWriter& w, int64_t until, const char* text) {
  if (until <= 0) return;
  w.key("until");
  w.value(static_cast<uint32_t>(until));
  w.key("untilText");
  w.value(text);
}

// "pause" or "bedtime", if it holds.
void writeClosure(util::JsonWriter& w, const Closure& c) {
  if (c.by == Closure::By::kNothing) return;
  w.key(c.by == Closure::By::kPause ? "pause" : "bedtime");
  w.beginObject();
  writeEnd(w, c.until, c.untilText);
  if (c.thenBedtime) {
    w.key("then");
    w.beginObject();
    writeEnd(w, c.backAt, c.backText);
    w.endObject();
  }
  w.endObject();
}

// The keys of one profile, within an object.
void writeKeys(util::JsonWriter& w, const ProfileTable& t, const Profile& p) {
  w.key("name");
  w.value(p.name, p.nameLen);
  w.key("safeSearch");
  w.value(p.safeSearch);
  w.key("helpPause");
  w.value(p.helpPause);
  w.key("youtube");
  w.value(kYoutubeModes[static_cast<size_t>(p.youtube) % 3]);
  w.key("services");
  w.beginArray();
  for (size_t i = 0; i < kServiceCount; i++)
    if (p.services & (1u << i)) w.value(serviceId(i));
  w.endArray();
  w.key("bedtimes");
  w.beginArray();
  for (size_t i = 0; i < p.bedtimes; i++) {
    const Bedtime& b = p.bedtime[i];
    w.beginObject();
    w.key("days");
    w.beginArray();
    for (uint32_t d = 0; d < 7; d++)
      if (b.days & (1u << d)) w.value(d);
    w.endArray();
    writeTime(w, "from", b.start);
    writeTime(w, "to", b.end);
    w.endObject();
  }
  w.endArray();
  writeRules(w, p, true);
  writeRules(w, p, false);
  w.key("devices");
  w.beginArray();
  for (size_t i = 0; i < t.devices(); i++) {
    if (t.device(i).profile != p.id) continue;
    char text[clients::kMacText];
    formatDevice(t.device(i), text);
    w.value(text);
  }
  w.endArray();
}

}  // namespace

bool readProfile(util::JsonReader& r, Source source, ProfileInput& in, char* why, size_t cap) {
  return Input(r, source, in, why, cap).run();
}

Status readEdit(const char* json, size_t len, const ProfileTable& t, ProfileInput& in, char* why,
                size_t cap) {
  const auto bad = [&](Status st, const char* text) {
    snprintf(why, cap, "%s", text);
    return st;
  };
  // First which profile it is, wherever that stands: the rest changes what this one has.
  util::JsonReader ids(json, len);
  uint32_t id = 0;
  bool hasId = false;
  char key[16];
  if (ids.beginObject()) {
    while (ids.nextKey(key, sizeof(key))) {
      if (!strcmp(key, "id")) {
        hasId = true;
        if (!ids.readU32(id)) break;
      } else if (!strcmp(key, "was")) {
        in.hasWas = true;
        if (!ids.readString(in.was, sizeof(in.was))) break;
      } else if (!ids.skipValue()) {
        break;
      }
    }
  }
  if (!ids.ok()) return bad(Status::kBadProfile, ids.error());
  if (hasId) {
    if (id > 255) return bad(Status::kBadProfile, "not a valid id");
    const int at = id ? t.indexOf(static_cast<uint8_t>(id)) : -1;
    if (at < 0) return bad(Status::kNotFound, statusMessage(Status::kNotFound));
    in.profile = t.at(static_cast<size_t>(at));
  }
  util::JsonReader r(json, len);
  why[0] = 0;
  if (!readProfile(r, Source::kPage, in, why, cap))
    return why[0] ? Status::kBadProfile : bad(Status::kBadProfile, r.error());
  if (!r.atEnd()) return bad(Status::kBadProfile, statusMessage(Status::kBadProfile));
  return Status::kOk;
}

void writeProfile(util::JsonWriter& w, const ProfileTable& t, const Profile& p) {
  w.beginObject();
  writeKeys(w, t, p);
  w.endObject();
}

void writeProfiles(util::JsonWriter& w, const ProfileTable& t, const Now& now) {
  const auto number = [&](const char* key, size_t n) {
    w.key(key);
    w.value(static_cast<uint32_t>(n));
  };
  w.beginObject();
  w.key("clock");
  w.value(now.clock);
  w.key("incomplete");
  w.value(now.incomplete);
  w.key("limits");
  w.beginObject();
  number("profiles", ProfileTable::kMaxProfiles);
  number("devices", ProfileTable::kMaxDevices);
  number("rules", Profile::kMaxRules);
  number("bedtimes", Profile::kMaxBedtimes);
  w.endObject();
  w.key("servicesChecked");
  w.value(kServicesChecked);
  w.key("services");
  w.beginArray();
  for (size_t i = 0; i < kServiceCount; i++) {
    w.beginObject();
    w.key("id");
    w.value(serviceId(i));
    w.key("name");
    w.value(serviceName(i));
    w.endObject();
  }
  w.endArray();
  w.key("profiles");
  w.beginArray();
  for (size_t i = 0; i < t.size(); i++) {
    static constexpr const char* kStates[] = {"open", "paused", "bedtime"};
    w.beginObject();
    number("id", t.at(i).id);
    writeKeys(w, t, t.at(i));
    const Closed c = now.closed ? now.closed[i] : Closed{};
    w.key("state");
    w.value(kStates[static_cast<size_t>(c.by)]);
    writeClosure(w, c);
    writeClosure(w, c.other);
    w.endObject();
  }
  w.endArray();
  w.endObject();
}

}  // namespace family
