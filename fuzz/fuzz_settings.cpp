// libFuzzer target: a settings file imported on the dashboard (config/backup.h), which
// exercises the JSON reader, rule normalisation, bans and device names. A file that parses
// must survive an export and re-import unchanged in meaning.

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>

#include "config/backup.h"
#include "util/json.h"

namespace {

constexpr util::Memory kHeap{malloc, free};

std::string textOf(const rules::RuleListPtr& l) {
  return l && l->bytes() ? std::string(l->text(), l->bytes()) : std::string();
}

// Walks any JSON value with the generic reader calls.
void walk(util::JsonReader& r, int depth) {
  if (depth > 20) return;
  char buf[64];
  switch (r.peek()) {
    case util::JsonReader::Type::kObject:
      if (!r.beginObject()) return;
      while (r.nextKey(buf, sizeof(buf))) walk(r, depth + 1);
      return;
    case util::JsonReader::Type::kArray:
      if (!r.beginArray()) return;
      while (r.nextElement()) walk(r, depth + 1);
      return;
    case util::JsonReader::Type::kString:
      if (!r.readString(buf, sizeof(buf))) (void)r.ok();
      return;
    case util::JsonReader::Type::kNumber: {
      uint32_t n = 0;
      (void)r.readU32(n);
      return;
    }
    case util::JsonReader::Type::kBool: {
      bool b = false;
      (void)r.readBool(b);
      return;
    }
    default: (void)r.skipValue(); return;
  }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  const char* text = reinterpret_cast<const char*>(data);
  {
    util::JsonReader r(text, size);
    walk(r, 0);
    (void)r.atEnd();
  }
  {
    util::JsonReader r(text, size);
    (void)r.skipValue();
    (void)r.atEnd();
  }

  const config::AppConfig current;
  config::Backup b;
  char why[config::kMaxWhy];
  if (!config::parseBackup(text, size, current, b, why, sizeof(why), kHeap)) return 0;

  util::TextBlock exported(kHeap);
  config::BackupMeta meta;
  config::writeBackup(b, meta, exported);
  config::Backup again;
  if (!config::parseBackup(exported.data(), exported.size(), current, again, why, sizeof(why), kHeap)) {
    __builtin_trap();  // our own export must always import
  }
  if (textOf(again.blockRules) != textOf(b.blockRules) || textOf(again.allowRules) != textOf(b.allowRules) ||
      (again.bans ? again.bans->bans() : 0) != (b.bans ? b.bans->bans() : 0) ||
      (again.names ? again.names->named() : 0) != (b.names ? b.names->named() : 0) ||
      (again.rewrites ? again.rewrites->size() : 0) != (b.rewrites ? b.rewrites->size() : 0) ||
      again.blocklistUrl != b.blocklistUrl) {
    __builtin_trap();
  }
  return 0;
}
