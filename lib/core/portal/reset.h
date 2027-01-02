#pragma once
// Getting back in with the BOOT button (ARCHITECTURE.md §8): one reset for the Wi-Fi details,
// a static IP, the dashboard password and the keys for other programs. Everything else stays. Only a hold of
// the button may call resetAccess().
//
// Written so that a power cut after any write is harmless:
//  1. Two marks: a reset has begun, and for which password; and the setup that follows needs a
//     press of the button (needsPress()).
//  2. The read-only key, the pause key and then the password go. From here on nobody gets in; if one of them
//  can't be
//     erased, nothing else changes.
//  3. The address and the Wi-Fi details go; without them the setup network opens.
//  4. The first mark goes. Until then every start does steps 2 to 4 again, before Wi-Fi.
// A mark left behind (flash fault, older firmware after a rollback) never removes a password
// that was set later: it names the one it was meant for.
//
// The press: anyone near can use the open setup network, and after a reset the board still
// holds the owner's rules and names. So the last step of that setup is one short press of the
// button. It stays that way, over restarts and typing mistakes, until the board has joined.

#include "hal/kv_store.h"

namespace portal {

enum class ResetResult : uint8_t {
  kNone,        // nothing to finish
  kDone,        // Wi-Fi, address and password are gone
  kFailed,      // a key or the password can't be erased: nothing after it was changed
  kUnfinished,  // the password is gone, the rest not yet: the next start tries again
};

// `kv` holds the settings and the password, `wifi` the Wi-Fi details (NVS "wifi").
ResetResult resetAccess(hal::IKeyValueStore& kv, hal::IKeyValueStore& wifi);
// At every start, before the settings, the password and Wi-Fi are used.
ResetResult finishReset(hal::IKeyValueStore& kv, hal::IKeyValueStore& wifi);

// Whether the setup ends with a press of the button.
bool needsPress(const hal::IKeyValueStore& kv);
// The board has joined: the setup is over. False if NVS failed (call again at the next start).
bool setupDone(hal::IKeyValueStore& kv);
// New Wi-Fi details are being saved: the reset itself is over, the press still needed.
void dropResetMark(hal::IKeyValueStore& kv);

}  // namespace portal
