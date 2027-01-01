// libFuzzer target: what devices say about themselves. The first byte picks a DHCP request, an mDNS
// answer (its id and sender are made to fit) or the file with what was found. Anyone at home can send
// the first two. No packet may take much more work than others (clients::kMaxDiscoverySteps).

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

#include "clients/found_devices.h"

namespace {

// A name that would not come through its own check again must never be shown or saved.
void check(const clients::Hint& h) {
  char again[clients::kMaxNameBytes + 1];
  size_t n = 0;
  if (h.nameLen != strlen(h.name) || (h.nameLen != 0) != (h.nameRank != 0)) abort();
  if (!clients::parseSavedDeviceName(h.name, h.nameLen, again, n) || n != h.nameLen ||
      memcmp(again, h.name, n) != 0)
    abort();
  if ((h.type == clients::DeviceType::kNone) != (h.typeFrom == clients::TypeFrom::kNothing)) abort();
}

std::string text(const clients::FoundDevices& t) {
  std::string s(clients::FoundDevices::kMaxText, 0);
  s.resize(t.serialize(&s[0], s.size()));
  return s;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size < 2) return 0;
  const uint8_t pick = *data++;
  size--;
  static const auto table = std::make_unique<clients::FoundDevices>();
  static const auto back = std::make_unique<clients::FoundDevices>();
  if (pick == 0xFF) {
    table->parse(reinterpret_cast<const char*>(data), size);
  } else {
    clients::Hint h;
    bool ok;
    clients::discoverySteps = 0;
    if (pick >= clients::mdnsServiceCount()) {
      ok = clients::parseDhcpRequest(data, size, h);
    } else {
      const uint16_t id = static_cast<uint16_t>(data[0] << 8 | data[1 % size]);
      ok = clients::parseMdnsReply(data, size, pick, id, 0x0901A8C0, h);  // 192.168.1.9
      h.mac[0] = 2;
    }
    if (clients::discoverySteps > clients::kMaxDiscoverySteps) abort();
    if (!ok) return 0;
    check(h);
    table->clear();
    table->learn(h, true);
  }
  const std::string saved = text(*table);
  back->parse(saved.data(), saved.size());
  if (back->count() != table->count() || text(*back) != saved) abort();
  return 0;
}
