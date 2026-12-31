#include "clients/device_finder.h"

#include <cstring>
#include <mutex>
#include <new>

namespace clients {

using hal::LogLevel;
using Guard = std::lock_guard<hal::ILock>;

namespace {
constexpr const char* kTag = "found";
}

DeviceFinder::~DeviceFinder() {
  if (!t_) return;
  t_->~FoundDevices();
  memory_.release(t_);
}

bool DeviceFinder::begin(bool on) {
  void* p = memory_.alloc ? memory_.alloc(sizeof(FoundDevices)) : nullptr;
  if (!p) {
    log_.log(LogLevel::kWarn, kTag, "no memory to find names of devices");
    return false;
  }
  t_ = new (p) FoundDevices();
  if (on) {
    load();
    saveAtMs_ = clock_.monotonicMs() + kFirstSaveMs;
  } else {
    eraseFile_ = true;  // switched off just before a power cut
  }
  saved_ = t_->revision();
  askAtMs_ = clock_.monotonicMs() + kAskEveryMs;
  on_ = on;
  return true;
}

// Whatever is wrong with the file: these are only claims, and the devices make them again.
void DeviceFinder::load() {
  util::TextBlock text(memory_);
  file_.load([&](const char* p, size_t n) {
    return n <= FoundDevices::kMaxText - text.size() && text.reserve(FoundDevices::kMaxText) &&
           text.append(p, n);
  });
  if (text.size()) t_->parse(text.data(), text.size());
}

void DeviceFinder::setOn(bool on) {
  if (!t_ || on == on_) return;
  if (!on) offs_ = offs_ + 1;
  on_ = on;
}

bool DeviceFinder::find(const DeviceKey& who, FoundView& out) {
  if (!t_ || !who.hasMac || who.shared || !on_ || wiped_ != offs_) return false;
  Guard g(lock_);
  const FoundDevice* d = t_->find(who.mac);
  if (!d) return false;
  out.type = d->type;
  memcpy(out.name, d->name, sizeof(out.name));
  return true;
}

void DeviceFinder::forget() {
  const uint32_t offs = offs_;
  if (wiped_ != offs) {
    {
      Guard g(lock_);
      t_->clear();
      saved_ = t_->revision();
    }
    eraseFile_ = true;
    saveAtMs_ = answersUntilMs_ = 0;
    wiped_ = offs;
    Packet p;
    while (inbox_.dhcp.front(p)) inbox_.dhcp.pop();
    while (inbox_.mdns.front(p)) inbox_.mdns.pop();
  }
  const uint64_t now = clock_.monotonicMs();
  if (!eraseFile_ || now < saveAtMs_) return;
  eraseFile_ = !file_.erase();
  if (!eraseFile_) return;
  log_.log(LogLevel::kWarn, kTag, "cannot delete the names that were found; trying again");
  saveAtMs_ = now + 60000;
}

void DeviceFinder::tick() {
  if (!t_) return;
  forget();
  const bool on = on_;
  lan_.listen(on);
  if (!on) {
    Packet p;  // of just before
    if (inbox_.dhcp.front(p)) inbox_.dhcp.pop();
    if (inbox_.mdns.front(p)) inbox_.mdns.pop();
    return;
  }
  const uint64_t now = clock_.monotonicMs();
  receive(now);
  if (now >= markAtMs_) {
    markAtMs_ = now + kMarkEveryMs;
    markClients();
  }
  if (now >= askAtMs_) ask(now);
  if (now >= saveAtMs_ && !eraseFile_) save(now);
}

void DeviceFinder::receive(uint64_t now) {
  Packet p;
  Hint h;
  for (size_t i = 0; i < kBatch && inbox_.dhcp.front(p); i++, inbox_.dhcp.pop()) {
    if (!parseDhcpRequest(p.data, p.len, h)) continue;
    Guard g(lock_);
    t_->learn(h, false);
  }
  for (size_t i = 0; i < kBatch && inbox_.mdns.front(p); i++, inbox_.mdns.pop()) {
    DeviceKey who;
    // Several devices behind one MAC: nobody can tell which one it was.
    if (now >= answersUntilMs_ || devices_.whoIs(p.from, who) == DeviceStore::Known::kUnseen || !who.hasMac ||
        who.shared || !parseMdnsReply(p.data, p.len, service_, id_, p.from, h))
      continue;
    memcpy(h.mac, who.mac, sizeof(h.mac));
    Guard g(lock_);
    t_->learn(h, true);
  }
}

void DeviceFinder::ask(uint64_t now) {
  askAtMs_ = now + kAskEveryMs;
  answersUntilMs_ = now + kAnswerMs;
  service_ = (service_ + 1) % mdnsServiceCount();
  id_ = random_.next16();
  uint8_t msg[kMdnsQuestionBytes];
  const size_t n = buildMdnsQuestion(service_, id_, msg, sizeof(msg));
  if (n) lan_.ask(msg, n);  // if it can't now: in its next turn
}

void DeviceFinder::markClients() {
  {
    Guard g(lock_);
    if (t_->allClients()) return;
  }
  SeenDevice d;
  for (size_t i = 0; devices_.seen(i, d); i++) {
    if (!d.key.hasMac || d.key.shared) continue;
    Guard g(lock_);
    t_->markClient(d.key.mac);
  }
}

void DeviceFinder::save(uint64_t now) {
  {
    Guard g(lock_);
    if (t_->revision() == saved_) return;
  }
  saveAtMs_ = now + kSaveEveryMs;
  void* const buf = memory_.alloc(FoundDevices::kMaxText);
  if (!buf) return;
  char* const text = static_cast<char*>(buf);
  uint32_t revision;
  size_t n;
  {
    Guard g(lock_);
    revision = t_->revision();
    n = t_->serialize(text, FoundDevices::kMaxText);
  }
  if (file_.save(text, n, util::SaveMode::kReplace))
    saved_ = revision;
  else
    log_.log(LogLevel::kWarn, kTag, "names that were found are not saved: storage is full or failing");
  memory_.release(buf);
}

}  // namespace clients
