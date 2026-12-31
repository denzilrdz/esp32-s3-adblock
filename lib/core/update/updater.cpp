#include "update/updater.h"

#include <cstdio>
#include <cstring>
#include <memory>

#include "util/bytes.h"
#include "util/write_pacer.h"

namespace update {

using blocklist::FormatError;
using hal::LogLevel;

namespace {

constexpr const char* kTag = "bl";

// Writes the body to the temp file while validating it on the fly.
class DownloadSink final : public hal::IHttpBodySink {
 public:
  // clock and sleep (both or neither): rest between writes, see setWritePacing().
  DownloadSink(hal::IFileSystem& fs, const char* path, const blocklist::Limits& limits,
               const hal::IClock* clock, BlocklistUpdater::SleepFn sleep, blocklist::ProgressFn tick)
      : fs_(fs), path_(path), validator_(limits), clock_(clock), sleep_(sleep), tick_(tick) {}

  bool onBodyChunk(const uint8_t* data, size_t len) override {
    if (!file_) {
      file_ = fs_.open(path_, hal::FileMode::kWrite);
      if (!file_) {
        fsError = true;
        return false;
      }
    }
    validator_.feed(data, len);
    received_ += len;
    if (validator_.earlyError() != FormatError::kNone) return false;
    // As soon as the header is in, refuse lists that cannot fit in flash.
    if (validator_.headerSeen() && !sizeChecked_) {
      sizeChecked_ = true;
      if (blocklist::fileSizeFor(validator_.header().count) > fs_.freeBytes() + received_) {
        noSpace = true;
        return false;
      }
    }
    if (write(data, len) != len) {
      noSpace = true;
      return false;
    }
    return true;
  }

  FormatError finish() {
    if (file_) {
      file_->flush();
      file_.reset();  // close before validating/renaming
    }
    return validator_.finish();
  }
  const blocklist::Header& header() const { return validator_.header(); }

  bool noSpace = false;
  bool fsError = false;

 private:
  size_t write(const uint8_t* data, size_t len) {
    if (!clock_ || !sleep_) return file_->write(data, len);
    return pacer_.run(
        *clock_, [&] { return file_->write(data, len); },
        [this](uint32_t ms) {
          sleep_(ms);
          if (tick_) tick_();
        });
  }

  hal::IFileSystem& fs_;
  const char* path_;
  blocklist::StreamValidator validator_;
  const hal::IClock* clock_;
  BlocklistUpdater::SleepFn sleep_;
  blocklist::ProgressFn tick_;
  util::WritePacer pacer_;
  std::unique_ptr<hal::IFile> file_;
  size_t received_ = 0;
  bool sizeChecked_ = false;
};

}  // namespace

const char* updateStatusName(UpdateStatus s) {
  switch (s) {
    case UpdateStatus::kUpdated: return "updated";
    case UpdateStatus::kUnchanged: return "unchanged";
    case UpdateStatus::kNoUrl: return "no url";
    case UpdateStatus::kNetworkError: return "network error";
    case UpdateStatus::kHttpError: return "http error";
    case UpdateStatus::kInvalid: return "invalid list";
    case UpdateStatus::kNoSpace: return "not enough flash";
    case UpdateStatus::kFsError: return "filesystem error";
    case UpdateStatus::kInstallFailed: return "install failed";
  }
  return "?";
}

const char* updateStatusCode(UpdateStatus s) {
  switch (s) {
    case UpdateStatus::kUpdated: return "ok";
    case UpdateStatus::kUnchanged: return "unchanged";
    case UpdateStatus::kNoUrl: return "no_url";
    case UpdateStatus::kNetworkError: return "network_error";
    case UpdateStatus::kHttpError: return "http_error";
    case UpdateStatus::kInvalid: return "invalid_list";
    case UpdateStatus::kNoSpace: return "no_space";
    case UpdateStatus::kFsError: return "fs_error";
    case UpdateStatus::kInstallFailed: return "install_failed";
  }
  return "unknown";
}

bool updateStatusFromResult(const char* result, UpdateStatus& out) {
  if (!result) return false;
  const UpdateStatus all[] = {
      UpdateStatus::kUpdated,      UpdateStatus::kUnchanged, UpdateStatus::kNoUrl,
      UpdateStatus::kNetworkError, UpdateStatus::kHttpError, UpdateStatus::kInvalid,
      UpdateStatus::kNoSpace,      UpdateStatus::kFsError,   UpdateStatus::kInstallFailed};
  for (UpdateStatus s : all) {
    const char* name = updateStatusName(s);
    const size_t n = strlen(name);
    if (strncmp(result, name, n) == 0 && (result[n] == 0 || result[n] == ':')) {
      out = s;
      return true;
    }
  }
  return false;
}

BlocklistUpdater::BlocklistUpdater(const blocklist::Limits& limits, hal::IFileSystem& fs,
                                   hal::IHttpClient& http, hal::IKeyValueStore& kv, IListInstaller& installer,
                                   hal::ILogger& log, Paths paths)
    : limits_(limits), fs_(fs), http_(http), kv_(kv), installer_(installer), log_(log), paths_(paths) {}

UpdateReport BlocklistUpdater::fail(UpdateStatus s, const char* detail, int http) {
  fs_.remove(paths_.tmp);
  UpdateReport r;
  r.status = s;
  r.httpStatus = http;
  snprintf(r.detail, sizeof(r.detail), "%s", detail ? detail : "");
  log_.log(LogLevel::kWarn, kTag, "update failed: %s (%s); keeping the current list", updateStatusName(s),
           r.detail);
  return r;
}

bool BlocklistUpdater::liveCrc(uint32_t& crc) {
  auto f = fs_.open(paths_.live, hal::FileMode::kRead);
  uint8_t head[blocklist::kHeaderSize];
  blocklist::Header h;
  if (!f || f->read(head, sizeof(head)) != sizeof(head) ||
      blocklist::parseHeader(head, sizeof(head), h) != FormatError::kNone)
    return false;
  crc = h.crc;
  return true;
}

void BlocklistUpdater::saveEtag(const char* url, const char* etag) {
  // Scope validators to the URL that actually returned them. Clear the old
  // value first, so even a restart between NVS writes cannot cross-pair them.
  kv_.erase(kEtagKey);
  if (etag[0] && kv_.setString(kEtagUrlKey, url)) kv_.setString(kEtagKey, etag);
}

UpdateReport BlocklistUpdater::update(const char* url) {
  if (!url || !*url) return fail(UpdateStatus::kNoUrl, "no list URL configured");
  if (strncmp(url, "https://", 8) != 0) return fail(UpdateStatus::kNoUrl, "URL must be https://");

  // First: it may remove a damaged live file, and its ETag with it.
  reclaimSpace();
  char etag[96] = {0};
  size_t etagLen = 0;
  const bool haveLive = fs_.exists(paths_.live);
  uint32_t current = 0;
  const bool active = haveLive && !liveDamaged_ && liveCrc(current) && installer_.matchesActiveList(current);
  char etagUrl[200] = {0};
  if (haveLive && active && kv_.getString(kEtagUrlKey, etagUrl, sizeof(etagUrl)) && !strcmp(etagUrl, url))
    kv_.getString(kEtagKey, etag, sizeof(etag));
  etagLen = strlen(etag);

  DownloadSink sink(fs_, paths_.tmp, limits_, pacingClock_, sleep_, tick_);
  hal::HttpGetRequest req;
  req.url = url;
  req.ifNoneMatch = etagLen ? etag : nullptr;
  const hal::HttpGetResult res = http_.get(req, sink);
  const FormatError fe = sink.finish();

  if (res.error == hal::HttpError::kConnect || res.error == hal::HttpError::kTimeout) {
    char why[sizeof(UpdateReport::detail)];
    snprintf(why, sizeof(why), "%s%s%s%s",
             res.error == hal::HttpError::kTimeout ? "timeout" : "connect failed", res.detail[0] ? " (" : "",
             res.detail, res.detail[0] ? ")" : "");
    return fail(UpdateStatus::kNetworkError, why);
  }
  if (res.error == hal::HttpError::kRedirect) return fail(UpdateStatus::kNetworkError, "redirect refused");
  if (res.status == 304) {
    if (!haveLive || !etagLen) return fail(UpdateStatus::kHttpError, "unexpected not modified", 304);
    fs_.remove(paths_.tmp);
    UpdateReport r;
    r.status = UpdateStatus::kUnchanged;
    r.httpStatus = 304;
    snprintf(r.detail, sizeof(r.detail), "not modified");
    log_.log(LogLevel::kInfo, kTag, "list unchanged (304)");
    return r;
  }
  if (res.status != 200) {
    char d[32];
    snprintf(d, sizeof(d), "HTTP %d", res.status);
    return fail(UpdateStatus::kHttpError, d, res.status);
  }
  if (sink.noSpace) return fail(UpdateStatus::kNoSpace, "list larger than free flash", 200);
  if (sink.fsError) return fail(UpdateStatus::kFsError, "cannot write temp file", 200);
  if (res.error == hal::HttpError::kTruncated) return fail(UpdateStatus::kInvalid, "download truncated", 200);
  if (fe != FormatError::kNone) return fail(UpdateStatus::kInvalid, blocklist::formatErrorName(fe), 200);
  if (res.error != hal::HttpError::kNone) return fail(UpdateStatus::kInvalid, "download aborted", 200);

  return timed([&] { return installDownload(url, res.etag, active ? &current : nullptr); });
}

template <typename Work>
UpdateReport BlocklistUpdater::timed(Work work) {
  const uint64_t start = pacingClock_ ? pacingClock_->monotonicMs() : 0;
  UpdateReport r = work();
  if (pacingClock_) r.checkMs = static_cast<uint32_t>(pacingClock_->monotonicMs() - start);
  return r;
}

UpdateReport BlocklistUpdater::installDownload(const char* url, const char* etag, const uint32_t* activeCrc) {
  blocklist::Header h;
  const FormatError full = blocklist::validateFile(fs_, paths_.tmp, limits_, &h, tick_);
  if (full != FormatError::kNone) return fail(UpdateStatus::kInvalid, blocklist::formatErrorName(full), 200);

  if (activeCrc && *activeCrc == h.crc) {
    fs_.remove(paths_.tmp);
    saveEtag(url, etag);
    UpdateReport r;
    r.status = UpdateStatus::kUnchanged;
    r.httpStatus = 200;
    r.entries = h.count;
    r.buildTime = h.buildTime;
    snprintf(r.detail, sizeof(r.detail), "same content");
    log_.log(LogLevel::kInfo, kTag, "list unchanged (same CRC)");
    return r;
  }
  const UpdateReport r = swapAndInstall(paths_.tmp, h, etag);
  if (r.success()) saveEtag(url, etag);
  return r;
}

void BlocklistUpdater::reclaimSpace() {
  fs_.remove(paths_.tmp);
  fs_.remove(paths_.upload);
  if (!fs_.exists(paths_.live) || !fs_.exists(paths_.old)) return;
  blocklist::Header h;
  const FormatError live = blocklist::validateFile(fs_, paths_.live, limits_.stored(), &h, tick_);
  if (live == FormatError::kNone) {
    liveDamaged_ = false;
    if (fs_.remove(paths_.old)) return;
    // Open, because lookups are answered from it? Go back to the live file first.
    installer_.prepareSwap();
    if (!installer_.hasActiveList() && !installer_.install(paths_.live, h)) reinstallLive();
    fs_.remove(paths_.old);
    return;
  }
  if (live == FormatError::kIoError) return;
  liveDamaged_ = true;
  const FormatError old = blocklist::validateFile(fs_, paths_.old, limits_.stored(), &h, tick_);
  if (old != FormatError::kNone) {
    // Two damaged files are of no use to anybody, and there may be no room for a third.
    if (old != FormatError::kIoError) fs_.remove(paths_.old);
    return;
  }
  log_.log(LogLevel::kWarn, kTag, "list on flash is damaged (%s): keeping only the backup",
           blocklist::formatErrorName(live));
  // The ETag described the live file; with it a 304 could keep an older backup.
  kv_.erase(kEtagKey);
  installer_.prepareSwap();
  fs_.remove(paths_.live);
  // Only a file-backed index went away with the live file. A list in memory goes on.
  if (!installer_.hasActiveList()) installer_.install(paths_.old, h);
}

UpdateReport BlocklistUpdater::installFile(const char* path) {
  return timed([&] { return checkAndInstall(path); });
}

UpdateReport BlocklistUpdater::checkAndInstall(const char* path) {
  blocklist::Header h;
  const FormatError e = blocklist::validateFile(fs_, path, limits_, &h, tick_);
  if (e != FormatError::kNone) {
    fs_.remove(path);
    UpdateReport r;
    r.status = UpdateStatus::kInvalid;
    snprintf(r.detail, sizeof(r.detail), "%s", blocklist::formatErrorName(e));
    return r;
  }
  return swapAndInstall(path, h, nullptr);
}

UpdateReport BlocklistUpdater::swapAndInstall(const char* from, const blocklist::Header& h,
                                              const char* etag) {
  // live -> old, new -> live, delete old. A crash in between is repaired by recover().
  // prepareSwap() may have released the live index (file-backed lite boards), so
  // every failure below must reinstall the list that is live on disk afterwards.
  // Invalidate before changing the live file, including power loss mid-swap.
  kv_.erase(kEtagKey);
  installer_.prepareSwap();
  bool hadLive = fs_.exists(paths_.live);
  bool haveBackup = fs_.exists(paths_.old);
  if (hadLive && haveBackup) {
    // A previous rollback may have failed. Never discard the only valid copy
    // just because another file occupies the live path.
    const FormatError live = blocklist::validateFile(fs_, paths_.live, limits_.stored(), nullptr, tick_);
    const FormatError old = live == FormatError::kNone
                                ? FormatError::kNone
                                : blocklist::validateFile(fs_, paths_.old, limits_.stored(), nullptr, tick_);
    if (live != FormatError::kNone && old == FormatError::kNone) {
      if (!fs_.remove(paths_.live)) {
        reinstallLive();
        return fail(UpdateStatus::kFsError, "cannot clear invalid live file");
      }
      hadLive = false;  // leave the valid backup in place
    } else {
      // If neither file could be validated because of an I/O error, retry without
      // destroying either copy. Otherwise prefer the live file.
      if ((live != FormatError::kNone && (live == FormatError::kIoError || old == FormatError::kIoError)) ||
          !fs_.remove(paths_.old)) {
        reinstallLive();
        return fail(UpdateStatus::kFsError, "cannot clear previous backup");
      }
      haveBackup = false;
    }
  }
  if (hadLive) {
    if (!fs_.rename(paths_.live, paths_.old)) {
      reinstallLive();
      return fail(UpdateStatus::kFsError, "rename live->old");
    }
    haveBackup = true;
  }
  if (!fs_.rename(from, paths_.live)) {
    if (haveBackup) fs_.rename(paths_.old, paths_.live);  // put the old list back
    fs_.remove(from);
    reinstallLive();
    return fail(UpdateStatus::kFsError, "rename new->live");
  }
  liveDamaged_ = false;
  // Keep the previous file until the new index has actually been installed.

  UpdateReport r;
  r.entries = h.count;
  r.buildTime = h.buildTime;
  r.httpStatus = etag ? 200 : 0;
  if (!installer_.install(paths_.live, h)) {
    r.status = UpdateStatus::kInstallFailed;
    // A validated file is not necessarily a loadable index (e.g. a short read).
    // Roll back only to a validated backup. Otherwise the new file is the only
    // recoverable list; retain it for a later install or boot, without an ETag.
    kv_.erase(kEtagKey);
    const FormatError old = haveBackup
                                ? blocklist::validateFile(fs_, paths_.old, limits_.stored(), nullptr, tick_)
                                : FormatError::kIoError;
    if (old != FormatError::kNone) {
      // A read error is not proof of corruption: leave that backup for recovery.
      if (haveBackup && old != FormatError::kIoError) fs_.remove(paths_.old);
      snprintf(r.detail, sizeof(r.detail), "could not load new list; retained for retry");
    } else if (fs_.remove(paths_.live) && fs_.rename(paths_.old, paths_.live)) {
      reinstallLive();
      snprintf(r.detail, sizeof(r.detail), "could not load new list; restored previous file");
    } else {
      // Whichever file is left answers until the next update.
      reinstallLive();
      snprintf(r.detail, sizeof(r.detail), "could not load new list; check filesystem");
    }
    log_.log(LogLevel::kError, kTag, "%s", r.detail);
    return r;
  }
  fs_.remove(paths_.old);
  r.status = UpdateStatus::kUpdated;
  snprintf(r.detail, sizeof(r.detail), "%u domains", static_cast<unsigned>(h.count));
  log_.log(LogLevel::kInfo, kTag, "blocklist updated: %u domains", static_cast<unsigned>(h.count));
  return r;
}

void BlocklistUpdater::reinstallLive() {
  // Only if nothing answers: a list in memory goes on, and can be newer than the files.
  if (installer_.hasActiveList()) return;
  blocklist::Header h;
  if (blocklist::validateFile(fs_, paths_.live, limits_.stored(), &h, tick_) == FormatError::kNone &&
      installer_.install(paths_.live, h))
    return;
  if (blocklist::validateFile(fs_, paths_.old, limits_.stored(), &h, tick_) == FormatError::kNone &&
      installer_.install(paths_.old, h))
    return;
  log_.log(LogLevel::kError, kTag, "could not reload the previous list after a failed swap");
}

RecoveryResult BlocklistUpdater::recover(hal::IFileSystem& fs, const blocklist::Limits& limits, Paths paths,
                                         blocklist::ProgressFn tick) {
  RecoveryResult r;
  fs.remove(paths.tmp);
  fs.remove(paths.upload);
  const bool liveExists = fs.exists(paths.live);
  if (liveExists) {
    r.liveError = blocklist::validateFile(fs, paths.live, limits.stored(), &r.header, tick);
    if (r.liveError == FormatError::kNone) {
      fs.remove(paths.old);
      r.haveList = true;
      return r;
    }
  } else {
    r.liveError = FormatError::kIoError;
  }
  if (!fs.exists(paths.old)) return r;
  blocklist::Header oldHeader;
  const FormatError old = blocklist::validateFile(fs, paths.old, limits.stored(), &oldHeader, tick);
  if (old == FormatError::kNone) {
    fs.remove(paths.live);
    if (fs.rename(paths.old, paths.live)) {
      r.haveList = true;
      r.restoredOld = true;
      r.header = oldHeader;
    }
    return r;
  }
  // After a read error .old may still be the only good list: keep it for the next boot
  // or update, and drop a live file known to be broken (with both left, a swap would
  // refuse to choose). Only if neither can be read does .old go, so updates can go on.
  if (old == FormatError::kIoError && (!liveExists || r.liveError != FormatError::kIoError))
    fs.remove(paths.live);
  else
    fs.remove(paths.old);
  return r;
}

}  // namespace update
