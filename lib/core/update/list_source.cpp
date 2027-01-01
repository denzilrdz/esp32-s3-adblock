#include "update/list_source.h"

namespace update {

namespace {

constexpr uint32_t kStoredUrl = 0;
constexpr uint32_t kStoredUploaded = 1;
constexpr uint32_t kStoredUrlRequested = 2;

}  // namespace

const char* listSourceName(ListSource s) {
  return s == ListSource::kUploaded ? "uploaded" : "url";
}

bool ListSourceState::begin(bool listLoaded) {
  begun_ = true;
  int64_t v = 0;
  if (kv_.getI64(kKey, v)) stored_ = v;
  const uint32_t state = static_cast<uint32_t>(static_cast<uint64_t>(stored_) >> 32);
  const uint32_t detail = static_cast<uint32_t>(stored_);
  if (state == kStoredUrlRequested) leftUploadAt_ = detail;
  if (!listLoaded || state == kStoredUrlRequested) return requestUpdate();
  if (state != kStoredUploaded) return true;
  uploaded_ = true;
  uploadedCrc_ = detail;
  return liveListChecked();
}

bool ListSourceState::liveListChecked() {
  if (!uploaded_ || uploadedCrc_ == liveCrc_) return true;
  uploaded_ = false;
  return store(kStoredUrl);  // another list is live: the normal schedule
}

bool ListSourceState::requestUpdate() {
  if (!begun_) return false;
  if (uploaded_) leftUploadAt_ = clock_.wallClockSynced() ? static_cast<uint32_t>(clock_.unixTime()) : 0;
  uploaded_ = false;
  requests_++;
  return store(kStoredUrlRequested, leftUploadAt_);
}

bool ListSourceState::downloadFinished(uint32_t ticket, bool ok) {
  running_ = false;
  if (!begun_) return false;
  served_ = ticket;
  // After a failure a stored request stays, so that a restart downloads again.
  if (!ok || requested()) return true;
  leftUploadAt_ = 0;
  return store(kStoredUrl);
}

bool ListSourceState::uploadInstalled(uint32_t ticket) {
  if (!begun_) return false;
  served_ = ticket;
  if (requested()) return store(kStoredUrlRequested, leftUploadAt_);  // newer than the file
  uploaded_ = true;
  uploadedCrc_ = liveCrc_;
  leftUploadAt_ = 0;
  return store(kStoredUploaded, uploadedCrc_);
}

bool ListSourceState::store(uint32_t state, uint32_t detail) {
  const int64_t value = static_cast<int64_t>(static_cast<uint64_t>(state) << 32 | detail);
  if (stored_ == value) return true;
  if (!kv_.setI64(kKey, value)) return false;
  stored_ = value;
  return true;
}

}  // namespace update
