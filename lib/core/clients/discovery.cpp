#include "clients/discovery.h"

#include <cstring>

#include "dns/message.h"
#include "dns/name.h"
#include "util/bytes.h"

namespace clients {

namespace {

char lower(char c) {
  return static_cast<char>(dns::asciiLower(static_cast<uint8_t>(c)));
}
bool isDigit(char c) {
  return c >= '0' && c <= '9';
}
bool isLetter(char c) {
  return lower(c) >= 'a' && lower(c) <= 'z';
}
bool isAlnum(char c) {
  return isDigit(c) || isLetter(c);
}
bool isHex(char c) {
  return isDigit(c) || (lower(c) >= 'a' && lower(c) <= 'f');
}
// Part of a character outside ASCII.
bool isHigh(char c) {
  return static_cast<uint8_t>(c) >= 0x80;
}

bool sameText(const char* a, const char* b, size_t n) {
  for (size_t i = 0; i < n; i++)
    if (lower(a[i]) != lower(b[i])) return false;
  return true;
}

bool startsWith(const char* text, size_t len, const char* with) {
  const size_t n = strlen(with);
  return n <= len && sameText(text, with, n);
}

bool contains(const char* text, size_t len, const char* part) {
  const size_t n = strlen(part);
  for (size_t i = 0; i + n <= len; i++)
    if (sameText(text + i, part, n)) return true;
  return false;
}

// The letter outside ASCII that text[i] is part of is a Latin one, such as an umlaut (U+00C0 to U+024F).
// Signs such as a curly apostrophe are none, and Chinese is written next to "TV" without a space.
bool isLatin(const char* text, size_t i) {
  while (i && (static_cast<uint8_t>(text[i]) & 0xC0) == 0x80) i--;
  const uint8_t c = static_cast<uint8_t>(text[i]);
  return c >= 0xC3 && c <= 0xC9;
}

// Does a word begin or end between text[i - 1] and text[i]? "LivingRoomTV55" has four words.
bool wordEdge(const char* text, size_t len, size_t i) {
  if (i == 0 || i == len) return true;
  const char a = text[i - 1], b = text[i];
  const bool latinA = isHigh(a) && isLatin(text, i - 1), latinB = isHigh(b) && isLatin(text, i);
  if ((!isAlnum(a) && !latinA) || (!isAlnum(b) && !latinB)) return true;
  const bool upper = b >= 'A' && b <= 'Z';
  if (latinA || latinB) return latinA && upper;
  return (a >= 'a' && a <= 'z' && upper) || isDigit(a) != isDigit(b);
}

// A row of kWords at text[i]: a space in it also stands for "-" or "_", and a "#" at its end for the rest
// of the word being a number of 6 or more hexadecimal digits, as printers call themselves.
bool wordAt(const char* text, size_t len, size_t i, const char* word) {
  if (!wordEdge(text, len, i)) return false;
  for (; *word && *word != '#'; word++, i++) {
    if (i == len) return false;
    const bool gap = *word == ' ' && (text[i] == '-' || text[i] == '_');
    if (!gap && lower(text[i]) != *word) return false;
  }
  if (!*word) return wordEdge(text, len, i);
  size_t digits = 0;
  for (; i < len && isHex(text[i]); i++) digits++;
  return digits >= 6 && (i == len || (!isAlnum(text[i]) && !isHigh(text[i])));
}

bool hasWord(const char* text, size_t len, const char* word) {
  for (size_t i = 0; i < len; i++)
    if (wordAt(text, len, i, word)) return true;
  return false;
}

// The first row that fits wins: "Pixel Watch" is a watch, "ThinkPad" no pad. "switch" is
// missing on purpose: most of them switch a light. Smart home comes last, as every other type is more exact.
constexpr struct {
  const char* word;
  DeviceType type;
} kWords[] = {
    {"iphone", DeviceType::kPhone},
    {"ipad", DeviceType::kTablet},
    {"chromecast audio", DeviceType::kSpeaker},
    {"tv", DeviceType::kTv},
    {"appletv", DeviceType::kTv},
    {"smarttv", DeviceType::kTv},
    {"lgwebostv", DeviceType::kTv},
    {"lgtv", DeviceType::kTv},
    {"firetv", DeviceType::kTv},
    {"androidtv", DeviceType::kTv},
    {"googletv", DeviceType::kTv},
    {"bravia", DeviceType::kTv},
    {"chromecast", DeviceType::kTv},
    {"roku", DeviceType::kTv},
    {"firestick", DeviceType::kTv},
    {"mibox", DeviceType::kTv},
    {"tvbox", DeviceType::kTv},
    {"stb", DeviceType::kTv},
    {"watch", DeviceType::kWatch},
    {"playstation", DeviceType::kConsole},
    {"ps3", DeviceType::kConsole},
    {"ps4", DeviceType::kConsole},
    {"ps5", DeviceType::kConsole},
    {"xbox", DeviceType::kConsole},
    {"xboxone", DeviceType::kConsole},
    {"nintendo", DeviceType::kConsole},
    {"steamdeck", DeviceType::kConsole},
    {"printer", DeviceType::kPrinter},
    {"hp#", DeviceType::kPrinter},
    {"npi#", DeviceType::kPrinter},
    {"brw#", DeviceType::kPrinter},
    {"brn#", DeviceType::kPrinter},
    {"epson#", DeviceType::kPrinter},
    {"laserjet", DeviceType::kPrinter},
    {"officejet", DeviceType::kPrinter},
    {"deskjet", DeviceType::kPrinter},
    {"epson", DeviceType::kPrinter},
    {"canon", DeviceType::kPrinter},
    {"brother", DeviceType::kPrinter},
    {"kyocera", DeviceType::kPrinter},
    {"lexmark", DeviceType::kPrinter},
    {"camera", DeviceType::kCamera},
    {"cam", DeviceType::kCamera},
    {"webcam", DeviceType::kCamera},
    {"ipcam", DeviceType::kCamera},
    {"ipcamera", DeviceType::kCamera},
    {"reolink", DeviceType::kCamera},
    {"doorbell", DeviceType::kCamera},
    {"speaker", DeviceType::kSpeaker},
    {"soundbar", DeviceType::kSpeaker},
    {"homepod", DeviceType::kSpeaker},
    {"audioaccessory", DeviceType::kSpeaker},  // the model of a HomePod
    {"google home", DeviceType::kSpeaker},
    {"nest mini", DeviceType::kSpeaker},
    {"nest audio", DeviceType::kSpeaker},
    {"nest hub", DeviceType::kSpeaker},
    {"sonos", DeviceType::kSpeaker},
    {"echo", DeviceType::kSpeaker},
    {"macbook", DeviceType::kLaptop},
    {"mbp", DeviceType::kLaptop},
    {"galaxy book", DeviceType::kLaptop},
    {"imac", DeviceType::kLaptop},
    {"macmini", DeviceType::kLaptop},
    {"mac", DeviceType::kLaptop},
    {"laptop", DeviceType::kLaptop},
    {"notebook", DeviceType::kLaptop},
    {"desktop", DeviceType::kLaptop},
    {"pc", DeviceType::kLaptop},
    {"thinkpad", DeviceType::kLaptop},
    {"ideapad", DeviceType::kLaptop},
    {"chromebook", DeviceType::kLaptop},
    {"raspberrypi", DeviceType::kLaptop},
    {"raspberry", DeviceType::kLaptop},
    {"tablet", DeviceType::kTablet},
    {"tab", DeviceType::kTablet},
    {"pad", DeviceType::kTablet},
    {"phone", DeviceType::kPhone},
    {"galaxy", DeviceType::kPhone},
    {"pixel", DeviceType::kPhone},
    {"esp", DeviceType::kSmart},  // ESP_1A2B3C, esp32-1a2b3c
    {"espressif", DeviceType::kSmart},
    {"tasmota", DeviceType::kSmart},
    {"shelly", DeviceType::kSmart},
    {"shellyplug", DeviceType::kSmart},
    {"shellyplus", DeviceType::kSmart},
    {"shellypro", DeviceType::kSmart},
    {"shellyswitch", DeviceType::kSmart},
    {"tuya", DeviceType::kSmart},
    {"wled", DeviceType::kSmart},
    {"sonoff", DeviceType::kSmart},
    {"yeelight", DeviceType::kSmart},
    {"hue", DeviceType::kSmart},
    {"tapo", DeviceType::kSmart},
    {"kasa", DeviceType::kSmart},
    {"meross", DeviceType::kSmart},
};

// Option 60: how it begins, and what must be in it. dhcpcd names the processor. A computer stays one
// when it plays music (TypeFrom::kMusic); Android may also be a speaker.
constexpr struct {
  const char* begin;
  const char* part;
  DeviceType type;
  TypeFrom from;
} kClasses[] = {
    {"android-dhcp-", "", DeviceType::kPhone, TypeFrom::kClass},
    {"MSFT ", "xbox", DeviceType::kConsole, TypeFrom::kWord},
    {"MSFT ", "", DeviceType::kLaptop, TypeFrom::kWord},
    {"dhcpcd-", ":x86_64", DeviceType::kLaptop, TypeFrom::kWord},
    {"dhcpcd-", ":arm", DeviceType::kSmart, TypeFrom::kSmart},
    {"dhcpcd-", ":aarch64", DeviceType::kSmart, TypeFrom::kSmart},
    {"dhcpcd-", ":mips", DeviceType::kSmart, TypeFrom::kSmart},
    {"udhcp", "", DeviceType::kSmart, TypeFrom::kSmart},
};

// Smart home is the weakest guess wherever it comes from, except for a stronger source of the same.
void suggest(DeviceType type, TypeFrom from, Hint& out) {
  if (type == DeviceType::kSmart) from = TypeFrom::kSmart;
  if (from <= out.typeFrom) return;
  out.type = type;
  out.typeFrom = from;
}

// ---- names --------------------------------------------------------------------------------

constexpr const char* kNoNames[] = {"localhost", "unknown", "android", "none",
                                    "null",      "default", "linux",   "spotifyconnect"};

// What routers and mDNS put behind a name.
constexpr const char* kDomains[] = {".local",     ".localdomain", ".lan",      ".home",
                                    ".home.arpa", ".internal",    ".fritz.box"};

// Nothing a person would call it by: a word above, no letters at all, or a long number with or without
// "android" before it.
bool noName(const char* s, size_t len) {
  bool letters = false, hex = true;
  char word[16];
  size_t n = 0, digits = 0, all = 0;
  const size_t from = startsWith(s, len, "android") ? strlen("android") : 0;
  for (size_t i = 0; i < len; i++) {
    letters |= isLetter(s[i]) || isHigh(s[i]);
    if (!isAlnum(s[i]) && !isHigh(s[i])) continue;
    if (n < sizeof(word)) word[n++] = lower(s[i]);
    all++;
    if (i < from) continue;
    const bool digit = isHex(s[i]);
    hex &= digit;
    digits += digit;
  }
  if (!letters) return true;
  if (hex && digits >= (from ? 6u : 12u)) return true;
  for (const char* w : kNoNames)
    if (all == strlen(w) && all <= sizeof(word) && memcmp(word, w, all) == 0) return true;
  return false;
}

// The length of the first `chars` characters.
size_t cutAt(const char* s, size_t len, size_t chars) {
  size_t i = 0;
  for (; i < len; i++)
    if ((static_cast<uint8_t>(s[i]) & 0xC0) != 0x80 && chars-- == 0) break;
  return i;
}

void setName(const char* text, size_t len, bool host, uint8_t rank, Hint& out) {
  size_t n = 0;
  if (!cleanFoundName(text, len, host, out.name, n)) {
    out.name[0] = 0;
    return;
  }
  out.nameLen = static_cast<uint8_t>(n);
  out.nameRank = rank;
}

// ---- DHCP ---------------------------------------------------------------------------------

constexpr size_t kDhcpHead = 236, kDhcpMac = 28;
constexpr uint8_t kCookie[] = {99, 130, 83, 99};
constexpr uint8_t kPad = 0, kHostName = 12, kMessageType = 53, kVendorClass = 60, kEnd = 255;

struct Option {
  const uint8_t* data = nullptr;
  size_t len = 0;
  const char* text() const { return reinterpret_cast<const char*>(data); }
};

// ---- mDNS ---------------------------------------------------------------------------------

// From the weakest name to the best one. `name`: the TXT key with the name, "" = the name of the
// instance, null = it has none that a person would know, or as with HomeKit several: one per bridge. Without
// a type the model or a word tells it.
constexpr struct MdnsService {
  const char* domain;
  const char* name;
  const char* model;  // its TXT key, null = none
  DeviceType type;
  TypeFrom from;
} kServices[] = {
    {"_matter._tcp.local", nullptr, nullptr, DeviceType::kSmart, TypeFrom::kSmart},
    {"_spotify-connect._tcp.local", nullptr, nullptr, DeviceType::kSpeaker, TypeFrom::kMusic},
    {"_hap._tcp.local", nullptr, nullptr, DeviceType::kSmart, TypeFrom::kSmart},
    {"_printer._tcp.local", "ty", nullptr, DeviceType::kPrinter, TypeFrom::kService},
    {"_ipp._tcp.local", "ty", nullptr, DeviceType::kPrinter, TypeFrom::kService},
    {"_androidtvremote2._tcp.local", "", nullptr, DeviceType::kTv, TypeFrom::kService},
    {"_companion-link._tcp.local", "", "rpMd", DeviceType::kNone, TypeFrom::kNothing},
    {"_airplay._tcp.local", "", "model", DeviceType::kNone, TypeFrom::kNothing},
    {"_googlecast._tcp.local", "fn", "md", DeviceType::kNone, TypeFrom::kNothing},
};
constexpr size_t kServiceCount = sizeof(kServices) / sizeof(kServices[0]);

constexpr char kInfo[] = "_device-info._tcp.local";
constexpr uint16_t kTypeA = 1, kTypePtr = 12, kTypeTxt = 16;
constexpr size_t kMaxQuestions = 4, kMaxRecords = 64, kMaxInstances = 4;

// The value of a key in a TXT record.
bool txtValue(const uint8_t* txt, size_t len, const char* key, Option& out) {
  const size_t k = strlen(key);
  for (size_t i = 0; i < len;) {
    const size_t n = txt[i++];
    if (n > len - i) return false;
    if (n > k && txt[i + k] == '=' && sameText(reinterpret_cast<const char*>(txt) + i, key, k)) {
      out = {txt + i + k + 1, n - k - 1};
      return true;
    }
    i += n;
  }
  return false;
}

}  // namespace

bool cleanFoundName(const char* text, size_t len, bool host, char (&out)[kMaxNameBytes + 1], size_t& outLen) {
  outLen = 0;
  while (len && text[len - 1] == 0) len--;  // some DHCP clients count the final NUL
  for (const char* d : kDomains) {
    const size_t n = strlen(d);
    if (n > len || !sameText(text + len - n, d, n)) continue;
    len -= n;
    break;
  }
  if (!parseSavedDeviceName(text, cutAt(text, len, kMaxNameChars), out, outLen)) outLen = 0;
  if (!outLen || noName(out, outLen)) return outLen = 0, false;
  for (size_t i = 1; host && i + 1 < outLen; i++) {
    const bool between =
        (isAlnum(out[i - 1]) || isHigh(out[i - 1])) && (isAlnum(out[i + 1]) || isHigh(out[i + 1]));
    if ((out[i] == '-' || out[i] == '_') && between) out[i] = ' ';
  }
  return true;
}

void guessByWords(const char* text, size_t len, TypeFrom from, Hint& out) {
  for (const auto& w : kWords)
    if (hasWord(text, len, w.word)) return suggest(w.type, from, out);
}

void guessByDhcpClass(const char* text, size_t len, Hint& out) {
  for (const auto& c : kClasses)
    if (startsWith(text, len, c.begin) && contains(text, len, c.part)) return suggest(c.type, c.from, out);
}

// A request (1) from Ethernet or Wi-Fi (1), with a MAC of 6 bytes.
bool mayBeDhcpRequest(const uint8_t* pkt, size_t len) {
  return len >= kDhcpHead + sizeof(kCookie) && pkt[0] == 1 && pkt[1] == 1 && pkt[2] == 6 &&
         memcmp(pkt + kDhcpHead, kCookie, sizeof(kCookie)) == 0;
}

bool parseDhcpRequest(const uint8_t* pkt, size_t len, Hint& out) {
  out = Hint{};
  if (!mayBeDhcpRequest(pkt, len)) return false;
  uint8_t any = 0;
  for (size_t i = 0; i < 6; i++) any |= out.mac[i] = pkt[kDhcpMac + i];
  if (!any || (out.mac[0] & 1)) return false;

  Option name, kind, message;
  for (size_t i = kDhcpHead + sizeof(kCookie); i < len && pkt[i] != kEnd;) {
    const uint8_t code = pkt[i++];
    if (code == kPad) continue;
    if (i == len) return false;
    const size_t n = pkt[i++];
    if (n > len - i) return false;
    Option* o = code == kHostName      ? &name
                : code == kVendorClass ? &kind
                : code == kMessageType ? &message
                                       : nullptr;
    if (o) {
      if (o->data) return false;
      *o = {pkt + i, n};
    }
    i += n;
  }
  if (message.len != 1) return false;
  const uint8_t m = message.data[0];
  if (m != 1 && m != 3 && m != 8) return false;  // DISCOVER, REQUEST, INFORM

  if (name.len) {
    setName(name.text(), name.len, true, kDhcpNameRank, out);
    guessByWords(name.text(), name.len, TypeFrom::kWord, out);  // also of one that isn't shown
  }
  if (kind.len) guessByDhcpClass(kind.text(), kind.len, out);
  return true;
}

size_t mdnsServiceCount() {
  return kServiceCount;
}

size_t buildMdnsQuestion(size_t service, uint16_t id, uint8_t* out, size_t cap) {
  if (service >= kServiceCount || cap < dns::kHeaderSize) return 0;
  const char* domain = kServices[service].domain;
  memset(out, 0, dns::kHeaderSize);
  util::writeU16Be(out, id);
  util::writeU16Be(out + 4, 1);
  size_t at = dns::kHeaderSize;
  const size_t n = dns::encodeName(domain, strlen(domain), out + at, cap - at);
  at += n;
  if (!n || cap - at < 4) return 0;
  util::writeU16Be(out + at, kTypePtr);
  util::writeU16Be(out + at + 2, 1);
  return at + 4;
}

// To the question with this id, without an error.
bool mayBeMdnsReply(const uint8_t* pkt, size_t len, uint16_t id) {
  return len >= dns::kHeaderSize && util::readU16Be(pkt) == id &&
         (util::readU16Be(pkt + 2) & 0xF80F) == 0x8000;
}

bool parseMdnsReply(const uint8_t* pkt, size_t len, size_t service, uint16_t id, uint32_t from, Hint& out) {
  out = Hint{};
  if (service >= kServiceCount || !mayBeMdnsReply(pkt, len, id)) return false;
  const MdnsService& s = kServices[service];
  uint8_t asked[dns::kMaxNameWire];
  const size_t askedLen = dns::encodeName(s.domain, strlen(s.domain), asked, sizeof(asked));

  size_t at = dns::kHeaderSize;
  const size_t questions = util::readU16Be(pkt + 4);
  if (questions > kMaxQuestions) return false;
  for (size_t i = 0; i < questions; i++) {
    at = dns::skipName(pkt, len, at);
    if (!at || len - at < 4) return false;
    at += 4;
  }
  const size_t first = at;
  size_t records = size_t{util::readU16Be(pkt + 6)} + util::readU16Be(pkt + 8) + util::readU16Be(pkt + 10);
  if (records > kMaxRecords) return false;

  size_t instances[kMaxInstances], found = 0;
  bool addresses = false, own = false;
  dns::Rr rr;
  for (size_t i = 0; i < records; i++, at = rr.end) {
    if (!dns::readRr(pkt, len, at, rr)) return false;
    if (rr.type == kTypeA && rr.rdlen == 4) {
      addresses = true;
      own |= memcmp(pkt + rr.rdata, &from, 4) == 0;
    } else if (rr.type == kTypePtr && found < kMaxInstances &&
               dns::nameEquals(pkt, len, rr.start, asked, askedLen)) {
      instances[found++] = rr.rdata;
    }
  }
  if (addresses && !own) return false;

  for (size_t k = 0; k < found; k++) {
    uint8_t wire[dns::kMaxNameWire];
    size_t wireLen = 0;
    if (!dns::readName(pkt, len, instances[k], wire, wireLen)) continue;
    const size_t label = wire[0];
    if (!label || wireLen != 1 + label + askedLen ||
        !sameText(reinterpret_cast<const char*>(wire) + 1 + label, reinterpret_cast<const char*>(asked),
                  askedLen))
      continue;
    uint8_t shown[dns::kMaxLabel];
    memcpy(shown, wire + 1, label);
    const Option instance{shown, label};
    // A printer that a computer shares: "Laser @ Dana's Mac".
    if (contains(instance.text(), label, " @ ")) continue;
    Option name, model;
    // nameEquals() wants lower case; a length is never a letter. macOS adds a record with the model for
    // every service it answers: the same instance below _device-info.
    uint8_t info[1 + dns::kMaxLabel + kMdnsQuestionBytes];
    for (size_t i = 0; i < wireLen; i++) wire[i] = dns::asciiLower(wire[i]);
    memcpy(info, wire, 1 + label);
    const size_t infoLen =
        1 + label + dns::encodeName(kInfo, sizeof(kInfo) - 1, info + 1 + label, sizeof(info) - 1 - label);
    at = first;
    for (size_t i = 0; i < records && dns::readRr(pkt, len, at, rr); i++, at = rr.end) {
      if (rr.type != kTypeTxt) continue;
      if (dns::nameEquals(pkt, len, rr.start, wire, wireLen)) {
        if (s.name && *s.name) txtValue(pkt + rr.rdata, rr.rdlen, s.name, name);
        if (s.model) txtValue(pkt + rr.rdata, rr.rdlen, s.model, model);
      } else if (!model.len && dns::nameEquals(pkt, len, rr.start, info, infoLen)) {
        txtValue(pkt + rr.rdata, rr.rdlen, "model", model);
      }
    }
    if (s.name && !*s.name) name = instance;
    // Several speakers playing together: the name of the group, not of the one that answers for it.
    if (model.len && startsWith(model.text(), model.len, "Google Cast Group")) continue;
    if (name.len) {
      setName(name.text(), name.len, false, static_cast<uint8_t>(kDhcpNameRank + 1 + service), out);
      guessByWords(name.text(), name.len, TypeFrom::kWord, out);
    }
    if (model.len) guessByWords(model.text(), model.len, TypeFrom::kService, out);
    if (s.type != DeviceType::kNone) suggest(s.type, s.from, out);
    if (out.nameLen || out.type != DeviceType::kNone) return true;
  }
  return false;
}

}  // namespace clients
