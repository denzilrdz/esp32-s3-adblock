// Services, safe search, and what a profile says about a name.

#include <unity.h>

#include <cstring>
#include <set>
#include <string>
#include <vector>

#include "fakes/heap_memory.h"
#include "family/services.h"
#include "family_tests.h"

using dns::FamilyStep;
using family::Closed;
using family::Layer;
using family::Profile;
using family::ProfileTable;
using family::Service;
using family::Status;
using family::YoutubeMode;

using News = family::ProfileTable::News;

namespace {

FamilyStep ask(const Profile& p, const char* name, family::Trace* t = nullptr,
               Closed::By closed = Closed::By::kNothing, dns::RewriteAnswer* out = nullptr) {
  dns::RewriteAnswer rw;
  return family::judge(p, closed, name, strlen(name), out ? *out : rw, t);
}
bool blocked(const Profile& p, const char* name) {
  return ask(p, name) == FamilyStep::kBlocked;
}
Status rule(Profile& p, bool allow, const std::string& name) {
  return p.addRule(allow, name.data(), name.size());
}

void test_services_have_ids_and_names() {
  std::set<std::string> ids;
  for (size_t i = 0; i < family::kServiceCount; i++) {
    const std::string id = family::serviceId(i);
    TEST_ASSERT_TRUE(!id.empty() && id.size() <= family::kMaxServiceId && *family::serviceName(i));
    TEST_ASSERT_EQUAL(i, family::serviceById(id.data(), id.size()));
    ids.insert(id);
  }
  TEST_ASSERT_EQUAL(family::kServiceCount, ids.size());
  TEST_ASSERT_EQUAL(-1, family::serviceById("youtub", 6));
  TEST_ASSERT_GREATER_THAN(150, family::serviceNames());
}

void test_youtube_leaves_the_rest_of_google_alone() {
  Profile p = profile("Kids");
  p.services = bit(Service::kYoutube);
  for (const char* n :
       {"youtube.com", "www.youtube.com", "youtu.be", "i.ytimg.com", "youtubei.googleapis.com",
        "rr1---sn-4g5e6nsz.googlevideo.com", "yt3.ggpht.com", "music.youtube.com"})
    TEST_ASSERT_TRUE_MESSAGE(blocked(p, n), n);
  for (const char* n :
       {"accounts.youtube.com", "accounts.google.com", "mail.google.com", "maps.googleapis.com",
        "play.googleapis.com", "lh3.ggpht.com", "lh3.googleusercontent.com", "www.google.com",
        "googleapis.com", "notyoutube.com", "youtube.com.example.org"})
    TEST_ASSERT_FALSE_MESSAGE(blocked(p, n), n);
}

// For a name that an answer leads to: rules and services, but neither a bedtime nor safe search.
void test_the_target_of_an_answer() {
  using dns::ProfileStep;
  Profile p = profile("Kids");
  p.services = bit(Service::kYoutube);
  p.safeSearch = true;
  rule(p, false, "tracker.example");
  rule(p, true, "good.tracker.example");
  const auto target = [&](const char* n, family::Trace* t = nullptr) {
    return static_cast<int>(family::judgeTarget(p, n, strlen(n), t));
  };
  family::Trace t;
  TEST_ASSERT_EQUAL(static_cast<int>(ProfileStep::kBlocked), target("x.tracker.example", &t));
  ASSERT_SAME(Layer::kBlock, t.layer);
  TEST_ASSERT_EQUAL(2, t.offset);
  TEST_ASSERT_EQUAL(static_cast<int>(ProfileStep::kAllowed), target("good.tracker.example"));
  TEST_ASSERT_EQUAL(static_cast<int>(ProfileStep::kBlocked), target("i.ytimg.com"));
  TEST_ASSERT_EQUAL(static_cast<int>(ProfileStep::kBlocked), target("mask.icloud.com"));
  TEST_ASSERT_EQUAL(static_cast<int>(ProfileStep::kNone), target("www.google.com"));
}

void test_names_of_two_services_need_both() {
  Profile p = profile("Kids");
  p.services = bit(Service::kInstagram);
  TEST_ASSERT_TRUE(blocked(p, "www.instagram.com"));
  TEST_ASSERT_FALSE(blocked(p, "scontent.xx.fbcdn.net"));
  TEST_ASSERT_FALSE(blocked(p, "www.facebook.com"));
  p.services |= bit(Service::kFacebook);
  family::Trace t;
  const char* name = "scontent.xx.fbcdn.net";
  ASSERT_SAME(FamilyStep::kBlocked, ask(p, name, &t));
  ASSERT_SAME(Layer::kService, t.layer);
  TEST_ASSERT_EQUAL_STRING("fbcdn.net", name + t.offset);
  TEST_ASSERT_EQUAL_HEX32(bit(Service::kFacebook) | bit(Service::kInstagram), t.services);
}

void test_the_most_specific_entry_counts() {
  const auto see = [](uint32_t services, const std::vector<const char*>& path) {
    family::ServiceWalk w(services);
    for (const char* n : path)
      if (w.see(blocklist::hashDomain(n, strlen(n)))) return true;
    return false;
  };
  // fbcdn.net needs both services; what comes after it doesn't count any more.
  TEST_ASSERT_FALSE(see(bit(Service::kFacebook), {"fbcdn.net", "facebook.com"}));
  TEST_ASSERT_TRUE(see(bit(Service::kFacebook), {"example.com", "facebook.com"}));
}

void test_minecraft_for_schools_and_prime_video() {
  Profile p = profile("Kids");
  p.services = bit(Service::kMinecraft) | bit(Service::kPrimeVideo) | bit(Service::kAi);
  for (const char* n : {"www.minecraft.net", "api.minecraftservices.com", "atv-ps.amazon.com",
                        "atv-ps-eu.amazon.co.uk", "duck.ai"})
    TEST_ASSERT_TRUE_MESSAGE(blocked(p, n), n);
  for (const char* n : {"education.minecraft.net", "x.education.minecraft.net",
                        "client.discovery.minecraft-services.net", "www.amazon.com", "duckduckgo.com"})
    TEST_ASSERT_FALSE_MESSAGE(blocked(p, n), n);
}

void test_every_service_blocks_itself_only() {
  const struct {
    Service s;
    const char* name;
  } sites[] = {{Service::kTiktok, "www.tiktok.com"},
               {Service::kWhatsapp, "g.whatsapp.net"},
               {Service::kSnapchat, "app.snapchat.com"},
               {Service::kX, "x.com"},
               {Service::kReddit, "www.reddit.com"},
               {Service::kDiscord, "gateway.discord.gg"},
               {Service::kTwitch, "gql.twitch.tv"},
               {Service::kNetflix, "www.netflix.com"},
               {Service::kDisney, "www.disneyplus.com"},
               {Service::kPrimeVideo, "www.primevideo.com"},
               {Service::kSpotify, "open.spotify.com"},
               {Service::kRoblox, "www.roblox.com"},
               {Service::kMinecraft, "www.minecraft.net"},
               {Service::kEpic, "www.fortnite.com"},
               {Service::kSteam, "store.steampowered.com"},
               {Service::kPlaystation, "store.playstation.com"},
               {Service::kXbox, "title.mgt.xboxlive.com"},
               {Service::kTelegram, "web.telegram.org"},
               {Service::kAi, "chatgpt.com"},
               {Service::kYoutube, "m.youtube.com"},
               {Service::kFacebook, "m.facebook.com"},
               {Service::kInstagram, "i.instagram.com"},
               {Service::kThreads, "www.threads.com"}};
  TEST_ASSERT_EQUAL(family::kServiceCount, sizeof(sites) / sizeof(sites[0]));
  for (const auto& s : sites) {
    Profile p = profile("Kids");
    p.services = bit(s.s);
    TEST_ASSERT_TRUE_MESSAGE(blocked(p, s.name), s.name);
    p.services = family::kAllServices & ~bit(s.s);
    TEST_ASSERT_FALSE_MESSAGE(blocked(p, s.name), s.name);
  }
}

std::string target(const char* name, bool search, YoutubeMode y) {
  const char* t = family::safeSearchTarget(name, strlen(name), search, y);
  return t ? t : "";
}

void test_safe_search_targets() {
  const auto search = [](const char* n) { return target(n, true, YoutubeMode::kAny); };
  for (const char* n : {"www.google.com", "www.google.de", "www.google.co.uk", "www.google.com.au",
                        "www.google.ad", "www.google.ws"})
    TEST_ASSERT_EQUAL_STRING("forcesafesearch.google.com", search(n).c_str());
  TEST_ASSERT_EQUAL_STRING("strict.bing.com", search("www.bing.com").c_str());
  TEST_ASSERT_EQUAL_STRING("safe.duckduckgo.com", search("duckduckgo.com").c_str());
  TEST_ASSERT_EQUAL_STRING("safe.duckduckgo.com", search("start.duckduckgo.com").c_str());
  TEST_ASSERT_EQUAL_STRING("safesearch.pixabay.com", search("pixabay.com").c_str());
  TEST_ASSERT_EQUAL_STRING("forcesafe.search.brave.com", search("search.brave.com").c_str());
  TEST_ASSERT_EQUAL_STRING("strict-safe-search.ecosia.org", search("www.ecosia.org").c_str());
  for (const char* n : {"mail.google.com", "www.google.com.evil.org", "www.google.", "www.google.xx",
                        "forcesafesearch.google.com", "strict.bing.com", "safe.duckduckgo.com",
                        "www.youtube.com", "cdn.search.brave.com", "forcesafe.search.brave.com"})
    TEST_ASSERT_EQUAL_STRING_MESSAGE("", search(n).c_str(), n);
  for (const char* n : {"www.youtube.com", "m.youtube.com", "youtubei.googleapis.com",
                        "youtube.googleapis.com", "www.youtube-nocookie.com"}) {
    TEST_ASSERT_EQUAL_STRING("restrict.youtube.com", target(n, false, YoutubeMode::kStrict).c_str());
    TEST_ASSERT_EQUAL_STRING("restrictmoderate.youtube.com", target(n, true, YoutubeMode::kModerate).c_str());
  }
  TEST_ASSERT_EQUAL_STRING("", target("www.google.com", false, YoutubeMode::kStrict).c_str());
}

void test_side_doors_of_duckduckgo() {
  Profile p = profile("Kids");
  rule(p, true, "duckduckgo.com");  // means the search page, which has its safe search
  for (const char* n : {"html.duckduckgo.com", "lite.duckduckgo.com"}) {
    p.safeSearch = false;
    ASSERT_SAME(FamilyStep::kAllowed, ask(p, n));
    p.safeSearch = true;
    family::Trace t;
    ASSERT_SAME(FamilyStep::kNoSafeSearch, ask(p, n, &t));
    ASSERT_SAME(Layer::kSafeSearch, t.layer);
    t.skipSafeSearch = true;
    ASSERT_SAME(FamilyStep::kAllowed, ask(p, n, &t));
  }
}

void test_safe_search_answers_with_an_alias() {
  Profile p = profile("Kids");
  p.safeSearch = true;
  for (const uint16_t type : {uint16_t{1}, uint16_t{28}, uint16_t{65}}) {  // A, AAAA, HTTPS
    dns::RewriteAnswer rw;
    rw.hasV4 = true;  // left from the query before
    ASSERT_SAME(FamilyStep::kRewrite, ask(p, "www.google.de", nullptr, Closed::By::kNothing, &rw));
    TEST_ASSERT_TRUE(rw.forwards());
    TEST_ASSERT_FALSE(rw.hasV4);
    dns::Query q, out;
    TEST_ASSERT_TRUE(dns::makeSelfQuery("www.google.de", type, q));
    TEST_ASSERT_TRUE(dns::rewriteTargetQuery(q, rw, out));
    TEST_ASSERT_EQUAL_STRING("forcesafesearch.google.com", out.qname);
    TEST_ASSERT_EQUAL(type, out.qtype);
  }
}

void test_order_inside_a_profile() {
  Profile p = profile("Kids");
  p.services = bit(Service::kYoutube);
  p.youtube = YoutubeMode::kStrict;
  ASSERT_SAME(Status::kOk, rule(p, false, "*.Example.com."));
  ASSERT_SAME(Status::kOk, rule(p, true, "school.example.com"));
  family::Trace t;
  ASSERT_SAME(FamilyStep::kBlocked, ask(p, "a.example.com", &t));
  ASSERT_SAME(Layer::kBlock, t.layer);
  ASSERT_SAME(FamilyStep::kAllowed, ask(p, "x.school.example.com", &t));
  ASSERT_SAME(Layer::kAllow, t.layer);
  TEST_ASSERT_EQUAL(2, t.offset);
  ASSERT_SAME(FamilyStep::kNone, ask(p, "example.org"));
  // Allow wins as in the rules for everyone, also from further up the name.
  ASSERT_SAME(Status::kOk, rule(p, true, "shop.org"));
  ASSERT_SAME(Status::kOk, rule(p, false, "games.shop.org"));
  ASSERT_SAME(FamilyStep::kAllowed, ask(p, "games.shop.org"));
  // An allowed service still has its restricted mode.
  ASSERT_SAME(Status::kOk, rule(p, true, "youtube.com"));
  ASSERT_SAME(FamilyStep::kRewriteAllowed, ask(p, "www.youtube.com"));
  ASSERT_SAME(FamilyStep::kAllowed, ask(p, "music.youtube.com"));
  ASSERT_SAME(FamilyStep::kBlocked, ask(p, "i.ytimg.com"));
  // Nothing opens a bedtime or a pause, but the names a device needs to see the network.
  for (const Closed::By by : {Closed::By::kBedtime, Closed::By::kPause}) {
    for (const char* n : {"school.example.com", "www.google.com", "x.captive.apple.com", "evilpool.ntp.org"})
      ASSERT_SAME(FamilyStep::kPaused, ask(p, n, nullptr, by));
    ASSERT_SAME(FamilyStep::kNone, ask(p, "captive.apple.com", nullptr, by));
    ASSERT_SAME(FamilyStep::kNone, ask(p, "2.pool.ntp.org", nullptr, by));
    ASSERT_SAME(FamilyStep::kNone,
                ask(p, "epdg.epc.mnc001.mcc262.pub.3gppnetwork.org", nullptr, by));  // Wi-Fi calls
    ASSERT_SAME(FamilyStep::kPaused, ask(p, "evilpub.3gppnetwork.org", nullptr, by));
  }
}

// Whatever is in it: a profile that is only used for pausing must work on an iPhone at once.
void test_private_relay_is_off_for_every_profile() {
  const auto relay = [](const Profile& p, Closed::By closed = Closed::By::kNothing) {
    for (const char* n : {"mask.icloud.com", "mask-h2.icloud.com"}) {
      family::Trace t;
      ASSERT_SAME(FamilyStep::kRefused, ask(p, n, &t, closed));
      ASSERT_SAME(Layer::kRelay, t.layer);
    }
  };
  Profile p = profile("Kids");
  relay(p);
  relay(p, Closed::By::kPause);
  rule(p, true, "icloud.com");  // was not meant for this
  relay(p);
  relay(p, Closed::By::kBedtime);
  p.safeSearch = true;
  relay(p);
}

void test_leaving_out_what_decided() {
  Profile p = profile("Kids");
  p.services = bit(Service::kReddit);
  rule(p, false, "reddit.com");
  rule(p, true, "old.reddit.com");
  family::Trace t;
  ASSERT_SAME(FamilyStep::kAllowed, ask(p, "old.reddit.com", &t));
  t.skipAllow = t.offset;
  ASSERT_SAME(FamilyStep::kBlocked, ask(p, "old.reddit.com", &t));
  ASSERT_SAME(Layer::kBlock, t.layer);
  t.skipBlock = t.offset;
  ASSERT_SAME(FamilyStep::kBlocked, ask(p, "old.reddit.com", &t));
  ASSERT_SAME(Layer::kService, t.layer);
  t.skipServices = true;
  ASSERT_SAME(FamilyStep::kNone, ask(p, "old.reddit.com", &t));
}

void test_limits_of_a_profile() {
  Profile p = profile("Kids");
  ASSERT_SAME(Status::kBadRule, rule(p, true, "nodots"));
  ASSERT_SAME(Status::kOk, rule(p, true, "a.com"));
  ASSERT_SAME(Status::kOk, rule(p, true, "A.com"));
  TEST_ASSERT_EQUAL(1, p.rules());
  ASSERT_SAME(Status::kRuleInBothLists, rule(p, false, "a.com"));
  const auto name = [](int i) { return "d" + std::to_string(i) + ".com"; };
  for (int i = 1; i < 64; i++) ASSERT_SAME(Status::kOk, rule(p, i % 2, name(i)));
  ASSERT_SAME(Status::kTooManyRules, rule(p, true, "one-more.com"));
  for (int i = 1; i < 64; i++)
    ASSERT_SAME(i % 2 ? FamilyStep::kAllowed : FamilyStep::kBlocked, ask(p, name(i).c_str()));
  Profile longRules = profile("Long");
  const std::string label = "." + std::string(60, 'x');
  int added = 0;
  while (added < 64 &&
         rule(longRules, false, std::to_string(added) + label + label + label + ".com") == Status::kOk)
    added++;
  TEST_ASSERT_TRUE(added > 15 && added < 64);

  for (int i = 0; i < 8; i++) ASSERT_SAME(Status::kOk, p.addBedtime({1, 0, 60}));
  ASSERT_SAME(Status::kTooManyBedtimes, p.addBedtime({1, 0, 60}));
  ASSERT_SAME(Status::kBadBedtime, longRules.addBedtime({0, 0, 60}));
  ASSERT_SAME(Status::kNameTaken, p.setName("everyONE", 8));
  ASSERT_SAME(Status::kBadName, p.setName("  ", 2));
  ASSERT_SAME(Status::kBadName, p.setName("a\nb", 3));
  TEST_ASSERT_EQUAL_STRING("Kids", p.name);
}

const uint8_t kMacA[6] = {0x02, 0, 0, 0, 0, 0x0A}, kMacB[6] = {0x02, 0, 0, 0, 0, 0x0B};

void test_devices_in_both_forms() {
  const family::ProfileTablePtr t = family::makeProfileTable(HeapMemory::get());
  const auto who = [&](const uint8_t* mac, const char* ip) { return t->profileOf(seenAt(mac, ip)); };
  uint8_t kids, guests, none;
  ASSERT_SAME(Status::kOk, t->put(profile("Kids"), kids));
  ASSERT_SAME(Status::kOk, t->put(profile("Guests"), guests));
  ASSERT_SAME(Status::kNameTaken, t->put(profile("KIDS"), none));
  ASSERT_SAME(Status::kNotFound, t->assign(7, key("192.168.1.20")));
  for (const char* bad : {"nonsense", "0.1.2.3", "127.0.0.1", "0.0.0.0", ""})
    ASSERT_SAME(Status::kBadDevice, t->assign(kids, key(bad)));
  ASSERT_SAME(Status::kOk, t->assign(kids, key("192.168.1.20")));
  TEST_ASSERT_EQUAL(kids, who(nullptr, "192.168.1.20"));
  TEST_ASSERT_EQUAL(kids, who(kMacA, "192.168.1.20"));
  // Its MAC is seen: from now on it is that device, at any address.
  ASSERT_SAME(News::kFound, t->learn(seenAt(kMacA, "192.168.1.20"), true));
  ASSERT_SAME(News::kNone, t->learn(seenAt(kMacA, "192.168.1.20"), true));
  TEST_ASSERT_EQUAL(1, t->devices());
  TEST_ASSERT_EQUAL(kids, who(kMacA, "192.168.1.99"));
  TEST_ASSERT_EQUAL(0, who(kMacB, "192.168.1.20"));
  TEST_ASSERT_EQUAL(kids, who(nullptr, "192.168.1.20"));  // after a restart
  // Another device gets the address, the first one moves.
  ASSERT_SAME(News::kMoved, t->learn(seenAt(kMacB, "192.168.1.20"), false));
  TEST_ASSERT_EQUAL(0, who(nullptr, "192.168.1.20"));
  ASSERT_SAME(News::kMoved, t->learn(seenAt(kMacA, "192.168.1.21"), false));
  TEST_ASSERT_EQUAL(kids, who(nullptr, "192.168.1.21"));
  // One chosen by this address counts before one that was here last; a known MAC before both.
  ASSERT_SAME(Status::kOk, t->assign(guests, key("192.168.1.21")));
  TEST_ASSERT_EQUAL(guests, who(nullptr, "192.168.1.21"));
  TEST_ASSERT_EQUAL(guests, who(kMacB, "192.168.1.21"));
  TEST_ASSERT_EQUAL(kids, who(kMacA, "192.168.1.21"));
  ASSERT_SAME(Status::kOk, t->assign(0, key("192.168.1.21")));
  // The page shows and sends the MAC. The entry stays the one it was.
  ASSERT_SAME(Status::kOk, t->assign(guests, seenAt(kMacA, "192.168.1.21")));
  ASSERT_SAME(Status::kOk, t->assign(kids, key("02:00:00:00:00:0a")));
  TEST_ASSERT_EQUAL(1, t->devices());
  TEST_ASSERT_EQUAL(ipOf("192.168.1.20"), t->device(0).madeFor);
  // Removing the profile, or choosing "Everyone".
  size_t back = 0;
  ASSERT_SAME(Status::kOk, t->remove(kids, back));
  TEST_ASSERT_EQUAL(1, back);
  TEST_ASSERT_EQUAL(0, who(kMacA, "192.168.1.20"));
  TEST_ASSERT_EQUAL_STRING("Guests", t->at(0).name);
  t->assign(guests, key("02:00:00:00:00:0b"));
  t->assign(0, key("02:00:00:00:00:0b"));
  TEST_ASSERT_EQUAL(0, t->devices());
}

// Two devices behind a repeater, which shows its own MAC for both.
void test_a_shared_mac_goes_by_the_address_it_was_chosen_for() {
  const family::ProfileTablePtr t = family::makeProfileTable(HeapMemory::get());
  uint8_t kids, guests;
  t->put(profile("Kids"), kids);
  t->put(profile("Guests"), guests);
  t->assign(kids, seenAt(kMacA, "192.168.1.20"));
  // Not known yet: like one device that moves, and its address is noted.
  ASSERT_SAME(News::kMoved, t->learn(seenAt(kMacA, "192.168.1.21"), true));
  TEST_ASSERT_EQUAL(kids, t->profileOf(seenAt(kMacA, "192.168.1.21")));
  // Known: the limits are back at the address that the owner chose, and not at the other one.
  TEST_ASSERT_EQUAL(kids, t->profileOf(seenAt(kMacA, "192.168.1.20", true)));
  TEST_ASSERT_EQUAL(0, t->profileOf(seenAt(kMacA, "192.168.1.21", true)));
  TEST_ASSERT_FALSE(t->shared(kMacA));
  ASSERT_SAME(News::kMoved, t->learn(seenAt(kMacA, "192.168.1.21", true), true));
  TEST_ASSERT_TRUE(t->shared(kMacA));
  TEST_ASSERT_TRUE(t->onlyFor(kMacA, ipOf("192.168.1.20")));
  TEST_ASSERT_FALSE(t->onlyFor(kMacA, ipOf("192.168.1.21")));
  TEST_ASSERT_TRUE(t->onlyFor(kMacB, ipOf("192.168.1.21")));  // no entry
  TEST_ASSERT_EQUAL(0, t->profileOf(seenAt(kMacA, "192.168.1.21")));
  char text[clients::kMacText];
  family::formatDevice(t->device(0), text);
  TEST_ASSERT_EQUAL_STRING("192.168.1.20", text);
  // The second one gets a profile of its own; the page sends back the address of the first.
  ASSERT_SAME(Status::kOk, t->assign(guests, seenAt(kMacA, "192.168.1.21", true)));
  const clients::DeviceKey same = key("192.168.1.20");
  ASSERT_SAME(Status::kOk, t->setDevices(kids, &same, 1));
  TEST_ASSERT_EQUAL(2, t->devices());
  TEST_ASSERT_TRUE(t->shared(kMacA));
  TEST_ASSERT_EQUAL(kids, t->profileOf(seenAt(kMacA, "192.168.1.20", true)));
  TEST_ASSERT_EQUAL(guests, t->profileOf(seenAt(kMacA, "192.168.1.21", true)));
  // Another device at the address of the first one gets an entry of its own, not the first one's.
  ASSERT_SAME(Status::kOk, t->assign(guests, seenAt(kMacB, "192.168.1.20")));
  TEST_ASSERT_EQUAL(3, t->devices());
  TEST_ASSERT_EQUAL(kids, t->profileOf(seenAt(kMacA, "192.168.1.20", true)));
  TEST_ASSERT_EQUAL(guests, t->profileOf(seenAt(kMacB, "192.168.1.20")));
  TEST_ASSERT_TRUE(t->endSharing(kMacA));
  TEST_ASSERT_FALSE(t->shared(kMacA));
}

std::string text(const ProfileTable& t) {
  std::string out(ProfileTable::kMaxTextBytes, 0);
  out.resize(t.serialize(&out[0], out.size()));
  return out;
}

void test_the_file_round_trip() {
  const family::ProfileTablePtr t = family::makeProfileTable(HeapMemory::get());
  uint8_t id;
  Profile p = profile("Kids");
  p.safeSearch = true;
  p.youtube = YoutubeMode::kModerate;
  p.helpPause = true;
  p.services = bit(Service::kTiktok) | bit(Service::kAi);
  p.pausedUntil = family::kUntilEnded;
  p.addBedtime({0x3E, 21 * 60, 7 * 60});
  rule(p, true, "school.example.com");
  rule(p, false, "games.example.com");
  t->put(p, id);
  t->put(profile("p 9 Dana’s"), id);
  t->assign(1, key("02:00:00:00:00:0a"));
  t->assign(2, key("192.168.1.20"));
  t->assign(1, seenAt(kMacB, "192.168.1.30"));
  t->learn(seenAt(kMacB, "192.168.1.31", true), true);
  const std::string saved = text(*t);
  TEST_ASSERT_EQUAL_STRING(
      "profiles 1\n"
      "p 1 1 1 -1 Kids\n"
      "h 1\n"
      "s 1 tiktok\n"
      "s 1 ai\n"
      "b 1 62 1260 420\n"
      "+ 1 school.example.com\n"
      "- 1 games.example.com\n"
      "p 2 0 0 0 p 9 Dana’s\n"
      "d 1 02:00:00:00:00:0a - - -\n"
      "d 2 - 192.168.1.20 192.168.1.20 -\n"
      "d 1 02:00:00:00:00:0b 192.168.1.30 192.168.1.30 shared\n",
      saved.c_str());
  const family::ProfileTablePtr u = family::makeProfileTable(HeapMemory::get());
  TEST_ASSERT_TRUE(u->parse(saved.data(), saved.size()));
  TEST_ASSERT_TRUE(saved == text(*u));

  const std::string odd =
      "p 1 0 0 0 Kids\np 1 0 0 0 Twice\np 2 0 0 0 kids\np 3 0 0 0 Everyone\np 9 0 0 0 X\np 4 2 0 0 X\n"
      "p 5 0 0 -2 X\nx\n\n+ 1 nodots\n+ 7 a.com\ns 1 nothing\nb 1 0 1 2\nb 1 1 1440 2\nd 1 - - - -\nd 1 zz - "
      "- -\n"
      "d 1 - 10.0.0.1\nd 0 - 10.0.0.1 - -\nd 1 - 127.0.0.1 - -\nh 1 0\n- 1 last.com";
  const family::ProfileTablePtr v = family::makeProfileTable(HeapMemory::get());
  TEST_ASSERT_FALSE(v->parse(odd.data(), odd.size()));
  TEST_ASSERT_EQUAL_STRING("profiles 1\np 1 0 0 0 Kids\n- 1 last.com\n", text(*v).c_str());
}

void test_a_full_table_fits_its_file() {
  const family::ProfileTablePtr t = family::makeProfileTable(HeapMemory::get());
  const std::string label(41, 'x');
  uint8_t id;
  for (int i = 0; i < 8; i++) {
    std::string name;
    for (int c = 0; c < 32; c++)
      name += "\xF0\x9F\x98" + std::string(1, static_cast<char>(c ? 0x80 : 0x80 + i));
    Profile p = profile(name);
    p.services = family::kAllServices;
    p.helpPause = true;
    p.pausedUntil = 999999999999;
    for (int b = 0; b < 8; b++) p.addBedtime({0x7F, 1439, 1438});
    for (int r = 0; r < 64; r++)
      ASSERT_SAME(Status::kOk, rule(p, r % 2, std::to_string(100 + r) + label + ".x"));
    ASSERT_SAME(Status::kOk, t->put(p, id));
  }
  ASSERT_SAME(Status::kTooManyProfiles, t->put(profile("Ninth"), id));
  for (int i = 0; i < 96; i++) {
    const uint8_t mac[6] = {2, 0, 0, 0, 0, static_cast<uint8_t>(i)};
    ASSERT_SAME(Status::kOk, t->assign(1, seenAt(mac, "192.168.100." + std::to_string(100 + i), true)));
  }
  ASSERT_SAME(Status::kTooManyDevices, t->assign(1, key("10.0.0.1")));
  const family::ProfileTablePtr u = family::makeProfileTable(HeapMemory::get());
  const std::string saved = text(*t);
  TEST_ASSERT_TRUE(u->parse(saved.data(), saved.size()));
  TEST_ASSERT_EQUAL(8, u->size());
  TEST_ASSERT_EQUAL(96, u->devices());
  TEST_ASSERT_TRUE(saved == text(*u));
}

}  // namespace

void runProfileTests() {
  RUN_TEST(test_services_have_ids_and_names);
  RUN_TEST(test_youtube_leaves_the_rest_of_google_alone);
  RUN_TEST(test_the_target_of_an_answer);
  RUN_TEST(test_names_of_two_services_need_both);
  RUN_TEST(test_the_most_specific_entry_counts);
  RUN_TEST(test_minecraft_for_schools_and_prime_video);
  RUN_TEST(test_every_service_blocks_itself_only);
  RUN_TEST(test_side_doors_of_duckduckgo);
  RUN_TEST(test_safe_search_targets);
  RUN_TEST(test_safe_search_answers_with_an_alias);
  RUN_TEST(test_order_inside_a_profile);
  RUN_TEST(test_private_relay_is_off_for_every_profile);
  RUN_TEST(test_leaving_out_what_decided);
  RUN_TEST(test_limits_of_a_profile);
  RUN_TEST(test_devices_in_both_forms);
  RUN_TEST(test_a_shared_mac_goes_by_the_address_it_was_chosen_for);
  RUN_TEST(test_the_file_round_trip);
  RUN_TEST(test_a_full_table_fits_its_file);
}
