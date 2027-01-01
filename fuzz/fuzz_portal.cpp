// libFuzzer target: the Wi-Fi setup pages. The first byte picks the form, the second what
// the board knows; the rest is the fields and a network name, split at line ends. Anyone near
// the open setup network can send the fields, and any router can send the name.

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>

#include "fakes/fake_random.h"
#include "fakes/mem_kv_store.h"
#include "portal/flow.h"

namespace {

class Page final : public portal::Html {
 public:
  std::string out;

 protected:
  void write(const char* data, size_t len) override { out.append(data, len); }
};

class Store final : public portal::ICredentialStore {
 public:
  std::string saved;  // the password
  bool saveWifi(const char* ssid, const char* password) override {
    const size_t n = strlen(ssid);
    saved = password;
    if (n == 0 || n > util::kMaxSsidLength || strlen(password) > util::kMaxPassphraseLength) abort();
    return true;
  }
};

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size < 2) return 0;
  const uint8_t form = data[0], state = data[1];
  std::string_view rest(reinterpret_cast<const char*>(data + 2), size - 2);
  std::string_view fields[4];
  for (std::string_view& f : fields) {
    const size_t end = rest.find('\n');
    f = rest.substr(0, end);
    rest = end == std::string_view::npos ? std::string_view("") : rest.substr(end + 1);
  }

  Page text;
  text.text(fields[3]);
  char shown[util::kMaxSsidLength + 1];
  for (const char* c = util::printableName(std::string(fields[3]).c_str(), shown); *c; c++)
    if (static_cast<uint8_t>(*c) < 0x20) abort();
  (void)portal::formAllowed(fields[0], fields[1]);
  if (text.out.find_first_of("<>\"'") != std::string::npos) abort();

  util::ScanEntry near;
  memcpy(near.ssid, fields[3].data(), fields[3].size() < 32 ? fields[3].size() : 32);
  near.security = static_cast<util::WifiSecurity>(state / 6 % 5);
  portal::Start start;
  start.savedSsid = near.ssid;
  start.savedHasPassword = (form & 0x80) != 0;
  start.needsPress = (form & 0x10) != 0;
  start.problem = static_cast<util::JoinProblem>(state % 6);

  MemKvStore kv;
  FakeRandom random;
  Store store;
  auth::PasswordStore passwords(kv, random, "admin", (form & 0x20) ? "a-strong-default" : "");
  portal::Flow flow(start, passwords, random, store);
  flow.setNetworks(&near, 1);
  switch (form & 7) {
    case 0: flow.join(fields[0]); break;
    case 1:
      flow.saveWifi(fields[0], fields[1], fields[2], (form & 0x40) != 0);
      // Whatever the scan shows, a password that was sent is the one that is saved.
      flow.pressed(0);
      if (flow.finished() && fields[2] != store.saved) abort();
      break;
    case 2: {  // the second step, with the token its page carries
      Page form;
      flow.saveWifi("", "Home", fields[0]);
      flow.render(form);
      const size_t at = form.out.find("name=k value=");
      const std::string token = at == std::string::npos ? "" : form.out.substr(at + 13, 32);
      flow.choosePassword(token, fields[1], fields[2]);
      if (start.needsPress && (flow.finished() || passwords.hasStoredPassword())) abort();
      flow.choosePassword(fields[3], fields[1], fields[2]);
      flow.pressed(0);
      flow.wait(token);
      break;
    }
    case 3: flow.searchAgain(0); break;
    default: flow.home();
  }
  Page page;
  flow.render(page);
  if (page.out.size() > 16 * 1024 || page.out.find('\0') != std::string::npos) abort();
  return 0;
}
