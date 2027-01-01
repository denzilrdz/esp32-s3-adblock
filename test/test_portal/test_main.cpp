// The Wi-Fi setup pages (lib/core/portal): what a phone on the open setup network can send,
// names from hostile routers, and what each page says.

#include <unity.h>

#include <cstring>
#include <string>
#include <vector>

#include "fakes/fake_clock.h"
#include "fakes/fake_random.h"
#include "fakes/mem_kv_store.h"
#include "portal/flow.h"
#include "portal/saved_wifi.h"

using portal::Flow;
using portal::SearchGate;
using util::JoinProblem;
using util::WifiSecurity;

namespace {

class Text final : public portal::Html {
 public:
  std::string out;

 protected:
  void write(const char* d, size_t n) override { out.append(d, n); }
};

class Store final : public portal::ICredentialStore {
 public:
  bool saveWifi(const char* ssid, const char* password) override {
    if (fail) return false;
    saves++;
    savedSsid = ssid;
    savedPassword = password;
    return true;
  }
  bool fail = false;
  int saves = 0;
  std::string savedSsid, savedPassword;
};

struct Board {
  MemKvStore kv;
  FakeRandom random;
  Store store;
  auth::PasswordStore passwords;
  Flow flow;

  explicit Board(const portal::Start& start = fresh(), const char* user = "admin",
                 const char* password = auth::kPlaceholderPassword)
      : passwords(kv, random, user, password), flow(start, passwords, random, store) {}

  static portal::Start fresh() {
    portal::Start s;
    s.accessPoint = "S3-AdBlock-4F21";
    s.hostname = "s3adblock";
    return s;
  }
  static portal::Start failed(JoinProblem problem, const char* ssid = "Home", bool hasPassword = true) {
    portal::Start s = fresh();
    s.savedSsid = ssid;
    s.savedHasPassword = hasPassword;
    s.problem = problem;
    return s;
  }
  std::string page() const {
    Text t;
    flow.render(t);
    portal::HtmlCounter counter;
    flow.render(counter);
    TEST_ASSERT_EQUAL(t.out.size(), counter.size());  // the Content-Length
    return t.out;
  }
  // The page without its style sheet, which has words of its own.
  std::string body() const {
    const std::string p = page();
    return p.substr(p.find("</style>"));
  }
  std::string token() const {
    const std::string p = page();
    const size_t at = p.find("name=k value=");
    return at == std::string::npos ? "" : p.substr(at + 13, 32);
  }
  void add(const char* ssid, int rssi, WifiSecurity security = WifiSecurity::kPsk) {
    util::ScanEntry e;
    strncpy(e.ssid, ssid, util::kMaxSsidLength);
    e.rssi = rssi;
    e.security = security;
    around.push_back(e);
    flow.setNetworks(around.data(), around.size());
  }
  std::vector<util::ScanEntry> around;  // what the scan found
};

std::string hexOf(const std::string& s) {
  Text t;
  t.hex(s);
  return t.out;
}

std::string escaped(std::string_view s) {
  Text t;
  t.text(s);
  return t.out;
}

bool has(const std::string& page, const char* words) {
  return page.find(words) != std::string::npos;
}

int count(const std::string& page, const char* words) {
  int n = 0;
  for (size_t at = page.find(words); at != std::string::npos; at = page.find(words, at + 1)) n++;
  return n;
}

#define ASSERT_HAS(page, words) TEST_ASSERT_TRUE_MESSAGE(has(page, words), words)
#define ASSERT_NOT(page, words) TEST_ASSERT_FALSE_MESSAGE(has(page, words), words)

}  // namespace

void setUp() {}
void tearDown() {}

// ---- escaping

static void test_text_escapes_markup_and_keeps_letters() {
  TEST_ASSERT_EQUAL_STRING("&lt;script&gt;alert(1)&lt;/script&gt;",
                           escaped("<script>alert(1)</script>").c_str());
  TEST_ASSERT_EQUAL_STRING("&#34; onclick=&#39;x&#39; &amp;", escaped("\" onclick='x' &").c_str());
  TEST_ASSERT_EQUAL_STRING("Café 📶 家", escaped("Café 📶 家").c_str());
  TEST_ASSERT_EQUAL_STRING("", escaped("").c_str());
}

static void test_text_replaces_what_is_not_text() {
#define BAD "\xEF\xBF\xBD"
  TEST_ASSERT_EQUAL_STRING("a" BAD "b", escaped("a\xFF"
                                                "b")
                                            .c_str());
  TEST_ASSERT_EQUAL_STRING(BAD BAD, escaped("\xC0\xBC").c_str());                  // overlong '<'
  TEST_ASSERT_EQUAL_STRING(BAD BAD BAD, escaped("\xE0\x80\xBC").c_str());          // overlong
  TEST_ASSERT_EQUAL_STRING(BAD BAD BAD, escaped("\xED\xA0\x80").c_str());          // surrogate
  TEST_ASSERT_EQUAL_STRING(BAD BAD BAD BAD, escaped("\xF4\x90\x80\x80").c_str());  // > U+10FFFF
  TEST_ASSERT_EQUAL_STRING(BAD "&lt;", escaped("\xE2<").c_str());                  // cut off, then markup
  TEST_ASSERT_EQUAL_STRING(BAD, escaped("\xF0").c_str());                          // cut off at the end
  TEST_ASSERT_EQUAL_STRING(BAD BAD BAD, escaped(std::string_view("\0\n\x7F", 3)).c_str());
  TEST_ASSERT_EQUAL_STRING("a" BAD "b", escaped("a\xE2\x80\xAE"
                                                "b")
                                            .c_str());         // right-to-left override
  TEST_ASSERT_EQUAL_STRING(BAD, escaped("\xC2\x85").c_str());  // C1 control
}

static void test_every_pair_of_bytes_stays_harmless() {
  for (int a = 0; a < 256; a++) {
    for (int b = 0; b < 256; b++) {
      const char in[2] = {static_cast<char>(a), static_cast<char>(b)};
      const std::string out = escaped({in, 2});
      TEST_ASSERT_TRUE(out.find_first_of("<>\"'") == std::string::npos);
      TEST_ASSERT_TRUE(out.size() <= 10);
    }
  }
}

static void test_hex_carries_every_byte_back() {
  std::string all;
  for (int i = 1; i < 33; i++) all += static_cast<char>(i * 7 + 24);
  char back[util::kMaxSsidLength + 1];
  TEST_ASSERT_TRUE(portal::parseHex(hexOf(all), back, sizeof(back)));
  TEST_ASSERT_EQUAL_STRING(all.c_str(), back);
  for (const char* bad : {"", "4", "4g", "00", "4100", "4A", "<>", " 41"})
    TEST_ASSERT_FALSE_MESSAGE(portal::parseHex(bad, back, sizeof(back)), bad);
  TEST_ASSERT_FALSE(portal::parseHex(hexOf(std::string(33, 'a')), back, sizeof(back)));
}

static void test_pieces_arrive_in_order_and_stop_when_the_client_is_gone() {
  std::string got;
  char buffer[7];
  const auto keep = [&got](const char* d, size_t n) {
    got.append(d, n);
    return true;
  };
  portal::HtmlPieces<decltype(keep)> all(buffer, sizeof(buffer), keep);
  all.raw("0123456789").raw("").raw("abcdefghijk");
  TEST_ASSERT_TRUE(all.finish());
  TEST_ASSERT_EQUAL_STRING("0123456789abcdefghijk", got.c_str());

  int sends = 0;
  const auto gone = [&sends](const char*, size_t) { return ++sends < 2; };
  portal::HtmlPieces<decltype(gone)> cut(buffer, sizeof(buffer), gone);
  for (int i = 0; i < 100; i++) cut.raw("0123456789");
  TEST_ASSERT_FALSE(cut.finish());
  TEST_ASSERT_EQUAL(2, sends);
}

// ---- pages

static void test_network_list() {
  Board b;
  b.add("Weak", -90);
  b.add("Home", -40);
  b.add("Guest", -60, WifiSecurity::kOpen);
  b.add("Home", -80);
  b.add("", -30);  // hidden
  TEST_ASSERT_EQUAL(200, b.flow.home());
  const std::string p = b.body();
  ASSERT_HAS(p, "Choose your <span class=nb>Wi-Fi</span>");
  ASSERT_HAS(p, "Step 1 of 2");
  TEST_ASSERT_EQUAL(3, count(p, "name=x"));
  TEST_ASSERT_TRUE(p.find(">Home<") < p.find(">Guest<") && p.find(">Guest<") < p.find(">Weak<"));
  TEST_ASSERT_EQUAL(1, count(p, "No password"));
  TEST_ASSERT_EQUAL(2, count(p, "needs a password"));
  ASSERT_HAS(p, "signal 4 of 4");
  ASSERT_HAS(p, "signal 1 of 4");
  ASSERT_HAS(p, "<form method=post action=/scan>");
}

static void test_no_networks() {
  Board b;
  b.flow.home();
  const std::string p = b.body();
  ASSERT_HAS(p, "No <span class=nb>Wi-Fi</span> found");
  TEST_ASSERT_EQUAL(1, count(p, "action=/scan"));
  ASSERT_HAS(p, "Other network");
}

static void test_a_configured_board_has_one_step() {
  Board b(Board::fresh(), "admin", "a-strong-default");  // password from secrets.h
  b.add("Home", -40);
  b.flow.home();
  ASSERT_NOT(b.body(), "Step 1");
  b.flow.join(hexOf("Home"));
  ASSERT_HAS(b.body(), "Save and join");
  TEST_ASSERT_EQUAL(200, b.flow.saveWifi(hexOf("Home"), "", "12345678"));
  TEST_ASSERT_TRUE(b.flow.finished());
  ASSERT_HAS(b.body(), "log in with the blocker’s password");
}

static void test_the_whole_way() {
  Board b;
  b.add("Home", -40);
  TEST_ASSERT_EQUAL(200, b.flow.join(hexOf("Home")));
  std::string p = b.body();
  ASSERT_HAS(p, "value=\"Home\" readonly");
  ASSERT_HAS(p, "required minlength=8");
  TEST_ASSERT_EQUAL(200, b.flow.saveWifi(hexOf("Home"), "", "wifi-secret"));
  p = b.body();
  ASSERT_HAS(p, "Step 2 of 2");
  ASSERT_NOT(p, "wifi-secret");
  TEST_ASSERT_EQUAL(0, b.store.saves);  // closing the page here saves nothing
  TEST_ASSERT_FALSE(b.passwords.hasStoredPassword());
  TEST_ASSERT_EQUAL(200, b.flow.choosePassword(b.token(), "blocker-password", "blocker-password"));
  TEST_ASSERT_TRUE(b.flow.finished());
  TEST_ASSERT_EQUAL_STRING("Home", b.store.savedSsid.c_str());
  TEST_ASSERT_EQUAL_STRING("wifi-secret", b.store.savedPassword.c_str());
  TEST_ASSERT_TRUE(b.passwords.verify("admin", "blocker-password"));
  p = b.body();
  ASSERT_HAS(p, "Saved. Now joining Home");
  ASSERT_HAS(p, "http://s3adblock.local");
  ASSERT_HAS(p, "log in with your new password");
  ASSERT_HAS(p, "S3-AdBlock-4F21");
  ASSERT_NOT(p, "wifi-secret");
  ASSERT_NOT(p, "blocker-password");
}

static void test_own_user_name_is_shown() {
  Board b(Board::fresh(), "b<oss");
  b.flow.saveWifi("", "Home", "12345678");
  ASSERT_HAS(b.body(), "value=\"b&lt;oss\"");
  b.flow.choosePassword(b.token(), "blocker-password", "blocker-password");
  ASSERT_HAS(b.body(), "log in as <b>b&lt;oss</b> with");
}

static void test_wifi_form_checks() {
  Board b;
  b.add("Home", -40);
  b.add("Guest", -50, WifiSecurity::kOpen);
  const struct {
    std::string id, name, password;
    const char* words;
  } refused[] = {
      {hexOf("Home"), "", "", "This network needs its password. Nothing was saved."},
      {hexOf("Home"), "", "short", "Wi-Fi passwords have at least 8 characters. Nothing was saved."},
      {hexOf("Home"), "", std::string(64, 'z'), "8 to 63 characters"},
      {hexOf("Home"), "", std::string("12345678\0x", 10), "8 to 63 characters"},
      {"", "", "12345678", "Enter the name of the network."},
      {"", std::string(33, 'n'), "12345678", "too long"},
      {"", std::string("Ho\0me", 5), "12345678", "too long"},
      {"", "Home", "", "This network needs its password."},  // typed, but listed as protected
      {"zz", "", "12345678", "Enter the name of the network."},
  };
  for (const auto& r : refused) {
    TEST_ASSERT_EQUAL_MESSAGE(400, b.flow.saveWifi(r.id, r.name, r.password), r.words);
    const std::string p = b.body();
    ASSERT_HAS(p, r.words);
    ASSERT_HAS(p, "<div class=nt role=alert>");
    ASSERT_HAS(p, "action=/wifisave");
    TEST_ASSERT_TRUE(b.token().empty());
  }
  TEST_ASSERT_EQUAL(0, b.store.saves);
  // A long typed name is cut between letters: 31 x 'n' and a two-byte letter.
  b.flow.saveWifi("", std::string(31, 'n') + "éé", "12345678");
  ASSERT_HAS(b.body(), ("value=\"" + std::string(31, 'n') + "\"").c_str());
}

// An open network with the name of the home network is all an attacker needs to be near.
static void test_a_password_is_never_dropped_because_of_the_scan() {
  const struct {
    std::string id, name;
  } ways[] = {{"", "Home"}, {hexOf("Home"), ""}};  // typed; picked before the list changed
  for (const auto& w : ways) {
    Board b;
    b.add("Home", -30, WifiSecurity::kOpen);
    TEST_ASSERT_EQUAL(400, b.flow.saveWifi(w.id, w.name, "short"));  // checked as always
    ASSERT_HAS(b.body(), "name=p type=password");                    // and can be corrected
    TEST_ASSERT_EQUAL(200, b.flow.saveWifi(w.id, w.name, "wifi-secret"));
    TEST_ASSERT_EQUAL(400, b.flow.choosePassword(b.token(), "wifi-secret", "wifi-secret"));
    b.flow.choosePassword(b.token(), "blocker-password", "blocker-password");
    TEST_ASSERT_EQUAL_STRING("Home", b.store.savedSsid.c_str());
    TEST_ASSERT_EQUAL_STRING("wifi-secret", b.store.savedPassword.c_str());
  }
}

static void test_the_scan_only_makes_a_typed_name_stricter() {
  Board b;
  b.add("Home", -30, WifiSecurity::kOther);  // a WEP twin takes any password
  TEST_ASSERT_EQUAL(400, b.flow.saveWifi("", "Home", ""));
  TEST_ASSERT_EQUAL(400, b.flow.saveWifi("", "Home", "short"));
  TEST_ASSERT_EQUAL(200, b.flow.saveWifi(hexOf("Home"), "", "short"));  // picked: the router decides
}

static void test_a_protected_name_stays_protected() {
  Board b;
  b.add("Home", -80);
  for (int i = 0; i < 20; i++) b.add(("Near " + std::to_string(i)).c_str(), -50);
  b.add("Home", -30, WifiSecurity::kOpen);  // the real one is too weak for the list by itself
  b.flow.home();
  ASSERT_NOT(b.body(), "No password");
  b.flow.join(hexOf("Home"));
  ASSERT_HAS(b.body(), "required minlength=8");
  TEST_ASSERT_EQUAL(400, b.flow.saveWifi(hexOf("Home"), "", "", true));
  TEST_ASSERT_EQUAL(400, b.flow.saveWifi("", "Home", "", true));
}

static void test_a_saved_password_keeps_the_name_protected() {
  Board b(Board::failed(JoinProblem::kNotFound), "admin", "a-strong-default");
  b.add("Home", -30, WifiSecurity::kOpen);
  b.flow.home();
  ASSERT_NOT(b.body(), "It shows up now");
  ASSERT_HAS(b.body(), "The blocker won’t join that one.");
  b.flow.join(hexOf("Home"));
  ASSERT_HAS(b.body(), "required minlength=8");
  ASSERT_NOT(b.body(), "This network has no password");
  TEST_ASSERT_EQUAL(400, b.flow.saveWifi(hexOf("Home"), "", "", true));
  TEST_ASSERT_EQUAL(400, b.flow.saveWifi("", "Home", "", true));
  TEST_ASSERT_EQUAL(0, b.store.saves);
}

static void test_a_really_open_network_has_a_way_out() {
  const char* const wayOut =
      "Is your network really without a password? Hold BOOT for 10 seconds, let go, and set it up again. "
      "That also removes the blocker’s password.";
  for (JoinProblem problem : {JoinProblem::kNotFound, JoinProblem::kUnclear, JoinProblem::kSecurity}) {
    Board b(Board::failed(problem), "admin", "a-strong-default");
    b.flow.home();
    ASSERT_NOT(b.body(), "BOOT");
    b.add("Home", -30, WifiSecurity::kOpen);
    b.flow.home();
    ASSERT_HAS(b.body(), "The blocker won’t join that one.");
    ASSERT_HAS(b.body(), wayOut);
    TEST_ASSERT_EQUAL(400, b.flow.saveWifi(hexOf("Home"), "", ""));  // where the user got stuck
    ASSERT_HAS(b.body(), wayOut);
  }
  // Details compiled into the firmware come back after the reset.
  portal::Start start = Board::failed(JoinProblem::kUnclear);
  start.savedInFirmware = true;
  Board b(start, "admin", "a-strong-default");
  b.add("Home", -30, WifiSecurity::kOpen);
  b.flow.home();
  ASSERT_NOT(b.body(), "BOOT");
  ASSERT_HAS(b.body(), "src/secrets.h");
}

static void test_an_open_twin_in_the_list_points_to_the_other_way() {
  Board b;
  b.add("Home", -30, WifiSecurity::kOpen);
  const char* const words = "Does yours have a password? Go back and use Other network.";
  b.flow.join(hexOf("Home"));
  ASSERT_HAS(b.body(), words);
  b.flow.saveWifi("", "Hidden", "");
  ASSERT_NOT(b.body(), words);  // that is where it came from
}

static void test_networks_that_cannot_work_say_so() {
  Board b;
  b.add("Old", -40, WifiSecurity::kOldPsk);
  b.add("Office", -50, WifiSecurity::kOther);
  b.add("Home", -60);
  b.flow.home();
  TEST_ASSERT_EQUAL(2, count(b.body(), "<small>May not work</small>"));
  TEST_ASSERT_EQUAL(3, count(b.body(), "needs a password"));
  for (const char* n : {"Old", "Office"}) {
    b.flow.join(hexOf(n));
    ASSERT_HAS(b.body(), "This may not work: the blocker needs a network with a WPA2 or WPA3 password.");
  }
  // As strict as any other personal network.
  TEST_ASSERT_EQUAL(400, b.flow.saveWifi(hexOf("Old"), "", ""));
  TEST_ASSERT_EQUAL(400, b.flow.saveWifi(hexOf("Old"), "", "short"));
  TEST_ASSERT_EQUAL(400, b.flow.saveWifi("", "Old", "short"));
  TEST_ASSERT_EQUAL(200, b.flow.saveWifi("", "Old", "12345678"));
}

static void test_security_that_does_not_fit() {
  Board b(Board::failed(JoinProblem::kSecurity), "admin", "a-strong-default");
  b.add("Home", -40, WifiSecurity::kOldPsk);
  b.flow.home();
  std::string p = b.body();
  ASSERT_HAS(p, "Found Home, but its security is too old or doesn’t fit, or the router is still starting.");
  ASSERT_HAS(p, "WPA2 or WPA3");
  ASSERT_NOT(p, "Enter the password");  // not the password's fault
  TEST_ASSERT_EQUAL(1, count(p, "action=/retry"));

  // Saved as open, and it has a password now.
  Board open(Board::failed(JoinProblem::kSecurity, "Home", false), "admin", "a-strong-default");
  open.add("Home", -40);
  open.flow.home();
  p = open.body();
  ASSERT_HAS(p, "It may have a password now.");
  ASSERT_HAS(p, ">Enter the password</button>");
  open.flow.join(hexOf("Home"));
  ASSERT_HAS(open.body(), "required minlength=8");
}

static void test_no_password_is_said_before_joining() {
  Board b(Board::fresh(), "admin", "a-strong-default");
  b.add("Guest", -50, WifiSecurity::kOpen);
  b.flow.join(hexOf("Guest"));
  std::string p = b.body();
  ASSERT_HAS(p, "This network has no password. Anyone nearby can join it.");
  ASSERT_HAS(p, "name=o value=1");
  TEST_ASSERT_EQUAL(200, b.flow.saveWifi(hexOf("Guest"), "", "", true));
  TEST_ASSERT_TRUE(b.flow.finished());
  TEST_ASSERT_EQUAL_STRING("", b.store.savedPassword.c_str());

  // A form that didn't say it: a typed name, or a page from before the list changed.
  b.flow.home();
  b.store.saves = 0;
  for (const std::string& id : {std::string(), hexOf("Guest")}) {
    TEST_ASSERT_EQUAL(200, b.flow.saveWifi(id, "Guest", ""));
    TEST_ASSERT_FALSE(b.flow.finished());
    ASSERT_HAS(b.body(), "This network has no password.");
  }
  b.flow.saveWifi("", "Hidden", "");
  p = b.body();
  ASSERT_HAS(p, "You entered no password.");  // not "has none": the blocker can't know
  ASSERT_HAS(p, ("value=" + hexOf("Hidden")).c_str());
  TEST_ASSERT_EQUAL(0, b.store.saves);
  b.flow.saveWifi(hexOf("Hidden"), "", "", true);
  TEST_ASSERT_TRUE(b.flow.finished());
  TEST_ASSERT_EQUAL_STRING("Hidden", b.store.savedSsid.c_str());
}

static void test_blocker_password_checks() {
  Board b;
  b.flow.saveWifi("", "Home", "wifi-password");
  const std::string token = b.token();
  TEST_ASSERT_EQUAL(32, token.size());
  const struct {
    std::string first, second;
    const char* words;
  } refused[] = {
      {"blocker-password", "blocker-passwort", "aren’t the same"},
      {"short", "short", "at least 10 characters"},
      {"wifi-password", "wifi-password", "That is your Wi-Fi password"},
      {std::string(65, 'x'), std::string(65, 'x'), "too long"},
      {std::string("blocker\0password", 16), std::string("blocker\0password", 16), "too long"},
      {auth::kPlaceholderPassword, auth::kPlaceholderPassword, "can’t be used"},
  };
  for (const auto& r : refused) {
    TEST_ASSERT_EQUAL_MESSAGE(400, b.flow.choosePassword(token, r.first, r.second), r.words);
    ASSERT_HAS(b.body(), r.words);
    TEST_ASSERT_EQUAL_STRING(token.c_str(), b.token().c_str());  // the same phone can go on
  }
  TEST_ASSERT_EQUAL(0, b.store.saves);
  TEST_ASSERT_FALSE(b.passwords.hasStoredPassword());
  TEST_ASSERT_EQUAL(200, b.flow.choosePassword(token, "blocker-password", "blocker-password"));
  TEST_ASSERT_EQUAL(1, b.store.saves);
}

static void test_only_the_phone_with_the_token_sets_the_password() {
  Board b;
  for (const char* token : {"", "0", "00000000000000000000000000000000"}) {
    b.flow.choosePassword(token, "blocker-password", "blocker-password");
    ASSERT_HAS(b.body(), "Setup started over. Choose your Wi-Fi again.");
  }
  b.flow.saveWifi("", "Home", "12345678");
  const std::string old = b.token();
  b.flow.saveWifi("", "Home", "12345678");  // a second phone, or a second try
  b.flow.choosePassword(old, "blocker-password", "blocker-password");
  TEST_ASSERT_FALSE(b.flow.finished());
  TEST_ASSERT_FALSE(b.passwords.hasStoredPassword());
  TEST_ASSERT_EQUAL(0, b.store.saves);
}

static void test_storage_that_fails_is_not_called_saved() {
  Board b;
  b.store.fail = true;
  b.flow.saveWifi("", "Home", "12345678");
  TEST_ASSERT_EQUAL(500, b.flow.choosePassword(b.token(), "blocker-password", "blocker-password"));
  TEST_ASSERT_FALSE(b.flow.finished());
  ASSERT_HAS(b.body(), "couldn’t save this");
}

// ---- After a reset with the BOOT button: a press ends the setup (ARCHITECTURE.md §8.4)

namespace {

struct ResetBoard : Board {
  explicit ResetBoard(const char* password = auth::kPlaceholderPassword)
      : Board(afterReset(), "admin", password) {
    flow.tick(kStart);
  }
  static constexpr uint32_t kStart = 0xFFFFF000;  // wraps while it waits
  static portal::Start afterReset() {
    portal::Start s = fresh();
    s.needsPress = true;
    return s;
  }
  // Up to the page that asks for the press. Returns the phone's token.
  std::string submit(const char* wifi = "Home", const char* password = "blocker-password") {
    flow.saveWifi("", wifi, "12345678");
    const std::string t = token();
    flow.choosePassword(t, password, password);
    return t;
  }
  std::string waitPage(const std::string& token) {
    flow.wait(token);
    return body();
  }
  void press() { flow.pressed(now); }
  void tick(uint32_t afterMs) { flow.tick(now = kStart + afterMs); }
  uint32_t now = kStart;
  void assertNothingSaved() {
    TEST_ASSERT_EQUAL(0, store.saves);
    TEST_ASSERT_FALSE(passwords.hasStoredPassword());
    TEST_ASSERT_FALSE(flow.finished());
  }
};
constexpr uint32_t kWaitMs = Flow::kPressWaitMs, kPauseMs = Flow::kPressPauseMs;

}  // namespace

static void test_after_a_reset_a_press_ends_the_setup() {
  ResetBoard b;
  b.flow.home();
  ASSERT_HAS(b.body(), "Step 1 of 3");
  b.flow.saveWifi("", "Ho<me", "12345678");
  ASSERT_HAS(b.body(), "Step 2 of 3");
  ASSERT_HAS(b.body(), "Continue</button>");
  const std::string token = b.token();
  TEST_ASSERT_EQUAL(200, b.flow.choosePassword(token, "blocker-password", "blocker-password"));
  const std::string page = b.body();
  ASSERT_HAS(page, "Step 3 of 3");
  ASSERT_HAS(page,
             "Press the <b>BOOT</b> button on the blocker once to finish. It will join <b>Ho&lt;me</b>.");
  ASSERT_HAS(page, "120 seconds");
  ASSERT_HAS(page, "Seconds not counting down? Don’t press.");
  ASSERT_HAS(page, ("<meta http-equiv=refresh content=\"3;url=/wait?k=" + token + "\">").c_str());
  b.assertNothingSaved();
  b.tick(60000);
  ASSERT_HAS(b.waitPage(token), "60 seconds");
  b.assertNothingSaved();
  b.press();
  TEST_ASSERT_EQUAL_STRING("Ho<me", b.store.savedSsid.c_str());
  TEST_ASSERT_TRUE(b.passwords.verify("admin", "blocker-password"));
  TEST_ASSERT_FALSE(b.flow.finished());  // the phone hasn't seen it yet
  ASSERT_HAS(b.waitPage(token), "Saved. Now joining Ho&lt;me");
  TEST_ASSERT_TRUE(b.flow.finished());
}

static void test_a_press_from_before_the_wait_means_nothing() {
  ResetBoard b;
  b.tick(500);
  b.submit("Stranger", "strange-password");
  b.flow.pressed(b.kStart + 499);  // the finger was down before the page asked for it
  b.assertNothingSaved();
  b.flow.pressed(b.kStart + 500);
  TEST_ASSERT_EQUAL(1, b.store.saves);
}

static void test_a_first_start_needs_no_press() {
  Board b;
  b.flow.saveWifi("", "Home", "12345678");
  ASSERT_HAS(b.body(), "Step 2 of 2");
  b.flow.choosePassword(b.token(), "blocker-password", "blocker-password");
  TEST_ASSERT_TRUE(b.flow.finished());
}

static void test_without_a_press_nothing_is_saved() {
  ResetBoard b;
  const std::string token = b.submit();
  b.tick(kWaitMs - 1);
  TEST_ASSERT_TRUE(b.flow.waiting());
  b.tick(kWaitMs);
  TEST_ASSERT_FALSE(b.flow.waiting());
  b.press();
  b.assertNothingSaved();
  const std::string page = b.waitPage(token);
  ASSERT_HAS(page, "Nothing was saved");
  ASSERT_NOT(page, "http-equiv=refresh");
  // The page of the first phone may still say "press" for a moment: no new wait right away.
  b.submit("Stranger", "strange-password");
  TEST_ASSERT_FALSE(b.flow.waiting());
  b.press();
  b.assertNothingSaved();
  b.tick(kWaitMs + kPauseMs);
  b.submit();
  b.press();
  TEST_ASSERT_EQUAL(1, b.store.saves);
}

static void test_a_second_setup_switches_the_button_off() {
  for (int how = 0; how < 3; how++) {
    ResetBoard b;
    const std::string stranger = b.submit("Stranger", "strange-password");
    b.flow.home();  // looking is allowed: phones do it by themselves
    ASSERT_HAS(b.body(), "Someone is already finishing the setup");
    ASSERT_HAS(b.body(), "don’t press");
    ASSERT_NOT(b.body(), "Stranger");
    b.flow.join("");
    ASSERT_HAS(b.body(), "Someone is already finishing the setup");
    if (how == 0)
      TEST_ASSERT_EQUAL(409, b.flow.saveWifi("", "Home", "12345678"));
    else if (how == 1)  // with the token, which anyone can read from the air
      TEST_ASSERT_EQUAL(409, b.flow.choosePassword(stranger, "blocker-password", "blocker-password"));
    else
      TEST_ASSERT_EQUAL(409, b.flow.choosePassword("", "strange-password", "strange-password"));
    ASSERT_HAS(b.body(), "Someone is already finishing the setup");
    ASSERT_HAS(b.waitPage(stranger), "The button is switched off");
    ASSERT_HAS(b.body(), "Don’t press <span");
    b.press();
    b.assertNothingSaved();
    b.tick(kWaitMs);
    b.tick(kWaitMs + kPauseMs);
    b.submit();
    b.press();
    TEST_ASSERT_EQUAL_STRING("Home", b.store.savedSsid.c_str());
    TEST_ASSERT_TRUE(b.passwords.verify("admin", "blocker-password"));
  }
}

// A phone that goes back and sends step 1 again. The answer is the same as for a stranger, who
// could try Wi-Fi passwords here.
static void test_step_one_again_keeps_the_button_on() {
  for (const char* password : {auth::kPlaceholderPassword, "a-strong-default"}) {
    ResetBoard b(password);
    const auto start = [&b]() {
      b.flow.saveWifi("", "Home", "12345678");
      if (!b.token().empty()) b.flow.choosePassword(b.token(), "blocker-password", "blocker-password");
      TEST_ASSERT_TRUE(b.flow.waiting());
    };
    start();
    TEST_ASSERT_EQUAL(409, b.flow.saveWifi("", "Home", "12345678"));
    const std::string right = b.page();
    TEST_ASSERT_EQUAL(409, b.flow.saveWifi(hexOf("Home"), "", "12345678"));
    TEST_ASSERT_TRUE(right == b.page());
    ASSERT_HAS(right, "Someone is already finishing the setup");
    b.press();
    TEST_ASSERT_EQUAL(1, b.store.saves);
    for (const char* guess : {"12345679", "1234567", "123456789", ""}) {
      ResetBoard c(password);
      c.flow.saveWifi("", "Home", "12345678");
      if (!c.token().empty()) c.flow.choosePassword(c.token(), "blocker-password", "blocker-password");
      TEST_ASSERT_EQUAL(409, c.flow.saveWifi("", "Home", guess));
      TEST_ASSERT_TRUE(right == c.page());
      c.press();
      TEST_ASSERT_EQUAL(0, c.store.saves);
    }
  }
}

static void test_searching_and_retrying_while_a_setup_waits() {
  portal::Start s = Board::failed(JoinProblem::kNotFound);
  s.needsPress = true;
  Board b(s, "admin", "a-strong-default");  // or "Try again" is not offered at all
  b.flow.tick(1000);
  b.flow.home();
  ASSERT_HAS(b.body(), "action=/retry");
  b.flow.saveWifi("", "Home", "12345678");
  TEST_ASSERT_TRUE(b.flow.waiting());
  b.flow.tryAgain();
  ASSERT_HAS(b.body(), "Someone is already finishing the setup");
  TEST_ASSERT_FALSE(b.flow.finished());  // it would restart the board
  b.flow.searchAgain(1000);
  ASSERT_HAS(b.body(), "Someone is already finishing the setup");
  TEST_ASSERT_TRUE(b.flow.pollSearch(1000) == SearchGate::Step::kNone);  // the network stays up
  b.flow.pressed(1000);
  TEST_ASSERT_EQUAL(1, b.store.saves);
}

static void test_the_token_of_a_setup_that_ended_is_worth_nothing() {
  ResetBoard b;
  const std::string token = b.submit();
  b.tick(kWaitMs);
  b.tick(kWaitMs + kPauseMs);
  b.flow.choosePassword(token, "blocker-password", "blocker-password");
  TEST_ASSERT_FALSE(b.flow.waiting());
  ASSERT_HAS(b.body(), "Setup started over");
}

static void test_the_next_setup_waits_ten_seconds_after_one_that_expired() {
  ResetBoard b;
  b.submit();
  b.tick(kWaitMs);
  TEST_ASSERT_FALSE(b.flow.waiting());
  for (const uint32_t after : {0u, kPauseMs - 1}) {
    b.tick(kWaitMs + after);
    b.submit("Stranger", "strange-password");
    TEST_ASSERT_FALSE(b.flow.waiting());
    ASSERT_HAS(b.body(), "Wait 10 seconds without pressing it, then send this again.");
  }
  b.tick(kWaitMs + kPauseMs);
  b.submit();
  TEST_ASSERT_TRUE(b.flow.waiting());
}

// Somebody presses because of a page that no longer shows what is going on.
static void test_a_press_that_does_not_count_delays_the_next_setup() {
  ResetBoard b;
  b.press();
  b.tick(kPauseMs - 1);
  b.submit("Stranger", "strange-password");
  TEST_ASSERT_FALSE(b.flow.waiting());
  ASSERT_HAS(b.body(), "Wait 10 seconds");
  b.press();
  b.tick(2 * kPauseMs - 2);
  b.submit("Stranger", "strange-password");
  TEST_ASSERT_FALSE(b.flow.waiting());
  b.tick(2 * kPauseMs - 1);
  b.submit();
  TEST_ASSERT_TRUE(b.flow.waiting());
  b.tick(3 * kPauseMs);
  b.press();
  TEST_ASSERT_EQUAL(1, b.store.saves);
}

static void test_sending_the_same_form_twice_is_one_setup() {
  ResetBoard b;
  const std::string token = b.submit();
  TEST_ASSERT_EQUAL(200, b.flow.choosePassword(token, "blocker-password", "blocker-password"));
  ASSERT_HAS(b.body(), "Step 3 of 3");
  b.press();
  TEST_ASSERT_EQUAL(1, b.store.saves);
  TEST_ASSERT_EQUAL(200, b.flow.choosePassword(token, "blocker-password", "blocker-password"));
  TEST_ASSERT_TRUE(b.flow.finished());
}

static void test_the_restart_does_not_need_the_phone() {
  ResetBoard b;
  b.submit();
  b.press();
  b.flow.home();  // some other phone
  ASSERT_HAS(b.body(), "Someone is already finishing the setup");
  TEST_ASSERT_FALSE(b.flow.finished());
  b.tick(Flow::kSavedShownMs - 1);
  TEST_ASSERT_FALSE(b.flow.finished());
  b.tick(Flow::kSavedShownMs);
  TEST_ASSERT_TRUE(b.flow.finished());
}

static void test_press_with_a_password_from_the_firmware() {
  ResetBoard b("a-strong-default");
  b.flow.home();
  ASSERT_HAS(b.body(), "Step 1 of 2");
  b.flow.saveWifi("", "Home", "12345678");
  ASSERT_HAS(b.body(), "Step 2 of 2");
  b.assertNothingSaved();
  const std::string page = b.page();
  const std::string token = page.substr(page.find("/wait?k=") + 8, 32);
  b.flow.saveWifi("", "Home", "12345678");  // sent twice
  b.press();
  TEST_ASSERT_EQUAL(1, b.store.saves);
  ASSERT_HAS(b.waitPage(token), "Saved. Now joining Home");
}

static void test_a_press_that_cannot_be_saved_says_so() {
  ResetBoard b;
  const std::string token = b.submit();
  b.store.fail = true;
  b.press();
  TEST_ASSERT_FALSE(b.flow.waiting());
  ASSERT_HAS(b.waitPage(token), "Setup isn’t finished");  // half of it may be on flash
  ASSERT_NOT(b.body(), "Nothing was saved");
  TEST_ASSERT_FALSE(b.flow.finished());
  b.store.fail = false;
  b.tick(kPauseMs);
  b.submit();
  b.press();
  TEST_ASSERT_EQUAL(1, b.store.saves);
}

static void test_bad_passwords_are_refused_before_the_press() {
  ResetBoard b;
  b.flow.saveWifi("", "Home", "12345678");
  TEST_ASSERT_EQUAL(400,
                    b.flow.choosePassword(b.token(), auth::kPlaceholderPassword, auth::kPlaceholderPassword));
  TEST_ASSERT_FALSE(b.flow.waiting());
  for (const char* token : {"", "0", "00000000000000000000000000000000"}) {
    b.flow.wait(token);
    ASSERT_NOT(b.body(), "BOOT");
  }
}

static void test_failed_pages_claim_only_what_is_known() {
  const struct {
    JoinProblem problem;
    const char* words;
    int retry;
  } cases[] = {
      {JoinProblem::kPassword, "Probably the wrong password for Home.", 0},
      {JoinProblem::kNotFound, "Couldn’t find Home.</b> It may be a 5 GHz network.", 1},
      {JoinProblem::kNoAddress, "Joined Home, but the router gave no address.", 1},
      {JoinProblem::kUnclear, "Couldn’t join Home.</b> The cause isn’t clear.", 1},
  };
  for (const auto& c : cases) {
    Board b(Board::failed(c.problem), "admin", "a-strong-default");
    b.add("Other", -50);
    b.flow.home();
    const std::string p = b.body();
    ASSERT_HAS(p, "That didn’t work");
    ASSERT_HAS(p, c.words);
    ASSERT_HAS(p, "again by itself every 3 minutes");
    TEST_ASSERT_EQUAL(c.retry, count(p, "action=/retry"));
    TEST_ASSERT_EQUAL(
        1, count(p, "probably") + count(p, "Probably") + count(p, "Couldn’t") + count(p, "gave no address"));
  }
}

static void test_failed_page_details() {
  Board b(Board::failed(JoinProblem::kNotFound), "admin", "a-strong-default");
  b.add("Home", -50);
  b.flow.home();
  ASSERT_HAS(b.body(), "It shows up now, so try again.");  // not "5 GHz"
  ASSERT_NOT(b.body(), "pick another network");            // there is no other one
  b.add("Cafe", -60);
  ASSERT_HAS(b.body(), "pick another network");
  TEST_ASSERT_EQUAL(1, count(b.body(), "class=nw name=x"));

  TEST_ASSERT_EQUAL(200, b.flow.tryAgain());
  TEST_ASSERT_TRUE(b.flow.finished());
  TEST_ASSERT_EQUAL(0, b.store.saves);  // the saved details stay as they are
  ASSERT_HAS(b.body(), "Saved. Now joining Home");

  // No password for the blocker yet: only the way through the forms.
  Board fresh(Board::failed(JoinProblem::kNotFound));
  fresh.flow.home();
  ASSERT_NOT(fresh.body(), "action=/retry");
  ASSERT_HAS(fresh.body(), "Enter the password again");
  fresh.flow.tryAgain();
  TEST_ASSERT_FALSE(fresh.flow.finished());

  // Nothing saved: nothing to retry.
  Board empty(Board::fresh(), "admin", "a-strong-default");
  empty.flow.tryAgain();
  TEST_ASSERT_FALSE(empty.flow.finished());

  Board open(Board::failed(JoinProblem::kUnclear, "Guest", false), "admin", "a-strong-default");
  open.flow.home();
  ASSERT_NOT(open.body(), "password first");
  ASSERT_NOT(open.body(), "Enter the password");
}

static void test_hostile_names_on_every_page() {
  // Every page must have exactly the tags it has with a plain name.
  const std::string names[] = {"Plain",
                               "<script>alert(1)</script>",
                               "\"><img src=x onerror=a>",
                               "' onclick='a' x='",
                               std::string(32, '"'),
                               std::string(32, '\xFF'),
                               "  ",
                               "\x01\x02\n\r\t",
                               "\xE2\x80\xAE"
                               "emoH",
                               "👩‍👩‍👧 Wi-Fi"};
  std::string plainTags;
  for (const std::string& n : names) {
    Board b(Board::failed(JoinProblem::kUnclear, n.c_str()), "admin", "a-strong-default");
    b.add(n.c_str(), -40);
    b.add("Other", -50);
    std::string tags;
    const auto check = [&b, &tags]() {
      const std::string p = b.body();
      ASSERT_NOT(p, "\xFF");
      ASSERT_NOT(p, "\xE2\x80\xAE");
      for (size_t i = 0; i < p.size(); i++)
        if (p[i] == '<' || p[i] == '>' || p[i] == '"' || p[i] == '\'') tags += p[i];
      tags += '\n';
    };
    b.flow.home();
    check();
    TEST_ASSERT_EQUAL(200, b.flow.join(hexOf(n)));
    check();
    b.flow.saveWifi(hexOf(n), "", "x");
    check();
    b.flow.saveWifi("", n, "x");
    check();
    TEST_ASSERT_EQUAL(200, b.flow.saveWifi(hexOf(n), "", "12345678"));
    check();
    TEST_ASSERT_EQUAL_STRING(n.c_str(), b.store.savedSsid.c_str());  // byte for byte
    if (plainTags.empty()) plainTags = tags;
    TEST_ASSERT_EQUAL_STRING(plainTags.c_str(), tags.c_str());
  }
  Board blank;
  blank.add("   ", -40);
  blank.flow.home();
  ASSERT_HAS(blank.body(), "(name without letters)");
}

static void test_pages_are_small_and_self_contained() {
  Board b(Board::failed(JoinProblem::kUnclear), "admin", "a-strong-default");
  for (int i = 0; i < 20; i++) b.add(("Neighbour " + std::to_string(i)).c_str(), -50 - i);
  TEST_ASSERT_EQUAL(Flow::kMaxNetworks, b.flow.networkCount());
  b.flow.home();
  const std::string longest = b.page();
  TEST_ASSERT_LESS_OR_EQUAL(11 * 1024 + 512, longest.size());
  // The worst names there can be, on the longest page.
  const std::string quotes(32, '"');
  Board worst(Board::failed(JoinProblem::kUnclear, quotes.c_str()), "admin", "a-strong-default");
  for (int i = 0; i < 20; i++) worst.add((std::string(31, '"') + static_cast<char>('a' + i)).c_str(), -50);
  worst.flow.home();
  TEST_ASSERT_LESS_OR_EQUAL(16 * 1024, worst.page().size());
  Board typical;
  for (int i = 0; i < 6; i++) typical.add(("Neighbour " + std::to_string(i)).c_str(), -50 - i);
  typical.flow.home();
  TEST_ASSERT_LESS_OR_EQUAL(10 * 1024, typical.page().size());
  typical.flow.join("");
  TEST_ASSERT_LESS_OR_EQUAL(10 * 1024, typical.page().size());
  typical.flow.saveWifi("", "Home", "12345678");
  TEST_ASSERT_LESS_OR_EQUAL(10 * 1024, typical.page().size());
  for (const std::string& p : {longest, typical.page()}) {
    for (const char* outside : {"src=", "https:", "<link", "@import", "url(", "data-go"})
      ASSERT_NOT(p, outside);
    TEST_ASSERT_EQUAL(0, p.find("<!doctype html>"));
  }
}

// ---- saved details

static portal::SavedWifi load(const MemKvStore& kv, const char* ssid = nullptr, const char* pass = nullptr) {
  return portal::loadWifi(kv, ssid, pass);
}

static void test_saved_wifi_round_trip() {
  MemKvStore kv;
  TEST_ASSERT_FALSE(load(kv).any());
  portal::WifiStore store(kv);
  const std::string longName(util::kMaxSsidLength, '\xFF'), longKey(util::kMaxPassphraseLength, 'a');
  TEST_ASSERT_TRUE(store.saveWifi(longName.c_str(), longKey.c_str()));
  portal::SavedWifi w = load(kv, "Built-in", "built-in-key");
  TEST_ASSERT_EQUAL_STRING(longName.c_str(), w.ssid);  // before the built-in one
  TEST_ASSERT_EQUAL_STRING(longKey.c_str(), w.password);
  TEST_ASSERT_FALSE(w.joined);
  TEST_ASSERT_FALSE(w.inFirmware);
  TEST_ASSERT_TRUE(portal::markJoined(kv));
  TEST_ASSERT_TRUE(load(kv).joined);
  TEST_ASSERT_TRUE(store.saveWifi("Guest", ""));
  w = load(kv);
  TEST_ASSERT_EQUAL_STRING("Guest", w.ssid);
  TEST_ASSERT_EQUAL_STRING("", w.password);
  TEST_ASSERT_FALSE(w.joined);  // new details have never worked
}

static void test_a_lost_password_is_not_an_open_network() {
  MemKvStore kv;
  kv.setString("ssid", "Home");
  kv.setBool("joined", true);
  TEST_ASSERT_FALSE(load(kv).any());
  kv.setString("pass", std::string(util::kMaxPassphraseLength + 1, 'a').c_str());  // unreadable
  TEST_ASSERT_FALSE(load(kv).any());
  // The built-in details take over, but they are not the ones that joined.
  const portal::SavedWifi w = load(kv, "Built-in", "built-in-key");
  TEST_ASSERT_EQUAL_STRING("Built-in", w.ssid);
  TEST_ASSERT_FALSE(w.joined);
}

static void test_wifi_from_the_firmware() {
  MemKvStore kv;
  TEST_ASSERT_FALSE(load(kv, "", "").any());
  TEST_ASSERT_FALSE(load(kv, "YOUR_WIFI_SSID", "YOUR_WIFI_PASSWORD").any());
  portal::SavedWifi w = load(kv, "Built-in", "built-in-key");
  TEST_ASSERT_TRUE(w.any());
  TEST_ASSERT_TRUE(w.inFirmware);
  TEST_ASSERT_FALSE(w.joined);
  TEST_ASSERT_EQUAL_STRING("built-in-key", w.password);
  // Once joined, it is waited for after a power cut, not set up again.
  portal::markJoined(kv);
  TEST_ASSERT_TRUE(load(kv, "Built-in", "built-in-key").joined);
  // Too long for the driver: not shortened, and above all not without its password.
  TEST_ASSERT_FALSE(load(kv, std::string(33, 'n').c_str(), "12345678").any());
  TEST_ASSERT_FALSE(load(kv, "Built-in", std::string(65, 'a').c_str()).any());
}

static void test_a_cut_while_saving_never_mixes_details() {
  const struct {
    const char *ssid, *password;
  } details[] = {{"Old", "old-password"}, {"New", "new-password"}, {"Open", ""}};
  for (const auto& before : details) {
    for (const auto& after : details) {
      for (size_t cut = 0;; cut++) {
        MemKvStore kv;
        portal::WifiStore store(kv);
        TEST_ASSERT_TRUE(store.saveWifi(before.ssid, before.password));
        portal::markJoined(kv);
        kv.failAfter = kv.writes + cut;
        const bool saved = store.saveWifi(after.ssid, after.password);
        const portal::SavedWifi w = load(kv);
        const bool old = !strcmp(w.ssid, before.ssid) && !strcmp(w.password, before.password);
        const bool complete = !strcmp(w.ssid, after.ssid) && !strcmp(w.password, after.password);
        TEST_ASSERT_TRUE(!w.any() || old || complete);
        if (cut > 0 && w.any()) TEST_ASSERT_FALSE(w.joined);  // setup opens again
        TEST_ASSERT_TRUE(!saved || complete);
        if (saved) break;
        TEST_ASSERT_LESS_THAN(10, cut);
      }
    }
  }
}

static void test_one_failed_write_never_mixes_details() {
  for (size_t bad = 0; bad < 4; bad++) {
    MemKvStore kv;
    portal::WifiStore store(kv);
    TEST_ASSERT_TRUE(store.saveWifi("Old", "old-password"));
    kv.failOnce = kv.writes + bad;
    TEST_ASSERT_FALSE(store.saveWifi("Open", ""));  // the page says so, and it can be sent again
    const portal::SavedWifi w = load(kv);
    TEST_ASSERT_TRUE(!w.any() || (!strcmp(w.ssid, "Old") && !strcmp(w.password, "old-password")));
    TEST_ASSERT_TRUE(store.saveWifi("Open", ""));
  }
}

static void test_forgetting_wifi_leaves_nothing() {
  for (size_t cut = 0; cut < 5; cut++) {
    MemKvStore kv;
    portal::WifiStore(kv).saveWifi("Home", "wifi-password");
    portal::markJoined(kv);
    kv.hideFailedErase = true;
    kv.failAfter = kv.writes + cut;
    TEST_ASSERT_EQUAL(cut > 1, portal::forgetWifi(kv));  // the name goes before the password
    kv.restart();
    TEST_ASSERT_EQUAL(cut <= 1, load(kv).any());
    if (cut == 4) TEST_ASSERT_EQUAL(0, kv.size());
  }
  MemKvStore empty;
  TEST_ASSERT_TRUE(portal::forgetWifi(empty));
}

static void test_the_pages_start_from_the_saved_details() {
  MemKvStore kv;
  TEST_ASSERT_EQUAL_STRING("", portal::startFrom(load(kv), JoinProblem::kNone).savedSsid);
  portal::WifiStore(kv).saveWifi("Home", "wifi-password");
  portal::SavedWifi w = load(kv);
  portal::Start s = portal::startFrom(w, JoinProblem::kPassword);
  TEST_ASSERT_EQUAL_STRING("Home", s.savedSsid);
  TEST_ASSERT_TRUE(s.savedHasPassword);
  TEST_ASSERT_FALSE(s.savedInFirmware);
  TEST_ASSERT_TRUE(s.problem == JoinProblem::kPassword);
  portal::WifiStore(kv).saveWifi("Guest", "");
  w = load(kv);
  TEST_ASSERT_FALSE(portal::startFrom(w, JoinProblem::kNone).savedHasPassword);
  w = load(MemKvStore(), "Built-in", "built-in-key");
  TEST_ASSERT_TRUE(portal::startFrom(w, JoinProblem::kNone).savedInFirmware);
}

// ---- who may send a form

static void test_forms_from_other_sites_are_refused() {
  const struct {
    const char *origin, *host;
    bool ok;
  } cases[] = {
      {"", "192.168.4.1", true},      // older phones send none
      {"null", "192.168.4.1", true},  // some captive browsers
      {"http://192.168.4.1", "192.168.4.1", true},
      {"http://captive.apple.com", "captive.apple.com", true},  // every name is the board here
      {"http://Captive.Apple.com", "captive.apple.com", true},
      {"http://evil.example", "192.168.4.1", false},
      {"http://192.168.4.1.evil.example", "192.168.4.1", false},
      {"http://192.168.4.1", "192.168.4.1.evil.example", false},
      {"http://192.168.4.1:8080", "192.168.4.1", false},
      {"https://192.168.4.1", "192.168.4.1", false},
      {"192.168.4.1", "192.168.4.1", false},
      {"http://", "", false},
      {"http://evil.example", "", false},
  };
  for (const auto& c : cases)
    TEST_ASSERT_EQUAL_MESSAGE(c.ok, portal::formAllowed(c.origin, c.host), c.origin);
}

static void test_names_with_nothing_to_see() {
  for (const char* n : {" ", "\xC2\xA0", "\xE2\x80\x8B\xE2\x80\x8D", "\xEF\xBB\xBF",
                        "\xE3\x80\x80 \xE2\x81\xA0", "\xE3\x85\xA4", "\xC2\xAD", "\xEF\xB8\x8F"}) {
    Board b;
    b.add(n, -40);
    b.flow.home();
    ASSERT_HAS(b.body(), "(name without letters)");
  }
  for (const char* n : {"\xE2\x80\x8B"
                        "a",
                        "\xFF", "\x01", "\xE2\x80\xAE"}) {
    Board b;
    b.add(n, -40);
    b.flow.home();
    ASSERT_NOT(b.body(), "(name without letters)");
  }
}

// ---- searching again

static void test_search_again_is_bounded_and_paused() {
  SearchGate g;
  TEST_ASSERT_FALSE(g.busy());
  TEST_ASSERT_TRUE(g.request(100));
  TEST_ASSERT_TRUE(g.busy());
  TEST_ASSERT_TRUE(g.poll(100 + SearchGate::kStartDelayMs - 1) == SearchGate::Step::kNone);  // answer first
  TEST_ASSERT_TRUE(g.request(200));  // doesn't push the start back
  const uint32_t started = 100 + SearchGate::kStartDelayMs;
  TEST_ASSERT_TRUE(g.poll(started) == SearchGate::Step::kStart);
  TEST_ASSERT_TRUE(g.poll(started + 1) == SearchGate::Step::kNone);  // once
  TEST_ASSERT_TRUE(g.request(started + 2));                          // no second search
  TEST_ASSERT_TRUE(g.poll(started + SearchGate::kLimitMs - 1) == SearchGate::Step::kNone);
  TEST_ASSERT_TRUE(g.poll(started + SearchGate::kLimitMs) == SearchGate::Step::kGiveUp);
  const uint32_t ended = UINT32_MAX - 100;  // millis() may wrap in the pause
  g.finished(ended);
  TEST_ASSERT_FALSE(g.busy());
  TEST_ASSERT_FALSE(g.request(ended + SearchGate::kPauseMs - 1));
  TEST_ASSERT_TRUE(g.poll(ended + 5000) == SearchGate::Step::kNone);
  TEST_ASSERT_TRUE(g.request(ended + SearchGate::kPauseMs));
}

static void test_search_pages() {
  Board b;
  b.add("Old", -50);
  b.flow.searchAgain(1000);
  ASSERT_HAS(b.body(), "Searching again");
  ASSERT_HAS(b.body(), "may disappear");
  ASSERT_HAS(b.body(), "S3-AdBlock-4F21");
  TEST_ASSERT_TRUE(b.flow.pollSearch(2000) == SearchGate::Step::kStart);
  b.flow.home();  // a phone that asks while the search runs
  ASSERT_HAS(b.body(), "Searching again");
  b.flow.searchFinished(false, 10000);
  b.flow.home();
  ASSERT_HAS(b.body(), "The search didn’t work. This is the list from before.");
  ASSERT_HAS(b.body(), ">Old<");
  b.flow.searchAgain(11000);
  ASSERT_HAS(b.body(), "searched a moment ago");
  TEST_ASSERT_TRUE(b.flow.pollSearch(13000) == SearchGate::Step::kNone);

  b.flow.searchAgain(10000 + SearchGate::kPauseMs);
  b.flow.pollSearch(12000 + SearchGate::kPauseMs);
  b.around.clear();
  b.add("New", -50);
  b.flow.searchFinished(true, 14000 + SearchGate::kPauseMs);
  b.flow.home();
  ASSERT_HAS(b.body(), ">New<");
  ASSERT_NOT(b.body(), ">Old<");
  ASSERT_NOT(b.body(), "didn’t work");
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_text_escapes_markup_and_keeps_letters);
  RUN_TEST(test_text_replaces_what_is_not_text);
  RUN_TEST(test_every_pair_of_bytes_stays_harmless);
  RUN_TEST(test_hex_carries_every_byte_back);
  RUN_TEST(test_pieces_arrive_in_order_and_stop_when_the_client_is_gone);
  RUN_TEST(test_network_list);
  RUN_TEST(test_no_networks);
  RUN_TEST(test_a_configured_board_has_one_step);
  RUN_TEST(test_the_whole_way);
  RUN_TEST(test_own_user_name_is_shown);
  RUN_TEST(test_wifi_form_checks);
  RUN_TEST(test_a_password_is_never_dropped_because_of_the_scan);
  RUN_TEST(test_the_scan_only_makes_a_typed_name_stricter);
  RUN_TEST(test_a_protected_name_stays_protected);
  RUN_TEST(test_a_saved_password_keeps_the_name_protected);
  RUN_TEST(test_no_password_is_said_before_joining);
  RUN_TEST(test_blocker_password_checks);
  RUN_TEST(test_only_the_phone_with_the_token_sets_the_password);
  RUN_TEST(test_storage_that_fails_is_not_called_saved);
  RUN_TEST(test_after_a_reset_a_press_ends_the_setup);
  RUN_TEST(test_a_press_from_before_the_wait_means_nothing);
  RUN_TEST(test_a_first_start_needs_no_press);
  RUN_TEST(test_without_a_press_nothing_is_saved);
  RUN_TEST(test_a_second_setup_switches_the_button_off);
  RUN_TEST(test_step_one_again_keeps_the_button_on);
  RUN_TEST(test_searching_and_retrying_while_a_setup_waits);
  RUN_TEST(test_the_token_of_a_setup_that_ended_is_worth_nothing);
  RUN_TEST(test_the_next_setup_waits_ten_seconds_after_one_that_expired);
  RUN_TEST(test_a_press_that_does_not_count_delays_the_next_setup);
  RUN_TEST(test_sending_the_same_form_twice_is_one_setup);
  RUN_TEST(test_the_restart_does_not_need_the_phone);
  RUN_TEST(test_press_with_a_password_from_the_firmware);
  RUN_TEST(test_a_press_that_cannot_be_saved_says_so);
  RUN_TEST(test_bad_passwords_are_refused_before_the_press);
  RUN_TEST(test_failed_pages_claim_only_what_is_known);
  RUN_TEST(test_failed_page_details);
  RUN_TEST(test_hostile_names_on_every_page);
  RUN_TEST(test_pages_are_small_and_self_contained);
  RUN_TEST(test_a_really_open_network_has_a_way_out);
  RUN_TEST(test_an_open_twin_in_the_list_points_to_the_other_way);
  RUN_TEST(test_networks_that_cannot_work_say_so);
  RUN_TEST(test_security_that_does_not_fit);
  RUN_TEST(test_saved_wifi_round_trip);
  RUN_TEST(test_a_lost_password_is_not_an_open_network);
  RUN_TEST(test_wifi_from_the_firmware);
  RUN_TEST(test_a_cut_while_saving_never_mixes_details);
  RUN_TEST(test_one_failed_write_never_mixes_details);
  RUN_TEST(test_forgetting_wifi_leaves_nothing);
  RUN_TEST(test_the_pages_start_from_the_saved_details);
  RUN_TEST(test_forms_from_other_sites_are_refused);
  RUN_TEST(test_names_with_nothing_to_see);
  RUN_TEST(test_search_again_is_bounded_and_paused);
  RUN_TEST(test_search_pages);
  return UNITY_END();
}
