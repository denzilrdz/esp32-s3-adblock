#pragma once
// What the owner may type about a device: its name and type. And MAC and IPv4 addresses as text.

#include <cstddef>
#include <cstdint>

namespace clients {

constexpr size_t kMaxNameChars = 32;
constexpr size_t kMaxNameBytes = 4 * kMaxNameChars;  // UTF-8

// Checks a name: valid UTF-8, at most kMaxNameChars characters (code points), no control
// characters or line breaks (also those above ASCII: U+0080 to U+009F, U+2028, U+2029), no
// zero-width characters or changes of the writing direction, and at least one character that can be
// seen. U+200C and U+200D are allowed: Persian and others are written with them, and emoji. Names can
// still look alike; the page compares them and shows the address too. Spaces around it are cut
// off. `out` (kMaxNameBytes + 1) may be empty: no name. False: `out` means nothing.
bool parseDeviceName(const char* text, size_t len, char* out, size_t& outLen);
// The same for a name that was saved before, also in a settings file: older firmware allowed what
// can't be seen, so it is left out instead of refused. Nothing visible left: an empty name.
bool parseSavedDeviceName(const char* text, size_t len, char* out, size_t& outLen);

enum class DeviceType : uint8_t {
  kNone,
  kPhone,
  kTablet,
  kLaptop,
  kTv,
  kSpeaker,
  kConsole,
  kCamera,
  kPrinter,
  kWatch,
  kOther,
  kSmart,  // smart home, IoT
};
const char* deviceTypeName(DeviceType t);  // "" for kNone
bool parseDeviceType(const char* text, size_t len, DeviceType& out);

constexpr size_t kMacText = 18;                       // with the final NUL
void formatMac(const uint8_t* mac, char (&out)[18]);  // "aa:bb:cc:dd:ee:ff"
// The same form, capitals too. Not 00:00:00:00:00:00 and no group address: no device has one.
bool parseMac(const char* text, size_t len, uint8_t (&out)[6]);

constexpr size_t kIpText = 16;
void formatIp(uint32_t ip, char (&out)[16]);                // network byte order
bool parseIp(const char* text, size_t len, uint32_t& out);  // no leading or trailing spaces

}  // namespace clients
