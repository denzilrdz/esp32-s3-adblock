#pragma once
// What the owner said about devices: names, types and bans, each tied to the hardware address
// (MAC) as soon as it is known, else to the IPv4 address. Two files:
//
//   /devices.txt  "aa:bb:cc:dd:ee:ff 192.168.1.23 - phone Dana's phone": MAC or "-", last known
//                 address or "-", "shared" or "-", type or "-", and the name up to the end of the
//                 line. A name has no line break, so nothing in it can be mistaken for a field.
//   /banned.txt   first one address per line, the whole format of v0.10.0: the last known one
//                 of each banned device. Then "#aa:bb:cc:dd:ee:ff 192.168.1.23" per known MAC,
//                 with " shared" if it is. v0.10.0 reads the first 576 bytes and skips the '#'
//                 lines: after a rollback it bans by the last known address, as it always did.
//
// Shared: several devices answer behind one MAC (a repeater, a second router). Such an entry is
// for its address only, on that MAC.
//
// Not thread-safe: the owner (DeviceStore) locks.

#include <cstddef>
#include <cstdint>
#include <memory>

#include "clients/device_text.h"
#include "util/block.h"

namespace clients {

struct DeviceKey {
  uint32_t ip = 0;  // network byte order; in a list the last known one; 0 = unknown
  uint8_t mac[6] = {0};
  bool hasMac = false;
  bool shared = false;

  bool sameMac(const DeviceKey& o) const;
};

struct DeviceRecord {
  DeviceKey key;
  bool banned = false;
  DeviceType type = DeviceType::kNone;
  uint8_t nameLen = 0;
  char name[kMaxNameBytes + 1] = {0};

  bool named() const { return nameLen > 0 || type != DeviceType::kNone; }
};

class DeviceList {
 public:
  static constexpr size_t kMaxBans = 32, kMaxNamed = 96;
  static constexpr size_t kMax = kMaxBans + kMaxNamed;

  size_t size() const { return count_; }
  const DeviceRecord& at(size_t i) const { return records_[i]; }
  size_t bans() const;
  size_t named() const;

  // The entry for a device, -1 = none. With a MAC: by that, else an entry that is still by
  // address. Without (not known yet): by address, also the last known one of a MAC.
  int match(const DeviceKey& k) const;
  bool banned(const DeviceKey& k) const {
    const int i = match(k);
    return i >= 0 && records_[i].banned;
  }
  bool shared(const uint8_t* mac) const;  // an entry says so

  // Edits. False: the list is full, nothing changed.
  bool ban(const DeviceKey& k);
  void unban(const DeviceKey& k);
  // ban() for a key with a MAC, from a file that lists the last address as well: takes over that
  // entry instead of adding one.
  bool tieBan(const DeviceKey& k);
  bool name(const DeviceKey& k, const char* name, size_t len, DeviceType type);  // none of both: removes
  // For a file or an import: the bans or the names of `from` instead of the own ones.
  void takeBans(const DeviceList& from);
  void takeNames(const DeviceList& from);

  // A device with a known MAC was seen at `seen.ip` (0 = no address now). Entries by that address
  // move to its MAC, or into the entry it has; another device's entry loses it. `settled`: the
  // address is its own for sure, it becomes the last known one. Says what needs saving.
  struct Changed {
    bool bans = false, names = false;
    bool any() const { return bans || names; }
  };
  Changed learn(const DeviceKey& seen, bool settled);

  static constexpr size_t kMaxBansText = kMaxBans * (16 + 18 + 1 + 15 + 7 + 1);
  static constexpr size_t kMaxNamesText = kMaxNamed * (17 + 1 + 15 + 1 + 6 + 1 + 7 + 1 + kMaxNameBytes + 1);
  // Malformed, duplicate and excess lines are skipped.
  void parseBans(const char* text, size_t len);
  void parseNames(const char* text, size_t len);
  size_t serializeBans(char* out, size_t cap) const;  // whole lines; returns the length
  size_t serializeNames(char* out, size_t cap) const;

 private:
  DeviceRecord* obtain(const DeviceKey& k);  // null: full
  void eraseIfEmpty(size_t i);
  void mergeInto(size_t from, size_t to);

  DeviceRecord records_[kMax];
  size_t count_ = 0;
};

// A list in `memory` (~20 KB); null if there is no room.
using DeviceListPtr = std::shared_ptr<DeviceList>;
DeviceListPtr makeDeviceList(util::Memory memory);

}  // namespace clients
