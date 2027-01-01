#pragma once
// Downloads, validates and installs a new blocklist without ever losing the old one
// (ARCHITECTURE.md §6.3):
//
//   GET (If-None-Match: last ETag) -> 304: unchanged
//   200 -> stream to /blocklist.tmp while checking header, size and CRC
//       -> full structural validation of the temp file
//       -> identical CRC to the live list: unchanged
//       -> live -> .old, tmp -> live   (boot recovery handles a crash)
//       -> installer loads it into memory and swaps the index, then delete .old
//
// Failed downloads leave the live list intact. Failed swaps preserve a recoverable
// valid copy: a previous backup if possible, otherwise the validated new file.

#include <cstddef>
#include <cstdint>

#include "blocklist/format.h"
#include "hal/clock.h"
#include "hal/file_system.h"
#include "hal/http_client.h"
#include "hal/kv_store.h"
#include "hal/logger.h"

namespace update {

struct Paths {
  const char* live = "/blocklist.bin";
  const char* tmp = "/blocklist.tmp";
  const char* old = "/blocklist.old";
  const char* upload = "/upload.tmp";  // written by the dashboard, then installFile()
};

enum class UpdateStatus {
  kUpdated,
  kUnchanged,
  kNoUrl,
  kNetworkError,
  kHttpError,
  kInvalid,
  kNoSpace,
  kFsError,
  kInstallFailed,
};

const char* updateStatusName(UpdateStatus s);
// Short machine code for the health endpoint: "ok" (updated), "unchanged", "no_url",
// "network_error", "http_error", "invalid_list", "no_space", "fs_error",
// "install_failed".
const char* updateStatusCode(UpdateStatus s);
// Recovers the status from a stored result text ("<updateStatusName>[: detail]", as the
// blocklist manager keeps it in NVS). False for anything else.
bool updateStatusFromResult(const char* result, UpdateStatus& out);

struct UpdateReport {
  UpdateStatus status = UpdateStatus::kNoUrl;
  int httpStatus = 0;
  uint32_t entries = 0;
  int64_t buildTime = 0;
  uint32_t checkMs = 0;  // checking and loading a complete file (needs setWritePacing()'s clock)
  char detail[128] = {0};
  bool success() const { return status == UpdateStatus::kUpdated || status == UpdateStatus::kUnchanged; }
};

// Loads a validated list file into the live index (memory or file-backed).
class IListInstaller {
 public:
  virtual ~IListInstaller() = default;
  // Called right before the live file is renamed. An installer that serves lookups
  // straight from the live file (lite boards) must release it here, because
  // LittleFS does not support renaming/removing a file that is still open.
  virtual void prepareSwap() {}
  virtual bool install(const char* path, const blocklist::Header& header) = 0;
  // Whether any list is serving DNS (false e.g. after prepareSwap() released a
  // file-backed one).
  virtual bool hasActiveList() { return true; }
  // Whether the on-disk index identified by crc is the one currently serving DNS.
  virtual bool matchesActiveList(uint32_t crc) {
    (void)crc;
    return true;
  }
};

struct RecoveryResult {
  bool haveList = false;
  bool restoredOld = false;
  blocklist::Header header;
  blocklist::FormatError liveError = blocklist::FormatError::kNone;
};

class BlocklistUpdater {
 public:
  static constexpr const char* kEtagKey = "bl_etag";
  static constexpr const char* kEtagUrlKey = "bl_etag_url";

  BlocklistUpdater(const blocklist::Limits& limits, hal::IFileSystem& fs, hal::IHttpClient& http,
                   hal::IKeyValueStore& kv, IListInstaller& installer, hal::ILogger& log,
                   Paths paths = Paths{});

  // Scheduled/remote update from `url` (HTTPS).
  UpdateReport update(const char* url);
  // Validates and installs a file already on flash (dashboard upload).
  UpdateReport installFile(const char* path);

  // Makes room for one more list: call it, with updates locked out, before writing one.
  // Removes stale temp files, then whichever of the live file and .old isn't needed
  // (a failed install can leave both, and flash holds only two large lists). A copy only
  // goes after the other one was fully validated, or if both are damaged (then .old);
  // after a read error both stay.
  // If the live file was the broken one, .old is left as the only copy: recover() or
  // the next successful install puts a list back at the live path.
  void reclaimSpace();

  // Optional callback during long validations (on the device: feeds the task watchdog and
  // blocks briefly, so that other tasks run).
  void setProgress(blocklist::ProgressFn tick) { tick_ = tick; }

  // Optional: rest between a download's flash writes (util::WritePacer), so that DNS and
  // the watchdogs get their share of the CPUs. sleep(ms) must block the calling task; the
  // progress callback runs after each sleep.
  using SleepFn = void (*)(uint32_t ms);
  void setWritePacing(const hal::IClock& clock, SleepFn sleep) {
    pacingClock_ = &clock;
    sleep_ = sleep;
  }

  // Boot: make sure /blocklist.bin is valid, restoring /blocklist.old after an
  // interrupted swap. Deletes stale temp files.
  static RecoveryResult recover(hal::IFileSystem& fs, const blocklist::Limits& limits, Paths paths = Paths{},
                                blocklist::ProgressFn tick = nullptr);

 private:
  UpdateReport fail(UpdateStatus s, const char* detail, int http = 0);
  template <typename Work>
  UpdateReport timed(Work work);  // fills in UpdateReport::checkMs
  // A complete download; `activeCrc`: of the list that is live now, null if unknown.
  UpdateReport installDownload(const char* url, const char* etag, const uint32_t* activeCrc);
  UpdateReport checkAndInstall(const char* path);
  UpdateReport swapAndInstall(const char* from, const blocklist::Header& h, const char* etag);
  bool liveCrc(uint32_t& crc);
  void saveEtag(const char* url, const char* etag);
  // reclaimSpace() found the live file damaged. Its header can still match the list in
  // memory: until it is replaced, neither an ETag nor "same content" may keep it.
  bool liveDamaged_ = false;

  void reinstallLive();  // if nothing serves lookups: load the live file, else the backup

  blocklist::Limits limits_;
  hal::IFileSystem& fs_;
  hal::IHttpClient& http_;
  hal::IKeyValueStore& kv_;
  IListInstaller& installer_;
  hal::ILogger& log_;
  Paths paths_;
  blocklist::ProgressFn tick_ = nullptr;
  const hal::IClock* pacingClock_ = nullptr;
  SleepFn sleep_ = nullptr;
};

}  // namespace update
