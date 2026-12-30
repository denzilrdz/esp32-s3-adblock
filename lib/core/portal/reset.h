#pragma once
// Getting back in with the BOOT button (ARCHITECTURE.md §8): one reset for the Wi-Fi details,
// a static IP and the dashboard password. Everything else stays. Only a hold of the button
// may call resetAccess().
//
// Written so that a power cut after any write is harmless:
//  1. A mark: a reset has begun, and for which password.
//  2. The password goes. From here on nobody gets in; if it can't be erased, nothing changes.
//  3. The address and the Wi-Fi details go; without them the setup network opens.
//  4. The mark goes. Until then every start does steps 2 to 4 again, before Wi-Fi.
// A mark left behind (flash fault, older firmware after a rollback) never removes a password
// that was set later: it names the one it was meant for.

#include "hal/kv_store.h"

namespace portal {

enum class ResetResult : uint8_t {
  kNone,        // nothing to finish
  kDone,        // Wi-Fi, address and password are gone
  kFailed,      // the password can't be erased: nothing was changed
  kUnfinished,  // the password is gone, the rest not yet: the next start tries again
};

// `kv` holds the settings and the password, `wifi` the Wi-Fi details (NVS "wifi").
ResetResult resetAccess(hal::IKeyValueStore& kv, hal::IKeyValueStore& wifi);
// At every start, before the settings, the password and Wi-Fi are used.
ResetResult finishReset(hal::IKeyValueStore& kv, hal::IKeyValueStore& wifi);

}  // namespace portal
