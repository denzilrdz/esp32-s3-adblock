#pragma once
// Restarts a start that hangs before Wi-Fi runs, once (diag/hung_start.h).

namespace platform {

// Before setup() loads the user's lists, once per boot. True: the last start ended before
// the radio ran, so leave the custom rules on flash this time. `updatePending`: this image
// isn't confirmed yet.
bool guardStart(bool updatePending);

// The Wi-Fi radio runs. From here setup() polls the BOOT button while it waits for a network.
void radioStarted();

}  // namespace platform
