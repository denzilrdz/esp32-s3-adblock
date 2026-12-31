#pragma once
// Whether the block list is paused for the device behind an address (dns::IPolicySources).
//
// Asked again for every lookup, not only when the pause starts: a device can turn out to belong
// to a profile that doesn't allow it, or get the address of one that is paused, and the owner can
// change a profile meanwhile.

#include "clients/device_store.h"
#include "family/profile_store.h"
#include "help/help_desk.h"

namespace help {

// Seconds left, 0: not paused. `profile`: that of the device.
inline uint32_t listPaused(HelpDesk& desk, clients::DeviceStore& devices,
                           const family::ProfileStore& profiles, uint32_t ip, uint8_t profile) {
  if (!desk.anyPaused()) return 0;
  clients::DeviceKey key;
  if (devices.whoIs(ip, key) != clients::DeviceStore::Known::kYes) return 0;
  const uint32_t left = desk.pausedFor(key);
  return left && profiles.mayPauseList(profile) ? left : 0;
}

}  // namespace help
