// Profiles as JSON: what the page sends and gets.

#include <unity.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>

#include "fakes/heap_memory.h"
#include "family/profile_json.h"
#include "family/services.h"
#include "family_tests.h"

using family::ProfileInput;
using family::ProfileTable;
using family::Source;
using family::Status;

namespace {

struct Read {
  std::unique_ptr<ProfileInput> in{new ProfileInput()};
  bool ok = false;
  char why[160] = "";
  Read& operator()(const std::string& text, Source source = Source::kPage) {
    util::JsonReader r(text.data(), text.size());
    why[0] = 0;
    ok = family::readProfile(r, source, *in, why, sizeof(why)) && r.atEnd();
    return *this;
  }
};

void bad(const std::string& text, const char* fragment) {
  Read read;
  read(text);
  TEST_ASSERT_FALSE_MESSAGE(read.ok, text.c_str());
  TEST_ASSERT_NOT_NULL_MESSAGE(strstr(read.why, fragment), read.why);
}

std::string compact(const util::TextBlock& t) {
  TEST_ASSERT_TRUE(t.ok());
  std::string s;
  bool quoted = false;
  for (const char c : str(t)) {
    if (c == '"') quoted = !quoted;
    if (quoted || (c != ' ' && c != '\n')) s += c;
  }
  return s;
}
std::string write(const ProfileTable& t, const family::Profile& p) {
  util::TextBlock out(HeapMemory::get());
  util::JsonWriter w(out);
  family::writeProfile(w, t, p);
  return compact(out);
}

const char kKids[] =
    "{\"name\":\"Kids\",\"safeSearch\":true,\"helpPause\":true,\"youtube\":\"strict\",\"services\":["
    "\"tiktok\",\"ai\"],"
    "\"bedtimes\":[{\"days\":[0,1,6],\"from\":\"21:00\",\"to\":\"07:05\"}],\"allow\":[\"school.example\"],"
    "\"block\":[\"games.example\"],\"devices\":[\"02:00:00:00:00:0a\",\"192.168.1.20\"]}";

void test_a_profile_is_the_same_in_and_out() {
  Read read;
  TEST_ASSERT_TRUE_MESSAGE(read(kKids).ok, read.why);
  const family::ProfileTablePtr t = family::makeProfileTable(HeapMemory::get());
  uint8_t id;
  ASSERT_SAME(Status::kOk, t->put(read.in->profile, id));
  ASSERT_SAME(Status::kOk, t->setDevices(id, read.in->device, read.in->devices));
  TEST_ASSERT_EQUAL_STRING(kKids, write(*t, t->at(0)).c_str());
}

void test_an_edit_changes_what_it_names() {
  Read read;
  read(kKids);
  const family::ProfileTablePtr t = family::makeProfileTable(HeapMemory::get());
  read.in->hasDevices = false;
  TEST_ASSERT_TRUE(read("{\"id\":1,\"services\":[],\"later\":{\"x\":[1]}}").ok);
  TEST_ASSERT_FALSE(read.in->hasDevices);
  TEST_ASSERT_EQUAL(1, read.in->ignored);
  TEST_ASSERT_EQUAL_STRING(
      "{\"name\":\"Kids\",\"safeSearch\":true,\"helpPause\":true,\"youtube\":\"strict\",\"services\":[],"
      "\"bedtimes\":[{\"days\":[0,1,6],\"from\":\"21:00\",\"to\":\"07:05\"}],\"allow\":[\"school.example\"],"
      "\"block\":[\"games.example\"],\"devices\":[]}",
      write(*t, read.in->profile).c_str());
  // A rule changes sides, whichever list comes first.
  TEST_ASSERT_TRUE(read("{\"block\":[\"school.example\"],\"allow\":[\"games.example\"],\"bedtimes\":[]}").ok);
  TEST_ASSERT_EQUAL(0, read.in->profile.bedtimes);
  TEST_ASSERT_EQUAL(2, read.in->profile.rules());
}

void test_refusals_say_why() {
  bad("{}", "needs a name");
  bad("{\"name\":\"\"}", "needs a name");
  bad("{\"name\":\"Everyone\"}", "already a profile");
  bad("{\"name\":\"K\",\"services\":[\"myspace\"]}", "\"myspace\": this service is unknown");
  bad("{\"name\":\"K\",\"youtube\":\"off\"}", "any, moderate or strict");
  bad("{\"name\":\"K\",\"allow\":[]}", "only read together");
  bad("{\"name\":\"K\",\"allow\":[\"a b\"],\"block\":[]}", "\"a b\": not a valid domain");
  bad("{\"name\":\"K\",\"allow\":[\"a.com\"],\"block\":[\"a.com\"]}", "can't be allowed and blocked");
  bad("{\"name\":\"K\",\"bedtimes\":[{\"days\":[],\"from\":\"21:00\",\"to\":\"07:00\"}]}",
      "at least one day");
  bad("{\"name\":\"K\",\"bedtimes\":[{\"days\":[1],\"from\":\"21:00\"}]}", "a start and an end");
  bad("{\"name\":\"K\",\"bedtimes\":[{\"days\":[7],\"from\":\"21:00\",\"to\":\"07:00\"}]}", "0 (Sunday)");
  bad("{\"name\":\"K\",\"bedtimes\":[{\"days\":[1],\"from\":\"24:00\",\"to\":\"07:00\"}]}", "HH:MM");
  bad("{\"name\":\"K\",\"devices\":[\"0.0.0.0\"]}", "not a valid device address");
  std::string many = "{\"name\":\"K\",\"devices\":[\"10.0.0.1\"";
  for (int i = 0; i < 96; i++) many += ",\"10.0.0.1\"";
  bad(many + "]}", "96 devices");
  Read read;
  for (const char* broken :
       {"", "[]", "{\"name\":\"K\"", "{\"name\":7}", "{\"name\":\"K\",\"safeSearch\":1}"})
    TEST_ASSERT_FALSE_MESSAGE(read(broken).ok, broken);
  // A settings file from newer firmware may have services that this one doesn't know.
  TEST_ASSERT_TRUE(read("{\"name\":\"K\",\"services\":[\"myspace\",\"x\"]}", Source::kFile).ok);
  TEST_ASSERT_EQUAL(1, read.in->ignored);
  TEST_ASSERT_EQUAL_HEX32(bit(family::Service::kX), read.in->profile.services);
}

void test_an_edit_from_the_page() {
  const family::ProfileTablePtr t = family::makeProfileTable(HeapMemory::get());
  uint8_t id;
  family::Profile kids = profile("Kids");
  kids.safeSearch = true;
  ASSERT_SAME(Status::kOk, t->put(profile("Guests"), id));
  ASSERT_SAME(Status::kOk, t->put(kids, id));
  char why[160];
  std::unique_ptr<ProfileInput> in;
  const auto edit = [&](const std::string& text) {
    in.reset(new ProfileInput());
    return family::readEdit(text.data(), text.size(), *t, *in, why, sizeof(why));
  };
  // The id counts wherever it is; what isn't there stays.
  ASSERT_SAME(Status::kOk,
              edit("{\"services\":[\"tiktok\"],\"was\":\"Kids\",\"id\":" + std::to_string(id) + "}"));
  TEST_ASSERT_EQUAL(id, in->profile.id);
  TEST_ASSERT_EQUAL_STRING("Kids", in->profile.name);
  TEST_ASSERT_TRUE(in->profile.safeSearch && in->hasWas);
  TEST_ASSERT_EQUAL_STRING("Kids", in->was);
  ASSERT_SAME(Status::kOk, edit("{\"name\":\"New\"}"));
  TEST_ASSERT_EQUAL(0, in->profile.id);
  TEST_ASSERT_FALSE(in->hasWas || in->profile.safeSearch);
  for (const char* gone : {"{\"id\":0}", "{\"id\":7}", "{\"id\":255,\"name\":\"x\"}"})
    ASSERT_SAME(Status::kNotFound, edit(gone));
  for (const char* wrong :
       {"", "[]", "{", "{\"id\":-1}", "{\"id\":256}", "{\"id\":\"1\"}", "{\"id\":1.5}", "{\"name\":\"a\"} x",
        "{\"name\":7}", "{\"name\":\"\"}", "{\"was\":[]}", "{\"services\":[\"nonsense\"]}"}) {
    ASSERT_SAME(Status::kBadProfile, edit(wrong));
    TEST_ASSERT_TRUE_MESSAGE(why[0], wrong);
  }
}

void test_keys_of_newer_firmware_are_skipped() {
  Read read;
  TEST_ASSERT_TRUE(read("{\"name\":\"K\",\"schoolHoursAllowed\":{\"x\":[1]},\"bedtimes\":[{\"days\":[1],"
                        "\"from\":\"21:00\",\"to\":\"07:00\",\"onlyInTheSchoolHolidays\":true}],\"new\":1}",
                        Source::kFile)
                       .ok);
  TEST_ASSERT_EQUAL(3, read.in->ignored);
  TEST_ASSERT_EQUAL(1, read.in->profile.bedtimes);
}

void test_the_list_for_the_page() {
  const family::ProfileTablePtr t = family::makeProfileTable(HeapMemory::get());
  uint8_t id;
  t->put(profile("Kids"), id);
  t->put(profile("Dana \"D\""), id);
  family::Closed closed[2];
  closed[1].by = family::Closure::By::kPause;
  closed[1].until = 1767301200;
  strcpy(closed[1].untilText, "22:00");
  closed[1].thenBedtime = true;
  closed[1].backAt = 1767333600;
  strcpy(closed[1].backText, "07:00");
  closed[0].by = family::Closure::By::kPause;
  closed[0].other.by = family::Closure::By::kBedtime;
  closed[0].other.until = 1767333600;
  strcpy(closed[0].other.untilText, "07:00");
  family::Now now;
  now.clock = true;
  now.closed = closed;
  util::TextBlock out(HeapMemory::get());
  util::JsonWriter w(out);
  family::writeProfiles(w, *t, now);
  const std::string s = compact(out);
  TEST_ASSERT_EQUAL(0,
                    s.find("{\"clock\":true,\"incomplete\":false,\"limits\":{\"profiles\":8,\"devices\":96,"
                           "\"rules\":64,\"bedtimes\":8},\"servicesChecked\":\"2026-"));
  TEST_ASSERT_NOT_NULL(strstr(s.c_str(), "\"services\":[{\"id\":\"youtube\",\"name\":\"YouTube\"},"));
  TEST_ASSERT_NOT_NULL(strstr(s.c_str(), "\"profiles\":[{\"id\":1,\"name\":\"Kids\","));
  TEST_ASSERT_NOT_NULL(strstr(s.c_str(),
                              "\"devices\":[],\"state\":\"paused\",\"pause\":{},\"bedtime\":{\"until\":"
                              "1767333600,\"untilText\":\"07:00\"}},{\"id\":2,\"name\":\"Dana \\\"D\\\"\""));
  TEST_ASSERT_NOT_NULL(strstr(s.c_str(),
                              "\"state\":\"paused\",\"pause\":{\"until\":1767301200,\"untilText\":\"22:00\","
                              "\"then\":{\"until\":1767333600,\"untilText\":\"07:00\"}}}]}"));
  util::TextBlock open(HeapMemory::get());
  util::JsonWriter again(open);
  family::writeProfiles(again, *t, family::Now{});
  TEST_ASSERT_NOT_NULL(strstr(compact(open).c_str(), "\"state\":\"open\"}]}"));
}

void test_the_largest_profile_fits_a_request() {
  const family::ProfileTablePtr t = family::makeProfileTable(HeapMemory::get());
  const std::string label(41, 'x');
  uint8_t id;
  for (int i = 0; i < 8; i++) {
    family::Profile p = profile(std::string(31, '"') + std::to_string(i));
    p.services = family::kAllServices;
    for (int b = 0; b < 8; b++) p.addBedtime({0x7F, 1439, 1438});
    for (int r = 0; r < 64; r++) {
      const std::string n = std::to_string(100 + r) + label + ".x";
      ASSERT_SAME(Status::kOk, p.addRule(r % 2, n.data(), n.size()));
    }
    ASSERT_SAME(Status::kOk, t->put(p, id));
  }
  for (int i = 0; i < 96; i++) {
    clients::DeviceKey d = key("02:00:00:00:00:00");
    d.mac[5] = static_cast<uint8_t>(i);
    ASSERT_SAME(Status::kOk, t->assign(1, d));
  }
  TEST_ASSERT_LESS_THAN(8192, write(*t, t->at(0)).size());  // web/bounded_route.h
  util::TextBlock out(HeapMemory::get());
  util::JsonWriter w(out);
  family::writeProfiles(w, *t, family::Now{});
  TEST_ASSERT_TRUE(out.ok());
  TEST_ASSERT_LESS_THAN(family::kMaxJsonBytes, out.size());
}

void test_the_devices_of_a_profile() {
  const family::ProfileTablePtr t = family::makeProfileTable(HeapMemory::get());
  uint8_t kids, guests;
  t->put(profile("Kids"), kids);
  t->put(profile("Guests"), guests);
  const clients::DeviceKey a = key("02:00:00:00:00:0a"), b = key("02:00:00:00:00:0b"),
                           c = key("192.168.1.30");
  const clients::DeviceKey first[] = {a, b}, second[] = {b, c}, third[] = {c};
  ASSERT_SAME(Status::kNotFound, t->setDevices(9, first, 2));
  ASSERT_SAME(Status::kOk, t->setDevices(kids, first, 2));
  t->learn(seenAt(b.mac, "192.168.1.31"), true);
  ASSERT_SAME(Status::kOk, t->setDevices(kids, second, 2));
  TEST_ASSERT_EQUAL(0, t->profileOf(a));
  TEST_ASSERT_EQUAL(kids, t->profileOf(key("192.168.1.31")));  // still knows its address
  ASSERT_SAME(Status::kOk, t->setDevices(guests, third, 1));   // moves
  TEST_ASSERT_EQUAL(guests, t->profileOf(c));
  TEST_ASSERT_EQUAL(2, t->devices());
  ASSERT_SAME(Status::kOk, t->setDevices(kids, nullptr, 0));
  TEST_ASSERT_EQUAL(1, t->devices());
}

}  // namespace

void runJsonTests() {
  RUN_TEST(test_a_profile_is_the_same_in_and_out);
  RUN_TEST(test_an_edit_changes_what_it_names);
  RUN_TEST(test_refusals_say_why);
  RUN_TEST(test_an_edit_from_the_page);
  RUN_TEST(test_keys_of_newer_firmware_are_skipped);
  RUN_TEST(test_the_list_for_the_page);
  RUN_TEST(test_the_largest_profile_fits_a_request);
  RUN_TEST(test_the_devices_of_a_profile);
}
