#pragma once
// Finds names and types of devices by itself (setting "find_names", ARCHITECTURE.md §5.9): listens to
// the DHCP requests of devices that join, and asks for one mDNS service per minute. Nothing leaves the
// home network. For showing only: no rule, ban, profile, file of the owner or number depends on it.
//
// tick() belongs to one task and may miss calls for minutes (a list download): packets are dropped
// then. find() and setOn() are for the web task. The DNS tasks never come here. `lock` is held for
// short times only, never while a file is written: that is `fileLock`, as both tasks do it.

#include <atomic>

#include "clients/device_store.h"
#include "clients/found_devices.h"
#include "clients/packet_queue.h"
#include "hal/lan_listener.h"
#include "hal/random.h"

namespace clients {

// From the network's thread. A larger packet is dropped whole.
struct LanInbox {
  std::atomic<bool> open{false};  // else nothing is put in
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
  static constexpr uint32_t kFileWaitMs = 2000;
  static constexpr size_t kBatch = 4;  // packets of each kind per tick()

  DeviceFinder(LanInbox& inbox, hal::ILanListener& lan, DeviceStore& devices, hal::IFileSystem& fs,
               util::Pacing pacing, util::Memory memory, hal::ILock& lock, hal::ITryLock& fileLock,
               hal::IRandom& random, hal::ILogger& log, const hal::IClock& clock)
      : inbox_(inbox),
        lan_(lan),
        devices_(devices),
        memory_(memory),
        lock_(lock),
        fileLock_(fileLock),
        random_(random),
        log_(log),
        clock_(clock),
        file_(fs, "/found.txt", pacing) {}
  ~DeviceFinder();
  DeviceFinder(const DeviceFinder&) = delete;
  DeviceFinder& operator=(const DeviceFinder&) = delete;

  // Boot. False: no memory, nothing is ever found.
  bool begin(bool on);
  // Off: from now on no packet is taken, and what was found is deleted, the file too. If that one can't be
  // deleted now, tick() tries again. One task only. May take a second.
  void setOn(bool on);
  void tick();
  // Before a planned restart. May take a second.
  void saveNow();

  // What was found about the device. False: nothing.
  bool find(const DeviceKey& who, FoundView& out);

 private:
  void load();
  bool eraseFile(uint32_t waitMs);  // false: it failed. True also if the other task has it
  bool knownClient(const uint8_t* mac);
  void learn(const Hint& hint, bool client);
  void dropPackets();
  void receive(uint64_t nowMs);
  void ask(uint64_t nowMs);
  void markClients();
  void save();  // with fileLock_

  LanInbox& inbox_;
  hal::ILanListener& lan_;
  DeviceStore& devices_;
  util::Memory memory_;
  hal::ILock& lock_;
  hal::ITryLock& fileLock_;
  hal::IRandom& random_;
  hal::ILogger& log_;
  const hal::IClock& clock_;
  util::SafeFile file_;
  FoundDevices* t_ = nullptr;  // from memory_, set once in begin(); its content: lock_

  std::atomic<bool> on_{false};
  std::atomic<bool> eraseFile_{false};  // still to be done
  uint32_t offs_ = 0;                   // how often it was switched off; lock_
  uint32_t cleared_ = 0;                // revision after the last clear(); lock_
  uint32_t saved_ = 0;                  // revision; fileLock_
  // tick() only.
  uint32_t seenOffs_ = 0;  // packets from before are dropped
  uint64_t eraseAtMs_ = 0;
  uint64_t saveAtMs_ = 0, markAtMs_ = 0, askAtMs_ = 0, answersUntilMs_ = 0;
  size_t service_ = 0;
  uint16_t id_ = 0;
};

}  // namespace clients
