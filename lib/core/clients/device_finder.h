#pragma once
// Finds names and types of devices by itself (setting "find_names", ARCHITECTURE.md §5.9): listens to
// the DHCP requests of devices that join, and asks for one mDNS service per minute. Nothing leaves the
// home network. For showing only: no rule, ban, profile, file of the owner or number depends on it.
//
// tick() belongs to one task and may miss calls for minutes (a list download): packets are dropped
// then. find() and setOn() are for the web task. The DNS tasks never come here. `lock` is held for
// short times only, never while a file is written.

#include <atomic>

#include "clients/device_store.h"
#include "clients/found_devices.h"
#include "clients/packet_queue.h"
#include "hal/lan_listener.h"
#include "hal/random.h"

namespace clients {

// From the network's thread. A larger packet is dropped whole.
struct LanInbox {
  PacketQueue<8, 1024> dhcp;
  PacketQueue<8, 1472> mdns;
};

struct FoundView {
  DeviceType type = DeviceType::kNone;
  char name[kMaxNameBytes + 1] = {0};
};

class DeviceFinder {
 public:
  static constexpr uint32_t kSaveEveryMs = 60 * 60 * 1000;
  static constexpr uint32_t kFirstSaveMs = 5 * 60 * 1000;
  static constexpr uint32_t kAskEveryMs = 60 * 1000;
  static constexpr uint32_t kAnswerMs = 3000;
  static constexpr uint32_t kMarkEveryMs = 2000;
  static constexpr size_t kBatch = 4;  // packets of each kind per tick()

  DeviceFinder(LanInbox& inbox, hal::ILanListener& lan, DeviceStore& devices, hal::IFileSystem& fs,
               util::Pacing pacing, util::Memory memory, hal::ILock& lock, hal::IRandom& random,
               hal::ILogger& log, const hal::IClock& clock)
      : inbox_(inbox),
        lan_(lan),
        devices_(devices),
        memory_(memory),
        lock_(lock),
        random_(random),
        log_(log),
        clock_(clock),
        file_(fs, "/found.txt", pacing) {}
  ~DeviceFinder();
  DeviceFinder(const DeviceFinder&) = delete;
  DeviceFinder& operator=(const DeviceFinder&) = delete;

  // Boot. False: no memory, nothing is ever found.
  bool begin(bool on);
  // Off: at once nothing is shown any more, and the next tick() deletes what was found, also if it is on
  // again by then. One task only.
  void setOn(bool on);
  void tick();

  // What was found about the device. False: nothing.
  bool find(const DeviceKey& who, FoundView& out);

 private:
  void load();
  void forget();
  void receive(uint64_t nowMs);
  void ask(uint64_t nowMs);
  void markClients();
  void save(uint64_t nowMs);

  LanInbox& inbox_;
  hal::ILanListener& lan_;
  DeviceStore& devices_;
  util::Memory memory_;
  hal::ILock& lock_;
  hal::IRandom& random_;
  hal::ILogger& log_;
  const hal::IClock& clock_;
  util::SafeFile file_;
  FoundDevices* t_ = nullptr;  // from memory_, set once in begin(); its content: lock_

  std::atomic<bool> on_{false};
  std::atomic<uint32_t> offs_{0};   // how often it was switched off; written by setOn()
  std::atomic<uint32_t> wiped_{0};  // up to which of these the table was emptied; written by tick()
  // tick() only.
  bool eraseFile_ = false;
  uint32_t saved_ = 0;  // revision
  uint64_t saveAtMs_ = 0, markAtMs_ = 0, askAtMs_ = 0, answersUntilMs_ = 0;
  size_t service_ = 0;
  uint16_t id_ = 0;
};

}  // namespace clients
