#pragma once
// The follower's one connection to its main board: plain TCP to port 80 of an address in this network
// (follow/exchange.h checks which). Maintenance task only.

#include "hal/link.h"

namespace platform {

class LanLink final : public hal::ILink {
 public:
  ~LanLink() override { close(); }
  bool resolve(const char* name, uint32_t& ip) override;
  bool open(uint32_t ip) override;
  int write(const char* data, size_t len) override;
  int read(char* data, size_t cap) override;
  void close() override;

 private:
  int fd_ = -1;
};

}  // namespace platform
