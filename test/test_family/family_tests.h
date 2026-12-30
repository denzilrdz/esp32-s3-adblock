#pragma once

#include <cstring>
#include <string>

#include "family/profiles.h"

void runScheduleTests();
void runProfileTests();
void runStoreTests();
void runJsonTests();
void runNetworkTests();

inline uint32_t ipOf(const std::string& text) {
  uint32_t ip = 0;
  clients::parseIp(text.data(), text.size(), ip);
  return ip;
}
inline clients::DeviceKey key(const std::string& text) {  // as the page sends it
  clients::DeviceKey k;
  family::parseDevice(text.data(), text.size(), k);
  return k;
}
inline clients::DeviceKey seenAt(const uint8_t* mac, const std::string& ip, bool shared = false) {
  clients::DeviceKey k;
  k.ip = ipOf(ip);
  k.hasMac = mac != nullptr;
  if (mac) memcpy(k.mac, mac, 6);
  k.shared = shared;
  return k;
}
inline family::Profile profile(const std::string& name) {
  family::Profile p;
  p.setName(name.data(), name.size());
  return p;
}
#define ASSERT_SAME(want, got) TEST_ASSERT_EQUAL(static_cast<int>(want), static_cast<int>(got))
