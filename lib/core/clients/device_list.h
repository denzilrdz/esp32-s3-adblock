#pragma once
// What the owner said about devices: bans, and names with types. Each is tied to the hardware
// address (MAC) as soon as it is known, else to the IPv4 address, and keeps the address it was
// made for. Two files:
//
//   /devices.txt  "aa:bb:cc:dd:ee:ff 192.168.1.23 192.168.1.20 - phone Dana's phone": MAC, last known
//                 address, address it was made for, "shared", type ("-" for each: none or unknown),
//                 and the name up to the end of the line. A name has no line break, so nothing in
//                 it can be mistaken for a field.
//   /banned.txt   first one address per line, the whole format of v0.10.0: where each banned
//                 device was last. Then "#aa:bb:cc:dd:ee:ff 192.168.1.23 192.168.1.20 -" per known
//                 MAC, with the first four fields above. v0.10.0 reads the first 576 bytes and
//                 skips the '#' lines: after a rollback it bans by the last known address, as it
//                 always did. An address that has no '#' line is a ban by address.
//
// Shared: several devices answer behind one MAC (a repeater, a second router). Such an entry goes
// by the address it was made for only, whatever MAC is there, as in v0.10.0.
//
// Nothing here is deleted because of what devices do: only the owner removes entries.
//
// Not thread-safe: the owner (DeviceStore) locks.

#include <cstddef>
#include <cstdint>
#include <memory>

#include "clients/device_text.h"
#include "util/block.h"

namespace clients {

// A device as it is seen.
struct DeviceKey {
  uint32_t ip = 0;  // network byte order; 0 = unknown
  uint8_t mac[6] = {0};
  bool hasMac = false;
  bool shared = false;

  bool sameMac(const DeviceKey& o) const;
};

// What a ban or a name is tied to.
struct DeviceTie {
  uint8_t mac[6] = {0};
  bool hasMac = false;
  bool shared = false;
  uint32_t madeFor = 0;  // 0 = not known yet: the first one seen
  uint32_t lastIp = 0;   // 0 = unknown, or another device has it

  bool byAddress() const { return shared || !hasMac; }
  uint32_t address() const { return byAddress() ? madeFor : lastIp; }
  DeviceKey key() const;
  bool sameMac(const uint8_t* m) const;
  bool sameDevice(const DeviceTie& o) const;
  bool sees(const DeviceKey& k) const;  // is `k`, seen on the network, this one?
};

struct BanEntry : DeviceTie {
  bool plain = false;  // reading only: from a line or list with addresses alone
};

struct NameEntry : DeviceTie {
  DeviceType type = DeviceType::kNone;
  uint8_t nameLen = 0;
  char name[kMaxNameBytes + 1] = {0};
};

class DeviceList {
 public:
  static constexpr size_t kMaxBans = 32, kMaxNamed = 96;

  size_t bans() const { return banCount_; }
  size_t named() const { return nameCount_; }
  const BanEntry& ban(size_t i) const { return bans_[i]; }
  const NameEntry& name(size_t i) const { return names_[i]; }

  // The entry for a device, -1 = none. With a MAC: by that, else one that goes by address. Without
  // (not known yet) also the one that was at this address last.
  int matchBan(const DeviceKey& k) const;
  int matchName(const DeviceKey& k) const;
  bool banned(const DeviceKey& k) const { return matchBan(k) >= 0; }
  bool shared(const uint8_t* mac) const;  // an entry says so
  // Every ban of `mac` was made for `ip`; without bans: every name.
  bool onlyFor(const uint8_t* mac, uint32_t ip) const;

  // The owner's edits. An entry whose device was only last seen at `k.ip` is not touched, except by
  // unban() if there is no other. False: the list is full, nothing changed.
  bool addBan(const DeviceKey& k);
  void unban(const DeviceKey& k);
  bool setName(const DeviceKey& k, const char* name, size_t len, DeviceType type);  // none of both: removes

  int nameToChange(const DeviceKey& k) const;  // the one setName() would change, -1 = a new one

  // Reading a file or an import: entries as they were, in any order, then finishBans(). False:
  // too many. Addresses that no device has (0.x, 127.x) are left out: `*skipped`.
  bool readBan(const DeviceTie& t, bool plain, bool* skipped = nullptr);
  bool finishBans();                  // plain addresses that belong to another entry go
  bool readName(const NameEntry& e);  // a second one for the same device is left out
  void takeBans(const DeviceList& from);
  void takeNames(const DeviceList& from);

  // What was found out. Says what needs saving.
  struct Changed {
    bool bans = false, names = false;
    bool any() const { return bans || names; }
  };
  // A device with a known MAC is at `seen.ip` (0 = no address now). An entry by that address gets
  // its MAC, unless that has one already; another device's entry has it no more. `settled`: at
  // its address for long enough to note it as the last one. `tieBans` false: a ban without a MAC stays
  // at its address.
  Changed learn(const DeviceKey& seen, bool settled, bool tieBans = true);
  Changed endSharing(const uint8_t* mac);

  static constexpr size_t kBanLine = 1 + 17 + 1 + 15 + 1 + 15 + 1 + 6 + 1;
  static constexpr size_t kMaxBansText = kMaxBans * (16 + kBanLine);
  static constexpr size_t kMaxNamesText = kMaxNamed * (kBanLine + 7 + 1 + kMaxNameBytes + 1);
  // Malformed, duplicate and excess lines are skipped. False: some were malformed or too many, so
  // an entry may be missing. Later formats only append fields to the lines of parseTie(): older
  // firmware ignores them after "#", while any other line counts as malformed there.
  bool parseBans(const char* text, size_t len);
  bool parseNames(const char* text, size_t len);
  size_t serializeBans(char* out, size_t cap) const;  // whole lines; returns the length
  size_t serializeNames(char* out, size_t cap) const;
  // A ban by address at an address that a ban by MAC has too: the plain address isn't enough.
  bool needsOwnLine(const BanEntry& b) const;

 private:
  BanEntry bans_[2 * kMaxBans];  // twice only while reading
  NameEntry names_[kMaxNamed];
  size_t banCount_ = 0, nameCount_ = 0;
};

// Can a device have this address? Not 0.x.y.z nor the board itself (127.x).
bool deviceAddress(uint32_t ip);

// A list in `memory` (~17 KB); null if there is no room.
using DeviceListPtr = std::shared_ptr<DeviceList>;
DeviceListPtr makeDeviceList(util::Memory memory);

}  // namespace clients
