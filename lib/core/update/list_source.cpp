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

void ListSourceState::begin(bool listLoaded) {
  uint32_t v = kStoredUrl;
  if (kv_.getU32(kKey, v)) stored_ = v;
  uploaded_ = stored_ == kStoredUploaded;
  if (!listLoaded || stored_ == kStoredUrlRequested) requestUpdate();
}

bool ListSourceState::requestUpdate() {
  uploaded_ = false;
  requests_++;
  return store(kStoredUrlRequested);
}

bool ListSourceState::downloadFinished(uint32_t ticket, bool ok) {
  served_ = ticket;
  // After a failure a stored request stays, so that a restart downloads again.
  return !ok || requested() || store(kStoredUrl);
}

bool ListSourceState::uploadInstalled(uint32_t ticket) {
  served_ = ticket;
  if (requested()) return store(kStoredUrlRequested);  // newer than the file
  uploaded_ = true;
  return store(kStoredUploaded);
}

bool ListSourceState::store(uint32_t value) {
  if (stored_ == value) return true;
  if (!kv_.setU32(kKey, value)) return false;
  stored_ = value;
  return true;
}

}  // namespace update
