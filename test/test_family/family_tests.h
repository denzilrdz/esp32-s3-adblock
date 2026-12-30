#pragma once

#include <string>

#include "family/profiles.h"

void runScheduleTests();
void runProfileTests();
void runStoreTests();
void runJsonTests();

inline uint32_t ipOf(const std::string& text) {
  uint32_t ip = 0;
  clients::parseIp(text.data(), text.size(), ip);
  return ip;
}
inline family::Device device(const std::string& text, uint8_t profile) {
  family::Device d;
  family::parseDevice(text.data(), text.size(), d);
  d.profile = profile;
  return d;
}
inline family::Profile profile(const std::string& name) {
  family::Profile p;
  p.setName(name.data(), name.size());
  return p;
}
#define ASSERT_SAME(want, got) TEST_ASSERT_EQUAL(static_cast<int>(want), static_cast<int>(got))
