// The family features (lib/core/family): bedtimes, services, safe search, profiles.

#include <unity.h>

#include "family_tests.h"

void setUp() {}
void tearDown() {}

int main(int, char**) {
  UNITY_BEGIN();
  runScheduleTests();
  runProfileTests();
  runStoreTests();
  runJsonTests();
  runNetworkTests();
  return UNITY_END();
}
