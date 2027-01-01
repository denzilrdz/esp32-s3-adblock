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
    eraseFile(kFileWaitMs);
  }
  saved_ = cleared_ = t_->revision();
  askAtMs_ = clock_.monotonicMs() + kAskEveryMs;
  on_ = inbox_.open = on;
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
  if (!on) {
    inbox_.open = false;
    on_ = false;
    eraseFile_ = true;
    {
      Guard g(lock_);
      t_->clear();
      cleared_ = t_->revision();
      offs_++;
    }
    eraseFile(kFileWaitMs);
    return;
  }
  on_ = true;
  inbox_.open = true;
}

bool DeviceFinder::find(const DeviceKey& who, FoundView& out) {
  if (!t_ || !who.hasMac || who.shared) return false;
  Guard g(lock_);
  const FoundDevice* d = t_->find(who.mac);
  if (!d) return false;
  out.type = d->type;
  memcpy(out.name, d->name, sizeof(out.name));
  return true;
}

bool DeviceFinder::eraseFile(uint32_t waitMs) {
  if (!fileLock_.tryLock(waitMs)) return true;
  const bool ok = !eraseFile_ || file_.erase();
  if (ok && eraseFile_) {
    eraseFile_ = false;
    Guard g(lock_);
    saved_ = cleared_;
  }
  fileLock_.unlock();
  return ok;
}

void DeviceFinder::dropPackets() {
  Packet p;
  while (inbox_.dhcp.front(p)) inbox_.dhcp.pop();
  while (inbox_.mdns.front(p)) inbox_.mdns.pop();
}

void DeviceFinder::tick() {
  if (!t_) return;
  const uint64_t now = clock_.monotonicMs();
  uint32_t offs;
  {
    Guard g(lock_);
    offs = offs_;
  }
  if (offs != seenOffs_) {
    seenOffs_ = offs;
    answersUntilMs_ = 0;
    dropPackets();
  }
  if (eraseFile_ && now >= eraseAtMs_ && !eraseFile(0)) {
    log_.log(LogLevel::kWarn, kTag, "cannot delete the names that were found; trying again");
    eraseAtMs_ = now + 60000;
  }
  const bool on = on_;
  lan_.listen(on);
  if (!on) return dropPackets();
  receive(now);
  if (now >= markAtMs_) {
    markAtMs_ = now + kMarkEveryMs;
    markClients();
  }
  if (now >= askAtMs_) ask(now);
  if (now < saveAtMs_ || !fileLock_.tryLock(0)) return;
  {
    Guard g(lock_);
    if (t_->revision() != saved_) saveAtMs_ = now + kSaveEveryMs;
  }
  save();
  fileLock_.unlock();
}

void DeviceFinder::saveNow() {
  if (!t_ || !fileLock_.tryLock(kFileWaitMs)) return;
  save();
  fileLock_.unlock();
}

// Whether a device with this MAC has used the DNS service since the start, and is the only one behind it.
bool DeviceFinder::knownClient(const uint8_t* mac) {
  SeenDevice d;
  for (size_t i = 0; devices_.seen(i, d); i++)
    if (d.key.hasMac && memcmp(d.key.mac, mac, 6) == 0) return !d.key.shared;
  return false;
}

void DeviceFinder::learn(const Hint& hint, bool client) {
  Guard g(lock_);
  if (offs_ == seenOffs_) t_->learn(hint, client);  // else: heard before it was switched off
}

void DeviceFinder::receive(uint64_t now) {
  Packet p;
  Hint h;
  for (size_t i = 0; i < kBatch && inbox_.dhcp.front(p); i++, inbox_.dhcp.pop())
    if (parseDhcpRequest(p.data, p.len, h)) learn(h, knownClient(h.mac));
  for (size_t i = 0; i < kBatch && inbox_.mdns.front(p); i++, inbox_.mdns.pop()) {
    DeviceKey who;
    // The address may have a new owner that never asked us for a name, so the MAC must fit too. Several
    // devices behind one MAC: nobody can tell which one it was.
    if (now >= answersUntilMs_ || devices_.whoIs(p.from, who) == DeviceStore::Known::kUnseen || !who.hasMac ||
        who.shared || memcmp(p.mac, who.mac, sizeof(p.mac)) != 0 ||
        !parseMdnsReply(p.data, p.len, service_, id_, p.from, h))
      continue;
    memcpy(h.mac, who.mac, sizeof(h.mac));
    learn(h, true);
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

void DeviceFinder::save() {
  if (!on_) return;
  {
    Guard g(lock_);
    if (t_->revision() == saved_) return;
  }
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
