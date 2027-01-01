#pragma once
// Profiles as JSON: for the dashboard (GET and POST /api/profiles) and the settings file. One
// profile looks the same everywhere:
//   {"name":"Kids","safeSearch":true,"youtube":"any|moderate|strict","services":["tiktok"],
//    "bedtimes":[{"days":[0,1],"from":"21:00","to":"07:00"}],      0 = Sunday, days it starts on
//    "allow":["school.example"],"block":[],"devices":["aa:bb:cc:dd:ee:ff","192.168.1.20"]}
// Only the dashboard has "id" and what is true now (state, pause, bedtime): an import neither
// starts nor ends a pause.

#include "family/profiles.h"
#include "util/json.h"

namespace family {

// 5.6 KB: not on a task's stack.
struct ProfileInput {
  Profile profile;
  bool hasDevices = false;
  size_t devices = 0;
  clients::DeviceKey device[ProfileTable::kMaxDevices];
  bool hasWas = false;  // readEdit(): the name that the page knows the profile by
  char was[clients::kMaxNameBytes + 1] = {0};
  uint32_t ignored = 0;  // keys and, in a file, services that this firmware doesn't know
};

enum class Source : uint8_t { kPage, kFile };  // an unknown service: an error, or skipped

// Reads the object that comes next into `in`. A key that is missing leaves that part of
// `in.profile` as it is (for an edit: the profile so far), one that is there replaces it;
// "allow" and "block" only together. False: `why` has the reason, or `r` an error.
bool readProfile(util::JsonReader& r, Source source, ProfileInput& in, char* why, size_t cap);

// The body of POST /api/profiles, all of `json`. With "id" an edit: `in.profile` starts as that
// profile in `t`. "was" is for ProfileStore::put(). Not kOk: `why` has the reason.
Status readEdit(const char* json, size_t len, const ProfileTable& t, ProfileInput& in, char* why, size_t cap);

// The object above, with the devices that `t` has for it.
void writeProfile(util::JsonWriter& w, const ProfileTable& t, const Profile& p);

// The answer to GET /api/profiles: every profile also with "id", "state":"open|paused|bedtime"
// (the one that lasts longer) and, while they hold, "pause" and "bedtime": {"until":<Unix
// time>,"untilText":"07:00"}, or {} without an end. A pause that ends in a bedtime has this one as
// "then", in the same form. `closed`: one per profile, as in the table.
struct Now {
  bool clock = false;       // the time is known
  bool incomplete = false;  // the file can't be read: see ProfileStore::startAgain()
  const Closed* closed = nullptr;
};
void writeProfiles(util::JsonWriter& w, const ProfileTable& t, const Now& now);

// More than any table needs as JSON, indentation included.
constexpr size_t kMaxJsonBytes = 96 * 1024;

}  // namespace family
