#pragma once
// Adds "no IPv6 address" (NSEC) to the replies of the mDNS component, see mdns_nsec.cpp.

namespace platform {

// Call before MDNS.begin(). `host` without ".local"; the pointer is kept.
void setMdnsNsecHost(const char* host);

}  // namespace platform
