#pragma once
// Per-client statistics, bans and the global blocking pause. Read from the DNS tasks
// (through AppPolicy) and changed from the web task, so every method locks briefly.
// mutex_ is on the DNS hot path: never hold it across file I/O or logging. The ban
// file has its own lock (fileLock_, always taken before mutex_).

#include <Arduino.h>

#include <cstdint>
#include <vector>

#include "clients/ban_list.h"
#include "clients/client_directory.h"
#include "clients/pause_timer.h"
#include "hal/clock.h"
#include "hal/file_system.h"
#include "platform/rtos.h"
#include "platform/watchdog.h"
#include "util/safe_file.h"

namespace app {

using ClientInfo = clients::ClientInfo;

class ClientTable {
 public:
  static constexpr int kMaxClients = clients::ClientDirectory::kMax;
  static constexpr int kMaxBans = clients::BanList::kMax;

  enum class BanResult { kBanned, kUnbanned, kListFull, kNotSaved, kNotLoaded };

  ClientTable(hal::IFileSystem& fs, const hal::IClock& clock)
      : banFile_(fs, "/banned.txt", platform::flashPacing(clock)) {}

  // Boot: from /banned.txt. False if it could not be read to its end: the bans that were
  // read apply, and toggleBan() reads it again before it changes anything.
  bool loadBans();

  // DNS path ------------------------------------------------------------------
  // Returns true if the client is banned (creating its entry on first sight).
  bool checkBanned(uint32_t ip);
  void record(uint32_t ip, bool blocked);
  bool blockingOn();
  bool isBanned(uint32_t ip);  // only looks: GET /api/why

  // Web / maintenance -------------------------------------------------------------
  // Bans change only once they are on flash: kNotSaved / false changes nothing,
  // nor does kNotLoaded (the file could not be read at boot, nor now).
  BanResult toggleBan(uint32_t ip);
  bool completeBans(clients::BanList& out);        // settings export; false: can't be read
  bool replaceBans(const clients::BanList& list);  // settings import
  void pause(uint32_t seconds);                    // 0 = until resumed
  void resume();
  uint32_t resumeInSeconds();
  void tick();                // auto-resume a timed pause
  void resolvePendingMacs();  // ARP lookups inside the lwIP thread
  std::vector<ClientInfo> snapshot();
  bool macOf(uint32_t ip, uint8_t* mac);  // 6 bytes; false if not known (yet)
  uint32_t totalBlocked();
  uint32_t totalAllowed();

 private:
  clients::ClientEntry& obtain(uint32_t ip);  // caller holds mutex_
  // Writes `next` to flash, then makes it the ban list. Caller holds fileLock_, not mutex_.
  bool saveBans(const clients::BanList& next, util::SaveMode mode);
  // Reads the file into `out` (what there is of it on failure). Same locks.
  bool readBans(clients::BanList& out);
  bool bansLoaded();  // tries again if that failed at boot. Same locks.
  clients::BanList bans();
  void applyBans(const clients::BanList& next);  // caller holds fileLock_, not mutex_

  // Held across every ban change, so none gets lost. Web task and boot only.
  platform::LongLock fileLock_;
  util::SafeFile banFile_;  // fileLock_
  platform::Mutex mutex_;
  clients::ClientDirectory dir_;
  clients::BanList bans_;  // the only source of truth for bans (persisted)
  clients::PauseTimer pause_;
  uint32_t totalBlocked_ = 0;
  uint32_t totalAllowed_ = 0;
};

}  // namespace app
