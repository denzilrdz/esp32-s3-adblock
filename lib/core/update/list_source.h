#pragma once
// Whether the live blocklist follows the list URL (scheduled updates) or is a file
// uploaded on the dashboard (kept until the user goes back to the URL). ARCHITECTURE.md
// §6.3 has the event table.
//
// Order: requests for the URL's list ("Update now", a different URL) are numbered. A
// download serves the requests made before it started, an upload replaces those made
// before its file had arrived; a later request stays pending and wins. The caller takes
// ticket() at that moment (updates are locked out from the first byte of an upload on).
//
// NVS holds one 64-bit value under kKey, so a restart never sees half a change. High half:
// missing or 0 = URL, 1 = uploaded (low half: CRC of that list), 2 = URL with a requested
// download that hasn't succeeded yet (low half: when an uploaded list was left, unix
// seconds, 0 = it wasn't or unknown). "Uploaded" counts only while the list with that CRC
// is live: a list that something else installed (older firmware after a downgrade, a
// download whose NVS write failed) follows the URL.
//
// Not thread-safe: BlocklistManager calls it under its stateMutex_.

#include <cstdint>

#include "hal/clock.h"
#include "hal/kv_store.h"

namespace update {

enum class ListSource : uint8_t { kUrl, kUploaded };

const char* listSourceName(ListSource s);  // "url", "uploaded"

class ListSourceState {
 public:
  static constexpr const char* kKey = "bl_src";

  ListSourceState(hal::IKeyValueStore& kv, const hal::IClock& clock) : kv_(kv), clock_(clock) {}

  // CRC of the list serving lookups (0 = none), whenever it changes. At boot before begin().
  void setLiveCrc(uint32_t crc) { liveCrc_ = crc; }
  // Boot, only if the storage can be read: until then nothing below changes anything or is saved,
  // so that an uploaded list is still known once the storage is back.
  // Without a loaded list an upload can't be kept: back to the URL and download.
  bool begin(bool listLoaded);

  ListSource source() const { return uploaded_ ? ListSource::kUploaded : ListSource::kUrl; }
  bool uploaded() const { return uploaded_; }
  bool requested() const { return requests_ != served_; }  // a download should start now
  uint32_t ticket() const { return requests_; }

  // A download is running or about to start: from requestUpdate() or downloadStarted() to
  // downloadFinished(). Not while waiting for an hourly retry.
  bool downloading() const { return running_ || requested(); }
  // Returns the ticket for downloadFinished(), which must follow on every way out.
  uint32_t downloadStarted() {
    running_ = true;
    return requests_;
  }

  // When the user left an uploaded list, until the URL's list has arrived; otherwise 0.
  int64_t leftUploadAt() const { return leftUploadAt_; }

  // begin() and the four calls below return false if NVS couldn't be written (the change
  // then lasts until the next restart). This one: back to the URL at once, and download.
  bool requestUpdate();
  // `ticket` from downloadStarted(). After a failure the scheduler retries.
  bool downloadFinished(uint32_t ticket, bool ok);
  // `ticket` from when the file had arrived; setLiveCrc() has its CRC. Not called for a failed upload.
  bool uploadInstalled(uint32_t ticket);
  // After setLiveCrc(), once something else may have changed the live list for good (the
  // repair before an upload, the backup after a failed one): "uploaded" ends if its list
  // isn't live any more. Not mid-swap, when no list is live for a moment.
  bool liveListChecked();

 private:
  bool store(uint32_t state, uint32_t detail = 0);

  hal::IKeyValueStore& kv_;
  const hal::IClock& clock_;
  int64_t stored_ = 0;
  uint32_t leftUploadAt_ = 0;
  uint32_t liveCrc_ = 0;
  uint32_t uploadedCrc_ = 0;  // while uploaded_
  uint32_t requests_ = 0;     // number of the latest request
  uint32_t served_ = 0;       // requests up to this one are done
  bool begun_ = false;
  bool uploaded_ = false;
  bool running_ = false;
};

}  // namespace update
