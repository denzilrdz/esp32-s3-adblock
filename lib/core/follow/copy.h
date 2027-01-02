#pragma once
// What a second blocker copies from the main one, how it is told apart from what is there, and
// the shift of its two times (ARCHITECTURE.md §8.7). The parser, its checks and its limits are
// those of the settings file (config/backup.h).

#include <cstdint>

#include "config/backup.h"
#include "config/config.h"

namespace follow {

// Settings (config::kKeys) that are copied. A key that is in neither list of copy.cpp counts as not
// copied, and test_follow fails until somebody has decided. Never: anything secret.
bool copiedSetting(const char* key);
bool knownSetting(const char* key);  // in one of the two lists

// Firmware refuses a whole copy with a setting that it doesn't know (Note::kNewerMain). So one that is
// newer than 1.0.0 (kLater in copy.cpp) is only in a copy while it isn't at its default, and a copy
// without it means the default: also from a main board that doesn't know it. A settings file has it always.
bool sentSetting(const char* key, const char* value);  // config::BackupMeta::keep
void laterToDefaults(config::AppConfig& c);            // before such a copy is read into `c`

enum class Part : uint8_t {
  kSettings,
  kListUrl,
  kListTime,
  kRules,  // both lists
  kBans,
  kNames,
  kRewrites,  // those for good
  kProfiles,
};
constexpr size_t kParts = 8;
constexpr uint32_t partBit(Part p) {
  return 1u << static_cast<unsigned>(p);
}

// What a board has. A list that can't be read completely is null (config::Backup).
struct Collected {
  config::Backup data;
  bool noMemory = false;
  bool uploaded = false;  // its blocklist is a file that somebody uploaded
};

// The board that the logic here works on: the dashboard on the device, tools/sim_board on a computer.
// Its web task only.
class IBoard {
 public:
  virtual ~IBoard() = default;
  virtual bool storageOk() = 0;
  virtual const config::AppConfig& settings() = 0;
  virtual void collect(Collected& out) = 0;  // the lists too: reads flash
  // Saves this part of `b` and takes it into use, as a settings import does. False: not saved, and
  // the part is as it was.
  virtual bool save(Part part, const config::Backup& b) = 0;
  virtual bool restartAllowed() = 0;  // false while new firmware is on trial
};

// No rules, bans, names, rewrites and profiles. A list that can't be read counts as something.
bool nothingIn(const config::Backup& b);

// Minutes by which a follower does things later than its main board: 90 or more, so that neither
// board loads its list or restarts (within an hour after the time) while the other one does.
uint32_t shiftMinutes(uint32_t listMinute, uint32_t rebootMinute, bool reboots);

// Makes `in`, as it was parsed from the main board, into what this board should have: only the
// copied settings, the rest as in `own`, and the two times shifted.
void adapt(config::Backup& in, const config::AppConfig& own);

// Whether the copied settings are the same.
bool sameCopied(const config::AppConfig& a, const config::AppConfig& b);

// Parts of `in` (adapted) that differ from `own`, as bits. What a board finds out by itself doesn't
// count: the last address of a device, or the MAC of one that was chosen by address.
uint32_t differences(const config::Backup& in, const config::Backup& own);

}  // namespace follow
