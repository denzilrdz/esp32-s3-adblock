#pragma once
// Wi-Fi provisioning: connect with saved (NVS) or secrets.h credentials, or run the
// open setup access point with a captive portal (upstream esp32-c3-adblock flow).

#include <WebServer.h>

#include "auth/auth.h"
#include "config/static_ip.h"
#include "hal/kv_store.h"

namespace web {

// Tries NVS credentials, then secrets.h. Credentials that have never joined give up
// after 30 s (false -> setup portal). Once they have joined, the network is retried
// (5 s doubling to 30 s apart) until it joins, whatever the failure (util::JoinRetryPolicy).
// `ip`: static address, or DHCP when not enabled. Holding BOOT for 10 s while it waits
// calls resetAccess() and restarts.
bool connectWifi(const config::StaticIp& ip, hal::IKeyValueStore& kv);
// Clears the saved Wi-Fi credentials and a static IP: the next network may use other
// addresses (dashboard "Forget Wi-Fi"). The dashboard password stays.
void resetNetwork(hal::IKeyValueStore& kv);
// BOOT held for 10 s: clears the dashboard password too (lib/core/portal/reset.h). Never call
// it for anything that comes over the network or the serial port. True: restart now, with
// kResetReason. False: the password can't be erased, and nothing was changed.
bool resetAccess(hal::IKeyValueStore& kv);
constexpr const char* kResetReason = "BOOT held: Wi-Fi and password reset";
// At boot, before the settings and the password are read: finishes a reset cut short.
void finishReset(hal::IKeyValueStore& kv);
// Never returns: serves the setup pages (lib/core/portal) until credentials are saved, then reboots. On a
// board without a dashboard password it also asks for one (PasswordStore::canSetInitial()).
// A configured device that merely failed to join reboots and retries every 3 min.
// Holding BOOT for 10 s calls resetAccess(kv) and restarts, as while the firmware runs.
// After a reset with the button, a short press of it ends the setup (portal/reset.h).
[[noreturn]] void runSetupPortal(WebServer& server, const char* apPrefix, const char* hostname,
                                 auth::PasswordStore& passwords, hal::IKeyValueStore& kv);

}  // namespace web
