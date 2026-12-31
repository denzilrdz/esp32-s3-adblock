#pragma once
// Names and types that were found, not given by the owner, by MAC. In /found.txt one line per device:
//
//   aa:bb:cc:dd:ee:ff 1 4 tv Living Room TV
//
// MAC, rank of the name's source (0: no name), how sure the type is (TypeFrom), type ("-": none), and
// the name up to the end of the line. Only devices that have used the DNS service are saved.
//
// Anybody at home can make up MACs. So one that hasn't used the DNS service ("stranger") may only push out
// its like. kStrangers places are kept for them, as a new device sends its name before its first
// lookup. A device that did use it pushes out the one of these not heard for longest, if need be.
//
// Fixed memory. Not thread-safe: DeviceFinder locks.

#include <cstddef>
#include <cstdint>

#include "clients/discovery.h"

namespace clients {

struct FoundDevice {
  uint8_t mac[6] = {0};
  bool client = false;  // has used the DNS service
  uint8_t nameRank = 0;
  uint8_t nameLen = 0;
  TypeFrom typeFrom = TypeFrom::kNothing;
  DeviceType type = DeviceType::kNone;
  uint32_t heard = 0;  // the higher the later
  char name[kMaxNameBytes + 1] = {0};
};

class FoundDevices {
 public:
  static constexpr size_t kMax = 96, kStrangers = 8, kMaxClients = kMax - kStrangers;
  static constexpr size_t kMaxLine = kMacText + 3 + 2 + 8 + kMaxNameBytes + 1;
  static constexpr size_t kMaxText = kMax * kMaxLine + 1;  // snprintf() ends with a NUL

  // `hint.mac` said this. A name replaces one of its own or a weaker source, a type only a less sure
  // one, so neither flips between two sources. With another name from the same source, a type as sure as
  // the old one counts too, and one that came from a word in the old name goes.
  void learn(const Hint& hint, bool client);
  // It uses the DNS service.
  void markClient(const uint8_t* mac);
  bool allClients() const { return clients_ == count_; }

  const FoundDevice* find(const uint8_t* mac) const;
  size_t count() const { return count_; }
  uint32_t revision() const { return revision_; }  // another one: the file would be different

  void clear();
  void parse(const char* text, size_t len);       // what can't be read is left out
  size_t serialize(char* out, size_t cap) const;  // whole lines, the last one heard at the end

 private:
  FoundDevice* get(const uint8_t* mac) { return const_cast<FoundDevice*>(find(mac)); }
  void removeOldest(bool client);

  FoundDevice entries_[kMax];
  size_t count_ = 0, clients_ = 0;
  uint32_t heard_ = 0, revision_ = 0;
};

}  // namespace clients
