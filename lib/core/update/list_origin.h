#pragma once
// Which URL the blocklist that serves lookups was downloaded from. Not the same as the URL
// setting: after a failed change of list that is already the new one, while the old list
// goes on. ARCHITECTURE.md §6.3.
//
// NVS holds one value under kKey, the list's CRC and the URL, written after a download is
// installed. It counts only while the list with that CRC is live, so it needs no care around
// a swap: a restored backup has its old URL again, and a list that something else installed
// (power cut before the write, older firmware) has none.
//
// Not thread-safe: BlocklistManager calls it under its stateMutex_.

#include <cstdint>

#include "config/backup.h"
#include "hal/kv_store.h"

namespace update {

class ListOrigin {
 public:
  static constexpr const char* kKey = "bl_from";

  explicit ListOrigin(hal::IKeyValueStore& kv) : kv_(kv) {}

  void begin();  // boot
  // CRC of the list serving lookups (0 = none), whenever it changes.
  void setLiveCrc(uint32_t crc) { liveCrc_ = crc; }

  // "" = unknown, or an uploaded list.
  const char* url() const { return liveCrc_ && liveCrc_ == crc_ ? url_ : ""; }

  // Both return false if NVS couldn't be written; url() is right until the next restart then.
  bool downloaded(const char* url);  // the live list is the one at `url` ("updated" or "unchanged")
  bool uploaded();                   // the live list is a file

 private:
  hal::IKeyValueStore& kv_;
  uint32_t liveCrc_ = 0;
  uint32_t crc_ = 0;  // of the list that url_ belongs to
  bool saved_ = true;
  char url_[config::kMaxBlocklistUrl + 1] = {0};
};

}  // namespace update
