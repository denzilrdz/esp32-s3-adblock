#pragma once
// Whether the live blocklist follows the list URL (scheduled updates) or is a file
// uploaded on the dashboard (kept until the user goes back to the URL). ARCHITECTURE.md
// §6.3 has the event table.
//
// Order: requests for the URL's list ("Update now", a different URL) are numbered. A
// download serves the requests made before it started, an upload replaces those made
// before its file had arrived; a later request stays pending and wins. The caller takes
// ticket() at that moment, before it waits for a lock.
//
// NVS holds one value under kKey, so a restart never sees half a change: missing or 0 =
// URL, 1 = uploaded, 2 = URL with a requested download that hasn't succeeded yet.
//
// Not thread-safe: BlocklistManager calls it under its stateMutex_.

#include <cstdint>

#include "hal/kv_store.h"

namespace update {

enum class ListSource : uint8_t { kUrl, kUploaded };

const char* listSourceName(ListSource s);  // "url", "uploaded"

class ListSourceState {
 public:
  static constexpr const char* kKey = "bl_src";

  explicit ListSourceState(hal::IKeyValueStore& kv) : kv_(kv) {}

  // Boot. Without a loaded list an upload can't be kept: back to the URL and download.
  void begin(bool listLoaded);

  ListSource source() const { return uploaded_ ? ListSource::kUploaded : ListSource::kUrl; }
  bool uploaded() const { return uploaded_; }
  bool requested() const { return requests_ != served_; }  // a download should start now
  uint32_t ticket() const { return requests_; }

  // Back to the URL at once, and download. The three calls below return false if NVS
  // couldn't be written (the change then lasts until the next restart).
  bool requestUpdate();
  // `ticket` from when the download started. After a failure the scheduler retries.
  bool downloadFinished(uint32_t ticket, bool ok);
  // `ticket` from when the file had arrived. Not called for a failed upload.
  bool uploadInstalled(uint32_t ticket);

 private:
  bool store(uint32_t value);

  hal::IKeyValueStore& kv_;
  uint32_t stored_ = 0;
  uint32_t requests_ = 0;  // number of the latest request
  uint32_t served_ = 0;    // requests up to this one are done
  bool uploaded_ = false;
};

}  // namespace update
