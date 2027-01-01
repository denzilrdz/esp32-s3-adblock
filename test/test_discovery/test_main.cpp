// Tests for lib/core/clients/discovery, found_devices, packet_queue and device_finder: names and types
// of devices from their DHCP requests and mDNS answers, which anybody at home can make up.

#include <unity.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "clients/device_finder.h"
#include "clients/discovery.h"
#include "clients/found_devices.h"
#include "clients/packet_queue.h"
#include "fakes/capturing_logger.h"
#include "fakes/fake_clock.h"
#include "fakes/fake_random.h"
#include "fakes/heap_memory.h"
#include "fakes/mem_file_system.h"

using clients::DeviceType;
using clients::FoundDevices;
using clients::Hint;
using clients::TypeFrom;
using Bytes = std::vector<uint8_t>;

static constexpr const char* kFile = "/found.txt";
static constexpr uint64_t kMinute = 60 * 1000, kHour = 60 * kMinute;
static const char* const kSpeakerClass = "dhcpcd-6.8.2:Linux-4.4.22+:armv7l:MT8167B";

static uint32_t ip(uint8_t last) {
  const uint8_t b[4] = {192, 168, 1, last};
  uint32_t v;
  memcpy(&v, b, 4);
  return v;
}

// ---- packets ------------------------------------------------------------------------------

static void option(Bytes& p, uint8_t code, const std::string& value) {
  p.push_back(code);
  p.push_back(static_cast<uint8_t>(value.size()));
  p.insert(p.end(), value.begin(), value.end());
}

static Bytes dhcpHead(uint16_t mac) {  // its last two bytes
  Bytes p(240, 0);
  p[0] = p[1] = 1;
  p[2] = 6;
  p[28] = 0x02;
  p[32] = static_cast<uint8_t>(mac >> 8);
  p[33] = static_cast<uint8_t>(mac);
  p[236] = 99;
  p[237] = 130;
  p[238] = 83;
  p[239] = 99;
  return p;
}

static Bytes dhcp(uint16_t mac, const std::string& name, const std::string& kind = "", char message = 3) {
  Bytes p = dhcpHead(mac);
  option(p, 53, std::string(1, message));
  if (!name.empty()) option(p, 12, name);
  if (!kind.empty()) option(p, 60, kind);
  option(p, 55, std::string("\x01\x03\x06\x0f", 4));
  p.push_back(255);
  p.resize(p.size() + 20);  // padding
  return p;
}

// A copy of its exact size, so that ASan sees one byte too many. Not memcpy: an empty packet has no data(),
// which UBSan refuses on Linux.
static bool readDhcp(const Bytes& p, Hint& h) {
  std::unique_ptr<uint8_t[]> exact(new uint8_t[p.size() + 1]);
  std::copy(p.begin(), p.end(), exact.get() + 1);
  return clients::parseDhcpRequest(exact.get() + 1, p.size(), h);
}

static void put16(Bytes& p, size_t v) {
  p.push_back(static_cast<uint8_t>(v >> 8));
  p.push_back(static_cast<uint8_t>(v));
}
// Labels, as an instance may have dots and spaces in its first one.
static void name(Bytes& p, const std::vector<std::string>& labels) {
  for (const std::string& l : labels) {
    p.push_back(static_cast<uint8_t>(l.size()));
    p.insert(p.end(), l.begin(), l.end());
  }
  p.push_back(0);
}
static void record(Bytes& p, const std::vector<std::string>& owner, uint16_t type, const Bytes& data) {
  name(p, owner);
  put16(p, type);
  put16(p, 0x8001);
  put16(p, 0);
  put16(p, 10);
  put16(p, data.size());
  p.insert(p.end(), data.begin(), data.end());
  p[7]++;
}

struct Instance {
  std::string name;
  std::vector<std::string> txt;
};

static size_t serviceIndex(const std::string& service) {
  for (size_t i = 0; i < clients::mdnsServiceCount(); i++) {
    uint8_t q[clients::kMdnsQuestionBytes];
    const size_t n = clients::buildMdnsQuestion(i, 7, q, sizeof(q));
    if (std::string(q + 13, q + n).compare(0, service.size(), service) == 0 && q[12] == service.size())
      return i;
  }
  TEST_FAIL_MESSAGE(service.c_str());
  return 0;
}

static Bytes mdns(const std::string& service, const std::vector<Instance>& instances, uint32_t address,
                  uint16_t id = 7, const std::string& model = "") {
  Bytes p;
  for (size_t v : {size_t{id}, size_t{0x8400}, size_t{1}, size_t{0}, size_t{0}, size_t{0}}) put16(p, v);
  const std::vector<std::string> zone = {service, "_tcp", "local"};
  name(p, zone);
  put16(p, 12);
  put16(p, 1);
  for (const Instance& i : instances) {
    std::vector<std::string> full = zone;
    full.insert(full.begin(), i.name);
    Bytes target, txt;
    name(target, full);
    record(p, zone, 12, target);
    for (const std::string& t : i.txt) {
      txt.push_back(static_cast<uint8_t>(t.size()));
      txt.insert(txt.end(), t.begin(), t.end());
    }
    if (!txt.empty()) record(p, full, 16, txt);
    if (!model.empty()) {
      txt.assign(1, static_cast<uint8_t>(model.size() + 6));
      const std::string m = "model=" + model;
      txt.insert(txt.end(), m.begin(), m.end());
      record(p, {i.name, "_device-info", "_tcp", "local"}, 16, txt);
    }
  }
  if (address) {
    Bytes a(4);
    memcpy(a.data(), &address, 4);
    record(p, {"box", "local"}, 1, a);
  }
  return p;
}

static bool readMdns(const Bytes& p, const std::string& service, Hint& h, uint32_t from = ip(9),
                     uint16_t id = 7) {
  std::unique_ptr<uint8_t[]> exact(new uint8_t[p.size() + 1]);
  std::copy(p.begin(), p.end(), exact.get() + 1);
  return clients::parseMdnsReply(exact.get() + 1, p.size(), serviceIndex(service), id, from, h);
}

static void expectType(DeviceType want, const Hint& h, const std::string& what) {
  TEST_ASSERT_EQUAL_STRING_MESSAGE(clients::deviceTypeName(want), clients::deviceTypeName(h.type),
                                   what.c_str());
  TEST_ASSERT_EQUAL_MESSAGE(want == DeviceType::kNone, h.typeFrom == TypeFrom::kNothing, what.c_str());
}

// ---- DHCP ---------------------------------------------------------------------------------

static void test_a_phone_that_joins() {
  Hint h;
  for (char message : {1, 3, 8}) {
    TEST_ASSERT_TRUE(readDhcp(dhcp(0x0102, "Acme-Nova-5", "android-dhcp-16", message), h));
    TEST_ASSERT_EQUAL_STRING("Acme Nova 5", h.name);
    TEST_ASSERT_EQUAL(11, h.nameLen);
    TEST_ASSERT_EQUAL(clients::kDhcpNameRank, h.nameRank);
    expectType(DeviceType::kPhone, h, "phone");
    const uint8_t mac[6] = {2, 0, 0, 0, 1, 2};  // private addresses count too
    TEST_ASSERT_EQUAL_HEX8_ARRAY(mac, h.mac, 6);
  }
}

static void test_a_type_without_a_name() {
  Hint h;
  TEST_ASSERT_TRUE(readDhcp(dhcp(1, "", kSpeakerClass), h));
  TEST_ASSERT_EQUAL(0, h.nameLen);
  TEST_ASSERT_EQUAL(0, h.nameRank);
  expectType(DeviceType::kSmart, h, "smart");
  TEST_ASSERT_TRUE(readDhcp(dhcp(1, ""), h));  // valid, and says nothing
  expectType(DeviceType::kNone, h, "nothing");
}

static void test_what_is_no_request_of_a_client() {
  Hint h;
  const Bytes good = dhcp(1, "Box");
  const auto bad = [&](size_t at, uint8_t v) {
    Bytes p = good;
    p[at] = v;
    return !readDhcp(p, h);
  };
  TEST_ASSERT_TRUE(readDhcp(good, h));
  TEST_ASSERT_TRUE(bad(0, 2));     // a reply
  TEST_ASSERT_TRUE(bad(1, 6));     // not Ethernet
  TEST_ASSERT_TRUE(bad(2, 5));     // the length of the MAC
  TEST_ASSERT_TRUE(bad(2, 16));    //
  TEST_ASSERT_TRUE(bad(28, 3));    // a group address
  TEST_ASSERT_TRUE(bad(239, 98));  // the cookie
  for (int m : {0, 2, 4, 5, 6, 7, 9, 255})
    TEST_ASSERT_FALSE(readDhcp(dhcp(1, "Box", "", static_cast<char>(m)), h));
  Bytes zero = good;
  zero[28] = 0;
  zero[33] = 0;
  TEST_ASSERT_FALSE(readDhcp(zero, h));
  Bytes noType = dhcpHead(1);
  option(noType, 12, "Box");
  TEST_ASSERT_FALSE(readDhcp(noType, h));
}

static void test_dhcp_cut_at_every_byte() {
  const Bytes whole = dhcp(1, "Acme-Nova-5", "android-dhcp-16");
  const size_t end = whole.size() - 21;  // where the end mark is
  Hint h;
  for (size_t n = 0; n < whole.size(); n++) {
    const bool ok = readDhcp(Bytes(whole.begin(), whole.begin() + static_cast<long>(n)), h);
    if (n < 243) TEST_ASSERT_FALSE(ok);  // nothing before the message type is whole
    if (n >= end) TEST_ASSERT_TRUE(ok);
  }
}

static void test_dhcp_options_that_lie() {
  Hint h;
  Bytes p = dhcpHead(1);
  option(p, 53, "\x03");
  const Bytes start = p;
  p.push_back(12);
  TEST_ASSERT_FALSE(readDhcp(p, h));  // no length
  p.push_back(200);
  p.insert(p.end(), 199, 'x');
  TEST_ASSERT_FALSE(readDhcp(p, h));  // one byte short
  p.push_back('x');
  TEST_ASSERT_TRUE(readDhcp(p, h));
  TEST_ASSERT_EQUAL(32, h.nameLen);

  p = start;
  option(p, 12, "");  // empty: no name
  option(p, 60, "");
  TEST_ASSERT_TRUE(readDhcp(p, h));
  TEST_ASSERT_EQUAL(0, h.nameLen);
  for (uint8_t twice : {12, 53, 60}) {
    p = start;
    if (twice != 53) option(p, twice, "Box");
    option(p, twice, "\x03");
    TEST_ASSERT_FALSE_MESSAGE(readDhcp(p, h), "twice");
  }
  p = dhcpHead(1);
  option(p, 53, "\x03\x03");
  TEST_ASSERT_FALSE(readDhcp(p, h));
  p = start;
  p.push_back(0);  // padding in between
  p.push_back(255);
  option(p, 12, "After");  // after the end
  TEST_ASSERT_TRUE(readDhcp(p, h));
  TEST_ASSERT_EQUAL(0, h.nameLen);
}

// ---- names --------------------------------------------------------------------------------

static std::string clean(const std::string& s, bool host) {
  char out[clients::kMaxNameBytes + 1];
  size_t n = 99;
  if (!clients::cleanFoundName(s.data(), s.size(), host, out, n)) {
    TEST_ASSERT_EQUAL(0, n);
    return "-";
  }
  TEST_ASSERT_EQUAL(strlen(out), n);
  return out;
}

static void test_names_as_they_are_shown() {
  const struct {
    const char* sent;
    const char* host;  // from DHCP
    const char* mdns;
  } kCases[] = {
      {"Acme-Nova-5", "Acme Nova 5", "Acme-Nova-5"},
      {"acme_box", "acme box", "acme_box"},
      {"-a--b-", "-a--b-", "-a--b-"},
      {"danas-mac.local", "danas mac", "danas-mac"},
      {"danas-pc.home.example", "danas pc.home.example", "danas-pc.home.example"},
      {"danas-pc.fritz.box", "danas pc", "danas-pc"},
      {"nas.LAN", "nas", "nas"},
      {"den.home.arpa", "den", "den"},
      {"John.Smith-PC", "John.Smith PC", "John.Smith-PC"},
      {"Dr. Dana's phone", "Dr. Dana's phone", "Dr. Dana's phone"},
      {"K\xC3\xBC"
       "che-TV",
       "K\xC3\xBC"
       "che TV",
       "K\xC3\xBC"
       "che-TV"},
      {"iPhone", "iPhone", "iPhone"},
      {"Android TV", "Android TV", "Android TV"},
      {"Dada", "Dada", "Dada"},
      {"", "-", "-"},
      {"   ", "-", "-"},
      {".local", "-", "-"},
      {"localhost", "-", "-"},
      {"LOCALHOST.localdomain", "-", "-"},
      {"unknown", "-", "-"},
      {"android", "-", "-"},
      {"android-1a2b3c4d5e6f7a8b", "-", "-"},
      {"Android_1A2B3C", "-", "-"},
      {"SpotifyConnect", "-", "-"},
      {"Spotify Connect", "-", "-"},
      {"192-168-1-20", "-", "-"},
      {"a1b2c3d4e5f6", "-", "-"},
      {"aa-bb-cc-dd-ee-ff", "-", "-"},
      {"Box\nTwo", "-", "-"},
      {"Box\x1b[0m", "-", "-"},
      {"\xff\xfe", "-", "-"},
      {"\xE2\x80\x8B", "-", "-"},  // only a character without width
      {"a\xE2\x80\xAE"
       "b",
       "ab", "ab"},  // turns the writing direction
  };
  for (const auto& c : kCases) {
    TEST_ASSERT_EQUAL_STRING_MESSAGE(c.host, clean(c.sent, true).c_str(), c.sent);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(c.mdns, clean(c.sent, false).c_str(), c.sent);
  }
  TEST_ASSERT_EQUAL_STRING("Box", clean(std::string("Box\0", 4), true).c_str());
  TEST_ASSERT_EQUAL_STRING("-", clean(std::string("B\0x", 3), true).c_str());
}

static void test_long_names_are_cut_between_characters() {
  std::string e, many;
  for (int i = 0; i < 40; i++) e += "\xC3\xA9";
  TEST_ASSERT_EQUAL_STRING(e.substr(0, 64).c_str(), clean(e, true).c_str());
  for (int i = 0; i < 60; i++) many += "\xF0\x9F\x98\x80";
  TEST_ASSERT_EQUAL_STRING(many.substr(0, 128).c_str(), clean(many, false).c_str());
  TEST_ASSERT_EQUAL_STRING(std::string(32, 'x').c_str(), clean(std::string(255, 'x'), false).c_str());
}

// ---- types --------------------------------------------------------------------------------

static void test_types_by_a_word() {
  const struct {
    const char* text;
    DeviceType type;
  } kCases[] = {
      {"Danas-iPhone", DeviceType::kPhone},
      {"iPhone15,2", DeviceType::kPhone},
      {"Galaxy-S23", DeviceType::kPhone},
      {"Galaxy-Tab-S9", DeviceType::kTablet},
      {"Galaxy-Watch6", DeviceType::kWatch},
      {"iPad", DeviceType::kTablet},
      {"LivingRoomTV", DeviceType::kTv},
      {"living-room-tv", DeviceType::kTv},
      {"55TV", DeviceType::kTv},
      {"AppleTV11,1", DeviceType::kTv},
      {"BRAVIA 4K", DeviceType::kTv},
      {"Chromecast", DeviceType::kTv},
      {"Chromecast Audio", DeviceType::kSpeaker},
      {"AudioAccessory5,1", DeviceType::kSpeaker},
      {"Google Home Mini", DeviceType::kSpeaker},
      {"PS5-123", DeviceType::kConsole},
      {"XBOX", DeviceType::kConsole},
      {"Nintendo Switch", DeviceType::kConsole},
      {"XBOXONE", DeviceType::kConsole},
      {"Acme-LaserJet-200", DeviceType::kPrinter},
      {"front-camera", DeviceType::kCamera},
      {"MacBookPro18,3", DeviceType::kLaptop},
      {"Mac14,2", DeviceType::kLaptop},
      {"iMac", DeviceType::kLaptop},
      {"DESKTOP-1A2B3C4", DeviceType::kLaptop},
      {"ThinkPad-X1", DeviceType::kLaptop},
      {"raspberrypi", DeviceType::kLaptop},
      {"ESP_1A2B3C", DeviceType::kSmart},
      {"esp32-1a2b3c", DeviceType::kSmart},
      {"espressif", DeviceType::kSmart},
      {"tasmota-1a2b3c", DeviceType::kSmart},
      {"shelly1-1a2b3c", DeviceType::kSmart},
      {"shellyswitch25-1a2b3c", DeviceType::kSmart},
      {"tuya-switch", DeviceType::kSmart},
      {"wled-shelf", DeviceType::kSmart},
      {"Galaxy-Book3", DeviceType::kLaptop},
      {"Danas-MBP", DeviceType::kLaptop},
      {"Nest-Hub", DeviceType::kSpeaker},
      {"LGTV", DeviceType::kTv},
      {"FIRETV", DeviceType::kTv},
      {"androidtv", DeviceType::kTv},
      {"Front-Cam", DeviceType::kCamera},
      {"Reolink-1", DeviceType::kCamera},
      {"IPCAMERA", DeviceType::kCamera},
      {"HP1A2B3C", DeviceType::kPrinter},
      {"NPIA1B2C3", DeviceType::kPrinter},
      {"BRWA1B2C3D4E5F6", DeviceType::kPrinter},
      {"BRN1A2B3C4D5E6F", DeviceType::kPrinter},
      {"EPSONAB12CD", DeviceType::kPrinter},
      {"shellyplus1-1a2b3c", DeviceType::kSmart},
      {"HP-Laptop", DeviceType::kLaptop},
      {"K\xC3\xBC"
       "che-TV",
       DeviceType::kTv},
      {"Men\xC3\xBCTV", DeviceType::kTv},
      {"Dana\xE2\x80\x99s\xE2\x80\x99tv", DeviceType::kTv},  // a curly apostrophe
      // Only whole words.
      {"Men\xC3\xBCtab", DeviceType::kNone},
      {"Gem\xC3\xBCtv", DeviceType::kNone},
      {"tab\xC3\xA9", DeviceType::kNone},
      {"Switch", DeviceType::kNone},  // a light, more often than a console
      {"Light-Switch", DeviceType::kNone},
      {"HPE", DeviceType::kNone},
      {"BRNO-7", DeviceType::kNone},
      {"Camille", DeviceType::kNone},
      {"activity", DeviceType::kNone},
      {"nativtvx", DeviceType::kNone},
      {"Watchtower", DeviceType::kNone},
      {"Pixelbooks", DeviceType::kNone},
      {"especially", DeviceType::kNone},
      {"Macaroni", DeviceType::kNone},
      {"Acme-Nova-5", DeviceType::kNone},
      {"", DeviceType::kNone},
  };
  for (const auto& c : kCases) {
    Hint h;
    clients::guessByWords(c.text, strlen(c.text), TypeFrom::kWord, h);
    expectType(c.type, h, c.text);
  }
}

static void test_types_by_the_dhcp_program() {
  const struct {
    const char* text;
    DeviceType type;
  } kCases[] = {
      {"android-dhcp-16", DeviceType::kPhone},
      {"MSFT 5.0", DeviceType::kLaptop},
      {"MSFT 5.0 XBOX", DeviceType::kConsole},
      {"dhcpcd-9.4.1:Linux-6.1.0:x86_64:GenuineIntel", DeviceType::kLaptop},
      {kSpeakerClass, DeviceType::kSmart},
      {"dhcpcd-9.4.1:Linux-5.10:aarch64:Acme", DeviceType::kSmart},
      {"dhcpcd-5.5.6:Linux-3.10:mips:Acme", DeviceType::kSmart},
      {"udhcp 1.24.2", DeviceType::kSmart},
      {"udhcpc1.21.1", DeviceType::kSmart},
      {"dhcpcd-5.5.6", DeviceType::kNone},
      {"my udhcp", DeviceType::kNone},
      {"android", DeviceType::kNone},
      {"", DeviceType::kNone},
  };
  for (const auto& c : kCases) {
    Hint h;
    clients::guessByDhcpClass(c.text, strlen(c.text), h);
    expectType(c.type, h, c.text);
  }
}

static void test_a_word_in_the_name_wins_over_the_dhcp_program() {
  Hint h;
  const struct {
    const char* name;
    const char* kind;
    DeviceType type;
  } kCases[] = {
      {"Acme-TV", "android-dhcp-14", DeviceType::kTv},
      {"Acme-Tab-7", "android-dhcp-14", DeviceType::kTablet},
      {"raspberrypi", "dhcpcd-9.4.1:Linux-6.1:armv7l:BCM2835", DeviceType::kLaptop},
      {"ESP-1A2B3C", "android-dhcp-14", DeviceType::kPhone},  // smart is the weakest of all
      {"Acme-TV", "MSFT 5.0", DeviceType::kTv},
      {"android-1a2b3c4d", "android-dhcp-9", DeviceType::kPhone},  // a type, but no name
  };
  for (const auto& c : kCases) {
    TEST_ASSERT_TRUE(readDhcp(dhcp(1, c.name, c.kind), h));
    expectType(c.type, h, c.name);
  }
  TEST_ASSERT_EQUAL(0, h.nameLen);
}

// ---- mDNS ---------------------------------------------------------------------------------

static void test_the_questions() {
  TEST_ASSERT_EQUAL(9, clients::mdnsServiceCount());
  uint8_t q[clients::kMdnsQuestionBytes];
  for (size_t i = 0; i < clients::mdnsServiceCount(); i++) {
    const size_t n = clients::buildMdnsQuestion(i, 0xABCD, q, sizeof(q));
    TEST_ASSERT_GREATER_THAN(20, n);
    const uint8_t head[] = {0xAB, 0xCD, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0}, tail[] = {0, 0, 12, 0, 1};
    TEST_ASSERT_EQUAL_HEX8_ARRAY(head, q, sizeof(head));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(tail, q + n - 5, 5);
    for (size_t cap = 0; cap < n; cap++) TEST_ASSERT_EQUAL(0, clients::buildMdnsQuestion(i, 1, q, cap));
  }
  TEST_ASSERT_EQUAL(0, clients::buildMdnsQuestion(clients::mdnsServiceCount(), 1, q, sizeof(q)));
}

static void test_what_the_services_tell() {
  const struct {
    const char* service;
    Instance instance;
    const char* name;
    DeviceType type;
  } kCases[] = {
      {"_googlecast",
       {"Acme-1a2b", {"id=1", "fn=Living room", "md=Chromecast"}},
       "Living room",
       DeviceType::kTv},
      {"_googlecast", {"Acme-1a2b", {"FN=Kitchen", "md=Nest Mini"}}, "Kitchen", DeviceType::kSpeaker},
      {"_googlecast", {"Acme-1a2b", {"fn=Acme", "md=Acme 1"}}, "Acme", DeviceType::kNone},
      {"_airplay", {"Bedroom", {"model=AppleTV11,1"}}, "Bedroom", DeviceType::kTv},
      {"_airplay", {"Bedroom-2", {"model=AudioAccessory5,1"}}, "Bedroom-2", DeviceType::kSpeaker},
      {"_companion-link",
       {"Dana's computer", {"rpMd=MacBookPro18,3"}},
       "Dana's computer",
       DeviceType::kLaptop},
      {"_ipp", {"x", {"ty=Acme 200"}}, "Acme 200", DeviceType::kPrinter},
      {"_printer", {"x", {"ty=Acme TV 200"}}, "Acme TV 200", DeviceType::kPrinter},
      {"_ipp", {"Acme", {}}, "", DeviceType::kPrinter},
      {"_androidtvremote2", {"Den", {}}, "Den", DeviceType::kTv},
      {"_hap", {"Hallway TV", {"md=Light Switch"}}, "", DeviceType::kSmart},
      {"_matter", {"1A2B-3C4D", {}}, "", DeviceType::kSmart},
      {"_spotify-connect", {"SpotifyConnect", {}}, "", DeviceType::kSpeaker},
  };
  Hint h;
  for (const auto& c : kCases) {
    TEST_ASSERT_TRUE_MESSAGE(readMdns(mdns(c.service, {c.instance}, ip(9)), c.service, h), c.service);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(c.name, h.name, c.service);
    TEST_ASSERT_EQUAL_MESSAGE(*c.name != 0, h.nameRank > clients::kDhcpNameRank, c.service);
    expectType(c.type, h, c.service);
  }
  // macOS: the model is in a record of its own.
  TEST_ASSERT_TRUE(
      readMdns(mdns("_companion-link", {{"Dana", {"x=1"}}}, ip(9), 7, "Mac14,2"), "_companion-link", h));
  TEST_ASSERT_EQUAL_STRING("Dana", h.name);
  expectType(DeviceType::kLaptop, h, "device-info");
}

static void test_a_group_and_a_shared_printer_are_no_device() {
  Hint h;
  const Instance group{"g", {"fn=All rooms", "md=Google Cast Group"}},
      own{"o", {"fn=Kitchen", "md=Nest Audio"}};
  TEST_ASSERT_FALSE(readMdns(mdns("_googlecast", {group}, ip(9)), "_googlecast", h));
  TEST_ASSERT_TRUE(readMdns(mdns("_googlecast", {group, own}, ip(9)), "_googlecast", h));
  TEST_ASSERT_EQUAL_STRING("Kitchen", h.name);
  TEST_ASSERT_FALSE(readMdns(mdns("_ipp", {{"Acme 200 @ Dana's Mac", {"ty=Acme 200"}}}, ip(9)), "_ipp", h));
}

static void test_answers_that_do_not_fit() {
  Hint h;
  const Instance tv{"Den", {"model=AppleTV11,1"}};
  const Bytes good = mdns("_airplay", {tv}, ip(9));
  TEST_ASSERT_TRUE(readMdns(good, "_airplay", h));
  TEST_ASSERT_TRUE(readMdns(mdns("_airplay", {tv}, 0), "_airplay", h));  // names no address
  TEST_ASSERT_FALSE(readMdns(good, "_airplay", h, ip(10)));              // for another device
  TEST_ASSERT_FALSE(readMdns(good, "_airplay", h, ip(9), 8));            // another id
  TEST_ASSERT_FALSE(readMdns(good, "_googlecast", h));                   // another service
  TEST_ASSERT_FALSE(readMdns(mdns("_airplay", {}, ip(9)), "_airplay", h));
  const auto bad = [&](size_t at, uint8_t v) {
    Bytes p = good;
    p[at] = v;
    return !readMdns(p, "_airplay", h);
  };
  TEST_ASSERT_TRUE(bad(2, 0));   // a question
  TEST_ASSERT_TRUE(bad(3, 3));   // an error
  TEST_ASSERT_TRUE(bad(5, 9));   // questions that aren't there
  TEST_ASSERT_TRUE(bad(6, 1));   // 259 records
  TEST_ASSERT_TRUE(bad(7, 60));  // records that aren't there
  // An instance that is no name below the service, and one that points at itself.
  Bytes p = mdns("_airplay", {}, 0);
  record(p, {"_airplay", "_tcp", "local"}, 12, {3, 'D', 'e', 'n', 0});
  TEST_ASSERT_FALSE(readMdns(p, "_airplay", h));
  p = mdns("_airplay", {}, 0);
  const size_t self = p.size() + 21 + 10;
  record(p, {"_airplay", "_tcp", "local"}, 12,
         {static_cast<uint8_t>(0xC0 | (self >> 8)), static_cast<uint8_t>(self)});
  TEST_ASSERT_FALSE(readMdns(p, "_airplay", h));
}

static void test_mdns_cut_at_every_byte() {
  const Bytes whole = mdns("_airplay", {{"Den", {"model=AppleTV11,1"}}}, ip(9));
  Hint h;
  for (size_t n = 0; n < whole.size(); n++)
    TEST_ASSERT_FALSE(readMdns(Bytes(whole.begin(), whole.begin() + static_cast<long>(n)), "_airplay", h));
  // A text longer than its record.
  Bytes p = mdns("_airplay", {{"Den", {}}}, 0);
  record(p, {"Den", "_airplay", "_tcp", "local"}, 16, {200, 'm', 'o', 'd', 'e', 'l', '=', 'T', 'V'});
  TEST_ASSERT_TRUE(readMdns(p, "_airplay", h));
  expectType(DeviceType::kNone, h, "cut text");
}

static void test_only_the_start_of_a_text_is_searched() {
  const auto typeOf = [](const std::string& s) {
    Hint h;
    clients::guessByWords(s.data(), s.size(), TypeFrom::kWord, h);
    return h.type;
  };
  TEST_ASSERT_TRUE(typeOf(std::string(61, '-') + "tv") == DeviceType::kTv);
  TEST_ASSERT_TRUE(typeOf(std::string(61, '-') + "tv-and-more") == DeviceType::kTv);
  TEST_ASSERT_TRUE(typeOf(std::string(61, '-') + "tablet") == DeviceType::kNone);  // no "tab" by cutting
  TEST_ASSERT_TRUE(typeOf(std::string(65, '-') + "tv") == DeviceType::kNone);
}

static void test_an_instance_named_twice() {
  Hint h;
  const Instance group{"g", {"fn=All rooms", "md=Google Cast Group"}},
      own{"o", {"fn=Kitchen", "md=Nest Audio"}};
  TEST_ASSERT_TRUE(readMdns(mdns("_googlecast", {group, group, own}, ip(9)), "_googlecast", h));
  TEST_ASSERT_EQUAL_STRING("Kitchen", h.name);
  Bytes p = mdns("_googlecast", {own}, ip(9));  // the first text counts
  const std::string other = "fn=Den";
  Bytes txt(1, static_cast<uint8_t>(other.size()));
  txt.insert(txt.end(), other.begin(), other.end());
  record(p, {"o", "_googlecast", "_tcp", "local"}, 16, txt);
  TEST_ASSERT_TRUE(readMdns(p, "_googlecast", h));
  TEST_ASSERT_EQUAL_STRING("Kitchen", h.name);
}

// ---- how much work one packet can make -----------------------------------------------------

// The texts that take the most work each: no UTF-8, half a word at every place, only edges, a long number.
static std::vector<std::string> nasty(size_t len) {
  std::vector<std::string> all = {std::string(len, '\x80'), std::string(len, '\xC3')};
  for (const char* s : {"\xC3\xBC", "\xC3\xBC\x80\x80", "s-", "shellypl-", "chromecast audi-", "nintend ",
                        "sS", "a1", "epson00000", "\xE2\x80\x99", ":arm6", "udhcp"}) {
    std::string t = s;
    while (t.size() < len) t += s;
    all.push_back(t.substr(0, len));
  }
  return all;
}

static void test_the_work_of_a_dhcp_request_is_bounded() {
  Hint h;
  uint64_t worst = 0;
  const auto look = [&](const Bytes& p) {
    clients::discoverySteps = 0;
    readDhcp(p, h);
    worst = std::max(worst, clients::discoverySteps);
  };
  for (const std::string& name : nasty(255))
    for (const std::string& kind : nasty(248))
      for (const char* begin : {"", "dhcpcd-", "MSFT "}) look(dhcp(1, name, begin + kind));
  Bytes pads = dhcpHead(1);  // nothing but padding
  pads.resize(1024);
  look(pads);
  printf("worst DHCP request: %llu steps\n", static_cast<unsigned long long>(worst));
  TEST_ASSERT_LESS_OR_EQUAL_UINT64(clients::kMaxDiscoverySteps, worst);
}

// The worst kind of answer that a search found (security review; its best had 124,833 steps, 63 more): four
// instances, each with two texts where a word begins at nearly every place and none fits, no name and no
// type, so that the next instance is looked at too. fuzz/make_seeds.py has the same one.
static Bytes slowAnswer() {
  Bytes p;
  for (size_t v : {size_t{7}, size_t{0x8400}, size_t{1}, size_t{0}, size_t{0}, size_t{0}}) put16(p, v);
  name(p, {"_googlecast", "_tcp", "local"});
  put16(p, 12);
  put16(p, 1);
  const auto add = [&](const Bytes& owner, uint16_t type, const Bytes& data) {
    p.insert(p.end(), owner.begin(), owner.end());
    for (size_t v : {size_t{type}, size_t{1}, size_t{0}, size_t{10}, data.size()}) put16(p, v);
    p.insert(p.end(), data.begin(), data.end());
    p[7]++;
  };
  const Bytes zone = {0xC0, 12};
  std::vector<Bytes> instances;
  for (char c : {'a', 'b', 'c', 'd'}) {
    Bytes i(52, 'x');
    i[0] = 51;
    i[1] = static_cast<uint8_t>(c);
    i.insert(i.end(), zone.begin(), zone.end());
    add(zone, 12, i);
    instances.push_back(i);
  }
  std::string text;
  while (text.size() < 102) text += "S\x80s";
  Bytes txt;
  for (const std::string& t : {"fn=" + text, "md=" + text.substr(0, 66)}) {
    txt.push_back(static_cast<uint8_t>(t.size()));
    txt.insert(txt.end(), t.begin(), t.end());
  }
  for (size_t i = 4; i-- > 0;) add(instances[i], 16, txt);  // the first one is found last
  while (p[7] < 32 && p.size() + 12 <= 1472) add(zone, 16, {});
  return p;
}

static void test_the_work_of_an_mdns_answer_is_bounded() {
  Hint h;
  uint64_t worst = 0;
  const auto look = [&](const char* service, const Bytes& p) {
    if (p.size() > 1472) return;  // more than one packet
    clients::discoverySteps = 0;
    readMdns(p, service, h);
    worst = std::max(worst, clients::discoverySteps);
  };
  const auto pointers = [](Bytes p, const std::string& service, const std::string& instance, int more) {
    Bytes target;
    name(target, {instance, service, "_tcp", "local"});
    for (int i = 0; i < more; i++) record(p, {service, "_tcp", "local"}, 12, target);
    return p;
  };
  for (const std::string& text : nasty(249)) {
    for (const char* service : {"_googlecast", "_airplay", "_ipp"}) {
      const std::string key = service[1] == 'g' ? "fn=" : service[1] == 'i' ? "ty=" : "model=";
      const Instance one{text.substr(0, 63), {key + text, "md=" + text}};
      look(service, pointers(mdns(service, {one}, ip(9)), service, one.name, 3));
      std::vector<Instance> four;
      for (char c : {'a', 'b', 'c', 'd'})
        four.push_back({c + text.substr(0, 20), {key + text.substr(0, 110), "md=" + text.substr(0, 110)}});
      look(service, mdns(service, four, ip(9)));
    }
  }
  // Many small records, and texts of nothing but empty strings.
  Bytes p = pointers(mdns("_airplay", {{"Den", {}}}, ip(9)), "_airplay", "Den", 3);
  while (p.size() < 1430) record(p, {"x"}, 16, {0});
  look("_airplay", p);
  p = pointers(mdns("_airplay", {{"Den", {}}}, ip(9)), "_airplay", "Den", 3);
  const std::vector<std::string> den = {"Den", "_airplay", "_tcp", "local"};
  record(p, den, 16, Bytes(1100, 0));
  look("_airplay", p);
  look("_googlecast", slowAnswer());
  TEST_ASSERT_GREATER_THAN_UINT64(120000, clients::discoverySteps);  // else it no longer does what it is for
  printf("worst mDNS answer: %llu steps\n", static_cast<unsigned long long>(worst));
  TEST_ASSERT_LESS_OR_EQUAL_UINT64(clients::kMaxDiscoverySteps, worst);
}

// ---- the table ----------------------------------------------------------------------------

static Hint hint(uint16_t mac, const char* name, uint8_t rank, DeviceType type = DeviceType::kNone,
                 TypeFrom from = TypeFrom::kNothing) {
  Hint h;
  h.mac[0] = 2;
  h.mac[4] = static_cast<uint8_t>(mac >> 8);
  h.mac[5] = static_cast<uint8_t>(mac);
  h.nameLen = static_cast<uint8_t>(strlen(name));
  memcpy(h.name, name, h.nameLen + 1u);
  h.nameRank = h.nameLen ? rank : 0;
  h.type = type;
  h.typeFrom = from;
  return h;
}

static std::string nameOf(const FoundDevices& t, uint16_t mac) {
  const clients::FoundDevice* d = t.find(hint(mac, "", 0).mac);
  return d ? std::string(clients::deviceTypeName(d->type)) + ":" + d->name : "-";
}

static std::string textOf(const FoundDevices& t) {
  std::string s(FoundDevices::kMaxText, 0);
  s.resize(t.serialize(&s[0], s.size()));
  return s;
}

static void test_the_better_source_wins_in_any_order() {
  const Hint all[] = {hint(1, "Acme TV", 1, DeviceType::kTv, TypeFrom::kWord),
                      hint(1, "Den", 9, DeviceType::kSpeaker, TypeFrom::kService),
                      hint(1, "", 0, DeviceType::kSmart, TypeFrom::kSmart), hint(1, "Room", 5)};
  size_t order[] = {0, 1, 2, 3};
  do {
    auto t = std::make_unique<FoundDevices>();
    for (size_t i : order) t->learn(all[i], true);
    TEST_ASSERT_EQUAL_STRING("speaker:Den", nameOf(*t, 1).c_str());
    const uint32_t r = t->revision();
    for (int round = 0; round < 3; round++)
      for (size_t i : order) t->learn(all[i], true);
    TEST_ASSERT_EQUAL_UINT32(r, t->revision());  // never back and forth
  } while (std::next_permutation(order, order + 4));
}

static void test_the_same_source_may_rename() {
  auto t = std::make_unique<FoundDevices>();
  t->learn(hint(1, "Den", 1, DeviceType::kTv, TypeFrom::kWord), true);
  const uint32_t r = t->revision();
  t->learn(hint(1, "Den", 1, DeviceType::kTv, TypeFrom::kWord), true);  // REQUEST right after DISCOVER
  TEST_ASSERT_EQUAL_UINT32(r, t->revision());
  t->learn(hint(1, "Den", 1, DeviceType::kSpeaker, TypeFrom::kWord), true);  // the same name: no new guess
  TEST_ASSERT_EQUAL_STRING("tv:Den", nameOf(*t, 1).c_str());
  t->learn(hint(1, "Hall Speaker", 1, DeviceType::kSpeaker, TypeFrom::kWord), true);
  TEST_ASSERT_EQUAL_STRING("speaker:Hall Speaker", nameOf(*t, 1).c_str());
  t->learn(hint(1, "Dana", 1), true);  // no word in it any more
  TEST_ASSERT_EQUAL_STRING(":Dana", nameOf(*t, 1).c_str());
  t->learn(hint(1, "", 0, DeviceType::kPrinter, TypeFrom::kService), true);
  t->learn(hint(1, "Acme TV", 1, DeviceType::kTv, TypeFrom::kWord), true);  // what it offers is surer
  TEST_ASSERT_EQUAL_STRING("printer:Acme TV", nameOf(*t, 1).c_str());
  t->learn(hint(3, "Den", 9, DeviceType::kTv, TypeFrom::kService), true);  // a wrong claim ...
  t->learn(hint(3, "Hall", 9, DeviceType::kSpeaker, TypeFrom::kService), true);
  TEST_ASSERT_EQUAL_STRING("speaker:Hall", nameOf(*t, 3).c_str());  // ... until the same source says better
  TEST_ASSERT_NOT_EQUAL(r, t->revision());
  t->learn(hint(2, "", 0), true);  // says nothing: no entry
  TEST_ASSERT_EQUAL(2, t->count());
}

static void test_a_new_name_keeps_the_type_another_source_told() {
  auto t = std::make_unique<FoundDevices>();
  t->learn(hint(1, "Acme Speaker 7", 1, DeviceType::kSpeaker, TypeFrom::kWord), true);  // DHCP
  t->learn(hint(1, "Kitchen", 8), true);                                                // AirPlay
  t->learn(hint(1, "Bath", 8), true);
  TEST_ASSERT_EQUAL_STRING("speaker:Bath", nameOf(*t, 1).c_str());
  t->learn(hint(1, "Bath TV", 8, DeviceType::kTv, TypeFrom::kWord), true);  // as sure, and newer
  TEST_ASSERT_EQUAL_STRING("tv:Bath TV", nameOf(*t, 1).c_str());
  t->learn(hint(1, "Bath", 8), true);  // now it was this name that told
  TEST_ASSERT_EQUAL_STRING(":Bath", nameOf(*t, 1).c_str());
}

static void test_a_flood_of_made_up_macs() {
  auto t = std::make_unique<FoundDevices>();
  for (uint16_t i = 0; i < 40; i++) t->learn(hint(i, "Mine", 1), true);
  const uint32_t r = t->revision();
  for (uint16_t i = 1000; i < 11000; i++) t->learn(hint(i, "Forged", 1), false);
  TEST_ASSERT_EQUAL(FoundDevices::kMax, t->count());
  TEST_ASSERT_EQUAL_UINT32(r, t->revision());  // nor does it write to flash
  for (uint16_t i = 0; i < 40; i++) TEST_ASSERT_EQUAL_STRING(":Mine", nameOf(*t, i).c_str());
  TEST_ASSERT_EQUAL_STRING(":Forged", nameOf(*t, 10999).c_str());
  TEST_ASSERT_EQUAL_STRING("-", nameOf(*t, 1000).c_str());
  // Full of devices that use the blocker: strangers have their few places.
  for (uint16_t i = 40; i < 88; i++) t->learn(hint(i, "Mine", 1), true);
  uint32_t full = t->revision();
  t->learn(hint(5000, "Forged", 1), false);
  TEST_ASSERT_EQUAL_STRING(":Forged", nameOf(*t, 5000).c_str());
  for (uint16_t i = 0; i < 88; i++) TEST_ASSERT_EQUAL_STRING(":Mine", nameOf(*t, i).c_str());
  TEST_ASSERT_EQUAL_UINT32(full, t->revision());
  t->learn(hint(0, "Mine", 1), true);  // heard again: not the oldest any more
  t->learn(hint(200, "New", 1), true);
  TEST_ASSERT_EQUAL_STRING(":New", nameOf(*t, 200).c_str());
  TEST_ASSERT_EQUAL_STRING(":Mine", nameOf(*t, 0).c_str());
  TEST_ASSERT_EQUAL_STRING("-", nameOf(*t, 1).c_str());
  full = t->revision();
  t->markClient(hint(5000, "", 0).mac);  // a stranger that asks for a name now
  TEST_ASSERT_EQUAL_STRING(":Forged", nameOf(*t, 5000).c_str());
  TEST_ASSERT_EQUAL_STRING("-", nameOf(*t, 2).c_str());
  TEST_ASSERT_NOT_EQUAL(full, t->revision());
  const std::string text = textOf(*t);
  TEST_ASSERT_EQUAL(FoundDevices::kMaxClients, std::count(text.begin(), text.end(), '\n'));
}

static void test_the_file() {
  auto t = std::make_unique<FoundDevices>(), back = std::make_unique<FoundDevices>();
  t->learn(hint(1, "Living Room TV", 9, DeviceType::kTv, TypeFrom::kService), true);
  t->learn(hint(2, "", 0, DeviceType::kSmart, TypeFrom::kSmart), true);
  t->learn(hint(3, "Stranger", 1), false);
  t->learn(hint(4, "Acme", 1), true);
  t->learn(hint(1, "Living Room TV", 9), true);  // the last one heard
  const std::string text = textOf(*t);
  TEST_ASSERT_EQUAL_STRING(
      "02:00:00:00:00:02 0 1 smart \n"
      "02:00:00:00:00:04 1 0 - Acme\n"
      "02:00:00:00:00:01 9 5 tv Living Room TV\n",
      text.c_str());
  back->parse(text.data(), text.size());
  TEST_ASSERT_EQUAL(3, back->count());
  TEST_ASSERT_TRUE(back->allClients());
  TEST_ASSERT_EQUAL_STRING(text.c_str(), textOf(*back).c_str());
  for (size_t n = 0; n < text.size(); n++) back->parse(text.data(), n);
  // The largest one fits.
  std::string longest;
  for (int i = 0; i < 32; i++) longest += "\xF0\x9F\x98\x80";
  t->clear();
  for (uint16_t i = 0; i < 96; i++)
    t->learn(hint(i, longest.c_str(), 10, DeviceType::kSpeaker, TypeFrom::kWord), true);
  const std::string full = textOf(*t);
  TEST_ASSERT_EQUAL(88, std::count(full.begin(), full.end(), '\n'));
}

static void test_a_damaged_file() {
  const std::string text =
      "rubbish\n"
      "\n"
      "02:00:00:00:00:01 1 0 - Good\n"
      "02:00:00:00:00:01 1 0 - Twice\n"
      "02:00:00:00:00:02 1 0 - Bad\x01name\n"
      "02:00:00:00:00:03 1 0 later Name\n"
      "02:00:00:00:00:04 1 9 tv Name\n"
      "02:00:00:00:00:05 0 0 - Name\n"
      "02:00:00:00:00:06 1 0 - \n"
      "02:00:00:00:00:07 0 0 - \n"
      "02:00:00:00:00:08 1 0 tv Name\n"
      "02:00:00:00:00:09 100 0 - Name\n"
      "01:00:00:00:00:0a 1 0 - Group\n"
      "02:00:00:00:00:0b 1\n"
      "02:00:00:00:00:0c 0 1 smart \n"
      "02:00:00:00:00:0d 1 0 - Cut";
  auto t = std::make_unique<FoundDevices>();
  t->parse(text.data(), text.size());
  TEST_ASSERT_EQUAL_STRING("02:00:00:00:00:01 1 0 - Good\n02:00:00:00:00:0c 0 1 smart \n",
                           textOf(*t).c_str());
}

// ---- the queue ----------------------------------------------------------------------------

static void test_the_queue_is_bounded() {
  auto q = std::make_unique<clients::PacketQueue<8, 32>>();
  clients::Packet p;
  TEST_ASSERT_FALSE(q->front(p));
  TEST_ASSERT_NULL(q->claim(33, 0));
  uint32_t taken = 0;
  for (int i = 0; i < 100; i++)
    if (uint8_t* room = q->claim(1, 5)) {
      *room = static_cast<uint8_t>(i);
      q->publish(1, static_cast<uint32_t>(i));
      taken++;
    }
  TEST_ASSERT_EQUAL(8, taken);
  for (int i = 0; i < 100; i++) q->claim(1, 5);
  for (uint32_t i = 0; i < 8; i++, q->pop()) {
    TEST_ASSERT_TRUE(q->front(p));
    TEST_ASSERT_EQUAL(i, p.data[0]);
    TEST_ASSERT_EQUAL(i, p.from);
  }
  TEST_ASSERT_FALSE(q->front(p));
  for (int i = 0; i < 100; i++)  // looked at and left: takes nothing from others
    TEST_ASSERT_NOT_NULL(q->claim(1, 900));
  for (int i = 0; i < 100; i++)  // emptied at once, but not more than so many in a second
    if (q->claim(1, 900)) {
      q->publish(1, 0);
      q->pop();
      taken++;
    }
  TEST_ASSERT_EQUAL(16, taken);
  TEST_ASSERT_NOT_NULL(q->claim(32, 1005));
}

// ---- the whole ----------------------------------------------------------------------------

struct TestLock final : hal::ILock {
  void lock() override {
    TEST_ASSERT_FALSE(held);
    held = true;
  }
  void unlock() override { held = false; }
  bool held = false;
};

struct Arp final : hal::IArpTable {
  bool macOf(uint32_t address, uint8_t (&mac)[6]) override {
    const auto it = table.find(address);
    if (it == table.end()) return false;
    memcpy(mac, hint(it->second, "", 0).mac, 6);
    return true;
  }
  std::map<uint32_t, uint16_t> table;
};

struct FileLock final : hal::ITryLock {
  bool tryLock(uint32_t) override { return !busy && !held && (held = true); }
  void unlock() override { held = false; }
  bool held = false, busy = false;  // busy: another task has it
};

struct Lan final : hal::ILanListener {
  void listen(bool on) override { listening = on; }
  void ask(const uint8_t* msg, size_t len) override { asked.emplace_back(msg, msg + len); }
  bool listening = false;
  std::vector<Bytes> asked;
};

struct Home {
  MemFileSystem fs;
  TestLock storeLock, lock;
  FileLock fileLock;
  Arp arp;
  Lan lan;
  CapturingLogger log;
  FakeClock clock;
  FakeRandom random;
  std::unique_ptr<clients::DeviceStore> store;
  std::unique_ptr<clients::LanInbox> inbox;
  std::unique_ptr<clients::DeviceFinder> finder;
  int writes = 0;

  explicit Home(bool on = true) {
    fs.onWrite = [this] {
      TEST_ASSERT_FALSE(lock.held || storeLock.held);
      TEST_ASSERT_TRUE(fileLock.held);
      writes++;
    };
    boot(on);
  }
  void boot(bool on = true) {
    finder.reset();
    store.reset(new clients::DeviceStore(fs, {}, HeapMemory::get(), storeLock, arp, log, clock));
    store->begin(nullptr);
    inbox.reset(new clients::LanInbox);
    finder.reset(new clients::DeviceFinder(*inbox, lan, *store, fs, {}, HeapMemory::get(), lock, fileLock,
                                           random, log, clock));
    finder->begin(on);
  }
  void lookup(uint8_t address, uint16_t mac) {
    arp.table[ip(address)] = mac;
    store->checkBanned(ip(address));
  }
  void receive(const Bytes& p) {  // as LanListener
    if (!inbox->open || !clients::mayBeDhcpRequest(p.data(), p.size())) return;
    if (uint8_t* room = inbox->dhcp.claim(p.size(), static_cast<uint32_t>(clock.monotonicMs()))) {
      std::copy(p.begin(), p.end(), room);
      inbox->dhcp.publish(p.size());
    }
  }
  // `mac`: who sent it; 0: the one that has the address.
  void answer(const Bytes& p, uint8_t address, uint16_t mac = 0) {
    if (!inbox->open) return;
    uint8_t* room = inbox->mdns.claim(p.size(), static_cast<uint32_t>(clock.monotonicMs()));
    TEST_ASSERT_NOT_NULL(room);
    std::copy(p.begin(), p.end(), room);
    inbox->mdns.publish(p.size(), ip(address), hint(mac ? mac : arp.table[ip(address)], "", 0).mac);
  }
  void wait(uint64_t ms) {
    for (uint64_t t = 0; t < ms; t += 1000) {
      clock.advanceMs(1000);
      finder->tick();
    }
  }
  // Until `service` is asked for. Returns the id of the question.
  uint16_t waitFor(const std::string& service) {
    for (int i = 0; i < 1000; i++) {
      const size_t before = lan.asked.size();
      wait(1000);
      if (lan.asked.size() == before) continue;
      const Bytes& q = lan.asked.back();
      if (std::string(q.begin() + 13, q.end()).compare(0, service.size(), service) == 0)
        return static_cast<uint16_t>(q[0] << 8 | q[1]);
    }
    TEST_FAIL_MESSAGE("never asked");
    return 0;
  }
  std::string found(uint16_t mac) {
    clients::DeviceKey k;
    memcpy(k.mac, hint(mac, "", 0).mac, 6);
    k.hasMac = true;
    clients::FoundView v;
    return finder->find(k, v) ? std::string(clients::deviceTypeName(v.type)) + ":" + v.name : "-";
  }
  std::string file() {
    const auto* b = fs.get(kFile);
    return b ? std::string(b->begin(), b->end()) : "<none>";
  }
};

static void test_a_phone_joins_and_is_remembered() {
  Home n;
  n.finder->tick();
  TEST_ASSERT_TRUE(n.lan.listening);
  n.receive(dhcp(1, "Acme-Nova-5", "android-dhcp-16", 1));
  n.receive(dhcp(1, "Acme-Nova-5", "android-dhcp-16", 3));
  n.finder->tick();
  TEST_ASSERT_EQUAL_STRING("phone:Acme Nova 5", n.found(1).c_str());
  n.wait(10 * kMinute);
  TEST_ASSERT_EQUAL_STRING("<none>", n.file().c_str());  // it has not used the blocker yet
  n.lookup(20, 1);
  n.wait(5000);
  TEST_ASSERT_EQUAL_STRING("02:00:00:00:00:01 1 2 phone Acme Nova 5\n", n.file().c_str());
  const int writes = n.writes;
  for (int i = 0; i < 5; i++) {
    n.receive(dhcp(1, "Acme-Nova-5", "android-dhcp-16", 1));
    n.wait(kHour);
  }
  TEST_ASSERT_EQUAL(writes, n.writes);
  n.boot();
  TEST_ASSERT_EQUAL_STRING("phone:Acme Nova 5", n.found(1).c_str());
  n.wait(2 * kHour);
  TEST_ASSERT_EQUAL(writes, n.writes);
}

static void test_names_that_change_all_the_time_write_once_an_hour() {
  Home n;
  n.lookup(20, 1);
  for (int i = 0; i < 10 * 60; i++) {
    n.receive(dhcp(1, "Name " + std::to_string(i)));
    n.wait(kMinute);
  }
  TEST_ASSERT_LESS_OR_EQUAL(11, n.writes);
  TEST_ASSERT_GREATER_THAN(8, n.writes);
}

static void test_mdns_answers() {
  Home n;
  n.lookup(9, 1);
  const Instance tv{"Den", {"model=AppleTV11,1"}};
  uint16_t id = n.waitFor("_airplay");
  n.answer(mdns("_airplay", {tv}, ip(9), id), 9);
  n.answer(mdns("_airplay", {tv}, ip(10), id), 10);  // never asked the blocker for a name
  n.finder->tick();
  TEST_ASSERT_EQUAL_STRING("tv:Den", n.found(1).c_str());
  // Another device has the address now, and never asked the blocker for a name.
  n.lookup(11, 2);
  id = n.waitFor("_airplay");
  n.answer(mdns("_airplay", {tv}, ip(11), id), 11, 77);
  n.finder->tick();
  TEST_ASSERT_EQUAL_STRING("-", n.found(2).c_str());
  TEST_ASSERT_EQUAL_STRING("-", n.found(77).c_str());
  // Too late, and an old one again.
  id = n.waitFor("_airplay");
  n.wait(4000);
  n.answer(mdns("_airplay", {tv}, ip(11), id), 11);
  n.finder->tick();
  n.waitFor("_airplay");
  n.answer(mdns("_airplay", {tv}, ip(11), id), 11);
  n.finder->tick();
  TEST_ASSERT_EQUAL_STRING("-", n.found(2).c_str());
  // The speaker that only plays music: a type, no name.
  n.receive(dhcp(2, "", kSpeakerClass));
  n.finder->tick();
  TEST_ASSERT_EQUAL_STRING("smart:", n.found(2).c_str());
  id = n.waitFor("_spotify-connect");
  n.answer(mdns("_spotify-connect", {{"SpotifyConnect", {}}}, ip(11), id), 11);
  n.finder->tick();
  TEST_ASSERT_EQUAL_STRING("speaker:", n.found(2).c_str());
  n.wait(2 * kHour);
  TEST_ASSERT_NOT_EQUAL(std::string::npos, n.file().find("02:00:00:00:00:02 0 3 speaker \n"));
}

static void test_several_devices_behind_one_mac() {
  Home n;
  for (int i = 0; i < 3; i++)
    for (uint8_t address : {20, 21}) {
      n.lookup(address, 1);
      n.wait(5000);
    }
  clients::DeviceView v;
  TEST_ASSERT_TRUE(n.store->describe(ip(20), v));
  TEST_ASSERT_TRUE(v.key.shared);
  n.receive(dhcp(1, "Repeater"));
  n.finder->tick();
  clients::FoundView f;
  TEST_ASSERT_FALSE(n.finder->find(v.key, f));
  n.wait(10 * kMinute);
  TEST_ASSERT_EQUAL_STRING("<none>", n.file().c_str());  // no client of ours by this MAC
  const uint16_t id = n.waitFor("_airplay");
  n.answer(mdns("_airplay", {{"Den", {"model=AppleTV11,1"}}}, ip(20), id), 20);
  n.finder->tick();
  TEST_ASSERT_EQUAL_STRING(":Repeater", n.found(1).c_str());  // nobody's answer counts for all of them
}

// 200 saved devices that are long gone, then new ones.
static void test_a_full_table_takes_new_devices() {
  Home n;
  std::string text;
  for (uint16_t i = 1000; i < 1200; i++) {
    char line[60];
    snprintf(line, sizeof(line), "02:00:00:00:%02x:%02x 1 0 - Old\n", i >> 8, i & 255);
    text += line;
  }
  n.fs.put(kFile, Bytes(text.begin(), text.end()));
  n.boot();
  n.receive(dhcp(1, "New"));  // joins before its first lookup
  n.finder->tick();
  TEST_ASSERT_EQUAL_STRING(":New", n.found(1).c_str());
  n.lookup(20, 1);
  n.wait(3000);
  n.lookup(21, 2);
  n.receive(dhcp(2, "Second"));  // known already: at once safe from the others
  for (uint16_t i = 0; i < 12; i++) {
    n.receive(dhcp(static_cast<uint16_t>(4000 + i), "Forged"));
    n.finder->tick();
  }
  TEST_ASSERT_EQUAL_STRING(":Second", n.found(2).c_str());
  for (uint16_t i = 0; i < 300; i++) {
    n.receive(dhcp(static_cast<uint16_t>(5000 + i), "Forged"));
    n.wait(1000);
  }
  TEST_ASSERT_EQUAL_STRING(":New", n.found(1).c_str());
  TEST_ASSERT_EQUAL_STRING(":Second", n.found(2).c_str());
  TEST_ASSERT_EQUAL_STRING(":Old", n.found(1199).c_str());
  n.lookup(22, 3);
  n.receive(dhcp(3, "Third"));
  n.finder->tick();
  TEST_ASSERT_EQUAL_STRING(":Third", n.found(3).c_str());
}

static void test_off_on_and_a_restart_bring_nothing_back() {
  Home n;
  n.lookup(20, 1);
  n.receive(dhcp(1, "Box"));
  n.wait(6 * kMinute);
  n.receive(dhcp(1, "Heard before"));
  n.finder->setOn(false);
  n.finder->setOn(true);
  n.finder->tick();
  TEST_ASSERT_EQUAL_STRING("-", n.found(1).c_str());  // nor what was waiting in the queue
  n.receive(dhcp(1, "Box"));
  n.wait(2 * kHour);
  n.finder->setOn(false);
  n.finder->setOn(true);
  n.boot();  // the power went before the next tick()
  TEST_ASSERT_EQUAL_STRING("-", n.found(1).c_str());
}

static void test_what_is_not_worth_a_place() {
  const Bytes good = dhcp(1, "Box");
  TEST_ASSERT_TRUE(clients::mayBeDhcpRequest(good.data(), good.size()));
  for (size_t n : {size_t{1}, size_t{239}}) TEST_ASSERT_FALSE(clients::mayBeDhcpRequest(good.data(), n));
  for (size_t at : {0, 1, 2, 236, 239}) {
    Bytes p = good;
    p[at] ^= 1;
    TEST_ASSERT_FALSE(clients::mayBeDhcpRequest(p.data(), p.size()));
  }
  const Bytes reply = mdns("_airplay", {}, 0, 7);
  TEST_ASSERT_TRUE(clients::mayBeMdnsReply(reply.data(), reply.size(), 7));
  TEST_ASSERT_FALSE(clients::mayBeMdnsReply(reply.data(), reply.size(), 8));
  TEST_ASSERT_FALSE(clients::mayBeMdnsReply(reply.data(), 11, 7));
}

static void test_a_few_packets_per_round() {
  Home n;
  for (uint16_t i = 1; i <= 8; i++) n.receive(dhcp(i, "Box"));
  n.finder->tick();
  TEST_ASSERT_EQUAL_STRING(":Box", n.found(4).c_str());
  TEST_ASSERT_EQUAL_STRING("-", n.found(5).c_str());
  n.finder->tick();
  TEST_ASSERT_EQUAL_STRING(":Box", n.found(8).c_str());
}

static void test_when_it_is_saved() {
  Home n;
  n.lookup(20, 1);
  n.receive(dhcp(1, "Box"));
  n.wait(5 * kMinute - 1000);
  TEST_ASSERT_EQUAL(0, n.writes);
  n.wait(2000);
  TEST_ASSERT_GREATER_THAN(0, n.writes);
  // A planned restart doesn't wait for the hour, and writes nothing if nothing changed.
  int writes = n.writes;
  n.finder->saveNow();
  TEST_ASSERT_EQUAL(writes, n.writes);
  n.receive(dhcp(1, "Den"));
  n.finder->tick();
  n.finder->saveNow();
  n.boot();
  TEST_ASSERT_EQUAL_STRING(":Den", n.found(1).c_str());
  n.finder->setOn(false);
  writes = n.writes;
  n.finder->saveNow();
  TEST_ASSERT_EQUAL(writes, n.writes);
}

static void test_switched_off_while_the_file_is_being_saved() {
  Home n;
  n.lookup(20, 1);
  n.receive(dhcp(1, "Box"));
  n.wait(6 * kMinute);
  n.fileLock.busy = true;
  n.finder->setOn(false);
  n.finder->setOn(true);
  TEST_ASSERT_EQUAL_STRING("-", n.found(1).c_str());
  n.fileLock.busy = false;
  n.receive(dhcp(1, "New"));
  n.finder->tick();
  TEST_ASSERT_EQUAL_STRING("<none>", n.file().c_str());
  n.receive(dhcp(1, "New"));
  n.wait(2 * kHour);
  TEST_ASSERT_EQUAL_STRING("02:00:00:00:00:01 1 0 - New\n", n.file().c_str());
}

static void test_each_service_has_its_own_rank() {
  const Instance all{"Den", {"fn=Den", "ty=Den"}};
  std::vector<uint8_t> ranks = {clients::kDhcpNameRank};
  for (const char* s :
       {"_printer", "_ipp", "_androidtvremote2", "_companion-link", "_airplay", "_googlecast"}) {
    Hint h;
    TEST_ASSERT_TRUE(readMdns(mdns(s, {all}, ip(9)), s, h));
    TEST_ASSERT_GREATER_THAN_MESSAGE(ranks.back(), h.nameRank, s);
    ranks.push_back(h.nameRank);
  }
}

static void test_one_question_per_minute_in_turn() {
  Home n;
  n.wait(18 * kMinute + 1000);
  TEST_ASSERT_EQUAL(18, n.lan.asked.size());
  for (size_t i = 0; i < 9; i++) {
    const Bytes &a = n.lan.asked[i], &b = n.lan.asked[i + 9];
    TEST_ASSERT_TRUE(Bytes(a.begin() + 2, a.end()) == Bytes(b.begin() + 2, b.end()));
    for (size_t k = 0; k < i; k++)
      TEST_ASSERT_FALSE(Bytes(a.begin() + 2, a.end()) ==
                        Bytes(n.lan.asked[k].begin() + 2, n.lan.asked[k].end()));
  }
}

static void test_switched_off_forgets_everything() {
  Home n;
  n.lookup(20, 1);
  n.receive(dhcp(1, "Box"));
  n.wait(6 * kMinute);
  TEST_ASSERT_NOT_EQUAL(std::string("<none>"), n.file());
  n.receive(dhcp(1, "Late"));
  n.finder->setOn(false);
  TEST_ASSERT_EQUAL_STRING("-", n.found(1).c_str());  // at once, also while a download holds tick() up
  n.fs.failRemovePath = kFile;
  const size_t asked = n.lan.asked.size();
  n.finder->tick();
  TEST_ASSERT_FALSE(n.lan.listening);
  n.fs.failRemovePath.clear();
  n.receive(dhcp(1, "Later"));
  n.wait(3 * kMinute);
  TEST_ASSERT_EQUAL_STRING("<none>", n.file().c_str());
  TEST_ASSERT_EQUAL(asked, n.lan.asked.size());
  n.finder->setOn(true);
  n.wait(2000);
  TEST_ASSERT_TRUE(n.lan.listening);
  TEST_ASSERT_EQUAL_STRING("-", n.found(1).c_str());
}

static void test_off_and_on_between_two_ticks_forgets_too() {
  Home n;
  n.lookup(20, 1);
  n.receive(dhcp(1, "Box"));
  n.wait(6 * kMinute);
  n.finder->setOn(false);
  n.finder->setOn(true);
  TEST_ASSERT_EQUAL_STRING("-", n.found(1).c_str());
  n.finder->tick();
  TEST_ASSERT_EQUAL_STRING("-", n.found(1).c_str());
  n.wait(2 * kHour);
  TEST_ASSERT_EQUAL_STRING("<none>", n.file().c_str());  // nor an empty one
}

static void test_a_start_with_the_setting_off() {
  Home n;
  const std::string text = "02:00:00:00:00:01 1 0 - Box\n";
  n.fs.put(kFile, Bytes(text.begin(), text.end()));
  n.boot(false);
  n.wait(5 * kMinute);
  TEST_ASSERT_FALSE(n.lan.listening);
  TEST_ASSERT_EQUAL(0, n.lan.asked.size());
  TEST_ASSERT_EQUAL_STRING("-", n.found(1).c_str());
  TEST_ASSERT_EQUAL_STRING("<none>", n.file().c_str());
}

static void test_a_file_that_cannot_be_read_or_written() {
  Home n;
  const std::string text = "02:00:00:00:00:01 1 0 - Box\n";
  n.fs.put(kFile, Bytes(text.begin(), text.end()));
  n.fs.failReadPath = kFile;
  n.boot();
  TEST_ASSERT_EQUAL_STRING("-", n.found(1).c_str());
  n.fs.failReadPath.clear();
  n.lookup(20, 2);
  n.receive(dhcp(2, "New"));
  n.fs.failOpenWrite = true;
  n.wait(6 * kMinute);
  TEST_ASSERT_EQUAL_STRING(text.c_str(), n.file().c_str());
  n.fs.failOpenWrite = false;
  n.wait(kHour);
  TEST_ASSERT_EQUAL_STRING("02:00:00:00:00:02 1 0 - New\n", n.file().c_str());
}

static void test_without_memory_nothing_is_found() {
  Home n;
  n.finder.reset();
  HeapMemory::limit = 1000;
  clients::DeviceFinder f(*n.inbox, n.lan, *n.store, n.fs, {}, HeapMemory::get(), n.lock, n.fileLock,
                          n.random, n.log, n.clock);
  TEST_ASSERT_FALSE(f.begin(true));
  f.setOn(false);
  f.setOn(true);
  f.tick();
  clients::FoundView v;
  TEST_ASSERT_FALSE(f.find(clients::DeviceKey{}, v));
  HeapMemory::reset();
}

static void test_the_owners_file_is_never_touched() {
  Home n;
  const std::string mine = "02:00:00:00:00:01 192.168.1.20 192.168.1.20 - phone Dana\n";
  n.fs.put("/devices.txt", Bytes(mine.begin(), mine.end()));
  n.boot();
  n.lookup(20, 1);
  n.receive(dhcp(1, "Acme-TV"));
  n.wait(2 * kHour);
  clients::DeviceView v;
  TEST_ASSERT_TRUE(n.store->describe(ip(20), v));
  TEST_ASSERT_EQUAL_STRING("Dana", v.name);
  TEST_ASSERT_TRUE(v.type == DeviceType::kPhone);
  TEST_ASSERT_TRUE(*n.fs.get("/devices.txt") == Bytes(mine.begin(), mine.end()));
  TEST_ASSERT_EQUAL_STRING("tv:Acme TV", n.found(1).c_str());
}

void setUp() {
  HeapMemory::reset();
}
void tearDown() {
  TEST_ASSERT_EQUAL(0, HeapMemory::used);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_a_phone_that_joins);
  RUN_TEST(test_a_type_without_a_name);
  RUN_TEST(test_what_is_no_request_of_a_client);
  RUN_TEST(test_dhcp_cut_at_every_byte);
  RUN_TEST(test_dhcp_options_that_lie);
  RUN_TEST(test_names_as_they_are_shown);
  RUN_TEST(test_long_names_are_cut_between_characters);
  RUN_TEST(test_types_by_a_word);
  RUN_TEST(test_types_by_the_dhcp_program);
  RUN_TEST(test_a_word_in_the_name_wins_over_the_dhcp_program);
  RUN_TEST(test_the_questions);
  RUN_TEST(test_what_the_services_tell);
  RUN_TEST(test_a_group_and_a_shared_printer_are_no_device);
  RUN_TEST(test_answers_that_do_not_fit);
  RUN_TEST(test_mdns_cut_at_every_byte);
  RUN_TEST(test_only_the_start_of_a_text_is_searched);
  RUN_TEST(test_an_instance_named_twice);
  RUN_TEST(test_the_work_of_a_dhcp_request_is_bounded);
  RUN_TEST(test_the_work_of_an_mdns_answer_is_bounded);
  RUN_TEST(test_the_better_source_wins_in_any_order);
  RUN_TEST(test_the_same_source_may_rename);
  RUN_TEST(test_a_new_name_keeps_the_type_another_source_told);
  RUN_TEST(test_a_flood_of_made_up_macs);
  RUN_TEST(test_the_file);
  RUN_TEST(test_a_damaged_file);
  RUN_TEST(test_the_queue_is_bounded);
  RUN_TEST(test_a_phone_joins_and_is_remembered);
  RUN_TEST(test_names_that_change_all_the_time_write_once_an_hour);
  RUN_TEST(test_mdns_answers);
  RUN_TEST(test_several_devices_behind_one_mac);
  RUN_TEST(test_a_full_table_takes_new_devices);
  RUN_TEST(test_off_on_and_a_restart_bring_nothing_back);
  RUN_TEST(test_what_is_not_worth_a_place);
  RUN_TEST(test_a_few_packets_per_round);
  RUN_TEST(test_when_it_is_saved);
  RUN_TEST(test_switched_off_while_the_file_is_being_saved);
  RUN_TEST(test_each_service_has_its_own_rank);
  RUN_TEST(test_one_question_per_minute_in_turn);
  RUN_TEST(test_switched_off_forgets_everything);
  RUN_TEST(test_off_and_on_between_two_ticks_forgets_too);
  RUN_TEST(test_a_start_with_the_setting_off);
  RUN_TEST(test_a_file_that_cannot_be_read_or_written);
  RUN_TEST(test_without_memory_nothing_is_found);
  RUN_TEST(test_the_owners_file_is_never_touched);
  return UNITY_END();
}
