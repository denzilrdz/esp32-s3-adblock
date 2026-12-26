#pragma once
// Wi-Fi provisioning: connect with saved (NVS) or secrets.h credentials, or run the
// open setup access point with a captive portal (upstream esp32-c3-adblock flow).

#include <WebServer.h>

#include "auth/auth.h"

namespace web {

// Tries NVS credentials, then secrets.h. Credentials that have never joined give up
// after 30 s (false -> setup portal). Once they have joined, the network is retried
// (5 s doubling to 30 s apart) until it joins, whatever the failure (util::JoinRetryPolicy).
bool connectWifi();
// Clears saved Wi-Fi credentials (BOOT held at power-on, or dashboard "Forget Wi-Fi").
void forgetWifi();
// Never returns: serves the setup page until credentials are saved, then reboots. On a
// board without a dashboard password it also asks for one (PasswordStore::canSetInitial()).
// A configured device that merely failed to join reboots and retries every 3 min.
[[noreturn]] void runSetupPortal(WebServer& server, const char* apPrefix, const char* hostname,
                                 auth::PasswordStore& passwords);

// HTML text/attribute escaping (inputs such as scanned SSIDs are attacker-controlled).
String htmlEscape(const String& s);

}  // namespace web
