#pragma once
// DNS rewrites on the device (ARCHITECTURE.md §5.7): rules::RewriteStore in PSRAM with its
// locks. resolve() runs in the DNS tasks (short lock, no allocation), tick() in the maintenance
// task, the rest in the web task.

#include <Arduino.h>

#include <vector>

#include "platform/psram.h"
#include "platform/rtos.h"
#include "platform/watchdog.h"
#include "rules/rewrite_store.h"

namespace app {

class RewriteManager {
 public:
  RewriteManager(hal::IFileSystem& fs, const hal::IClock& clock, hal::ILogger& log)
      : store_(fs, platform::flashPacing(clock), platform::kLargeMemory, tableLock_, log, clock) {}

  bool begin() {
    platform::LongLockGuard file(fileLock_);
    return store_.begin();
  }

  bool resolve(const dns::Query& q, dns::RewriteAnswer& out) { return store_.resolve(q, out); }
  bool explain(const dns::Query& q, dns::RewriteAnswer& out, char* rule, size_t cap) {
    return store_.explain(q, out, rule, cap);
  }
  bool incomplete() const { return store_.incomplete(); }
  std::vector<rules::RewriteView> list() {
    std::vector<rules::RewriteView> v(store_.count());  // only this task adds entries
    v.resize(store_.list(v.data(), v.size()));
    return v;
  }

  rules::RewriteStatus add(const String& domain, const String& target, uint32_t minutes, bool& writeFailed) {
    platform::LongLockGuard file(fileLock_);
    return store_.add(domain.c_str(), target.c_str(), minutes, writeFailed);
  }
  rules::RewriteStatus remove(const String& domain, const String& target, bool& writeFailed) {
    platform::LongLockGuard file(fileLock_);
    return store_.remove(domain.c_str(), target.c_str(), writeFailed);
  }
  bool permanentAt(const String& domain, const String& target) const {
    return store_.permanentAt(domain.c_str(), target.c_str());
  }
  rules::RewriteTablePtr permanent(bool& noMemory) {
    platform::LongLockGuard file(fileLock_);
    return store_.permanent(noMemory);
  }
  bool replacePermanent(const rules::RewriteTable& next, size_t& dropped, bool& noMemory) {
    platform::LongLockGuard file(fileLock_);
    return store_.replacePermanent(next, dropped, noMemory);
  }
  rules::RewriteStore::StartAgain startAgain() {
    platform::LongLockGuard file(fileLock_);
    return store_.startAgain();
  }

  // The web task may be saving, at idle priority: a watched task never waits for it. The next
  // tick saves what is still unsaved then.
  void tick() {
    store_.tickTimes();
    platform::TryLockGuard file(fileLock_);
    if (file) store_.saveChanges();
  }

 private:
  platform::HalLock tableLock_;
  platform::LongLock fileLock_;
  rules::RewriteStore store_;
};

}  // namespace app
