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
// calls resetNetwork() and restarts.
bool connectWifi(const config::StaticIp& ip, hal::IKeyValueStore& kv);
// Clears the saved Wi-Fi credentials and a static IP: the next network may use other
// addresses (BOOT held for 10 s, or dashboard "Forget Wi-Fi").
void resetNetwork(hal::IKeyValueStore& kv);
// Never returns: serves the setup pages (lib/core/portal) until credentials are saved, then reboots. On a
// board without a dashboard password it also asks for one (PasswordStore::canSetInitial()).
// A configured device that merely failed to join reboots and retries every 3 min.
// Holding BOOT for 10 s calls resetNetwork(kv) and restarts, as while the firmware runs.
[[noreturn]] void runSetupPortal(WebServer& server, const char* apPrefix, const char* hostname,
                                 auth::PasswordStore& passwords, hal::IKeyValueStore& kv);

}  // namespace web
