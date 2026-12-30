#pragma once
// Services that a profile can block as a whole ("YouTube"). A table in flash: names, each with
// the services it belongs to. A name covers its subdomains, like a rule.
//
// Names: https://github.com/v2fly/domain-list-community (MIT licence), commit eb1a975 of
// 2026-12-30, checked by hand on kServicesChecked and cut down to what the apps and sites of the
// service need. Names that other services use too are left out (notes in services.cpp), so a
// blocked service may still show a part of itself.

#include <cstddef>
#include <cstdint>

namespace family {

constexpr const char* kServicesChecked = "2026-12-31";

// The order is internal: files and the API use the ids. At most 32.
enum class Service : uint8_t {
  kYoutube,
  kTiktok,
  kInstagram,
  kThreads,
  kFacebook,
  kWhatsapp,
  kSnapchat,
  kX,
  kReddit,
  kDiscord,
  kTwitch,
  kNetflix,
  kDisney,
  kPrimeVideo,
  kSpotify,
  kRoblox,
  kMinecraft,
  kEpic,
  kSteam,
  kPlaystation,
  kXbox,
  kTelegram,
  kAi,
  kCount
};
constexpr size_t kServiceCount = static_cast<size_t>(Service::kCount);
constexpr uint32_t bit(Service s) {
  return 1u << static_cast<unsigned>(s);
}
constexpr uint32_t kAllServices = (1u << kServiceCount) - 1;

const char* serviceId(size_t i);              // "youtube"; i < kServiceCount
const char* serviceName(size_t i);            // "YouTube"
int serviceById(const char* id, size_t len);  // -1: unknown
constexpr size_t kMaxServiceId = 16;          // longest id, without the NUL

// Follows a name from its full form up to its parents and says whether a service in `blocked`
// covers it. The most specific entry counts, whatever its parents say: one without a service is an
// exception (Google's sign-in is on accounts.youtube.com), one of several services needs all of them
// blocked.
class ServiceWalk {
 public:
  explicit ServiceWalk(uint32_t blocked) : blocked_(blocked), done_(blocked == 0) {}
  // The hash of the name or its next parent (blocklist::forEachCandidate). True: it is blocked.
  bool see(uint64_t hash);
  uint32_t services() const { return found_; }  // of the entry that decided

 private:
  uint32_t blocked_, found_ = 0;
  bool done_;
};

size_t serviceNames();  // entries in the table, for the tests

}  // namespace family
