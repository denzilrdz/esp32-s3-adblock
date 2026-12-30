#pragma once
// Safe search: search pages and YouTube answered with the address that their makers publish for
// it (looked up 2026-12-31). It goes out as an alias, like a DNS rewrite.
//   Google      https://support.google.com/websearch/answer/186669
//   YouTube https://knowledge.workspace.google.com/admin/youtube/control-youtube-content-available-to-users
//   Bing        https://support.microsoft.com/en-us/bing/blocking-explicit-content-with-safesearch
//   DuckDuckGo  https://duckduckgo.com/duckduckgo-help-pages/features/safe-search
//   Pixabay     https://pixabay.com/blog/posts/id-140/
// Other search pages are not covered.

#include <cstddef>
#include <cstdint>

#include "dns/rewrite_reply.h"

namespace family {

enum class YoutubeMode : uint8_t { kAny, kModerate, kStrict };  // YouTube's "restricted mode"

// Where `name` (lowercase, no trailing dot) has to go; null: nothing to change. These are exact
// names, as published: mail.google.com and the like stay as they are.
const char* safeSearchTarget(const char* name, size_t len, bool search, YoutubeMode youtube);

// The answer that sends a client there. `out` as RewriteTable::resolve() leaves it.
bool aliasAnswer(const char* target, dns::RewriteAnswer& out);

}  // namespace family
