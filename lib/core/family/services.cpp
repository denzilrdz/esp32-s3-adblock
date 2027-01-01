#include "family/services.h"

#include <cstring>

#include "blocklist/hash.h"

namespace family {

namespace {

struct Named {
  const char* id;
  const char* name;
};
constexpr Named kServices[] = {
    {"youtube", "YouTube"},
    {"tiktok", "TikTok"},
    {"instagram", "Instagram"},
    {"threads", "Threads"},
    {"facebook", "Facebook and Messenger"},
    {"whatsapp", "WhatsApp"},
    {"snapchat", "Snapchat"},
    {"x", "X (Twitter)"},
    {"reddit", "Reddit"},
    {"discord", "Discord"},
    {"twitch", "Twitch"},
    {"netflix", "Netflix"},
    {"disney", "Disney+"},
    {"primevideo", "Prime Video"},
    {"spotify", "Spotify"},
    {"roblox", "Roblox"},
    {"minecraft", "Minecraft"},
    {"epic", "Fortnite and Epic Games"},
    {"steam", "Steam"},
    {"playstation", "PlayStation"},
    {"xbox", "Xbox"},
    {"telegram", "Telegram"},
    {"ai", "ChatGPT and other AI assistants"},
};
static_assert(sizeof(kServices) / sizeof(kServices[0]) == kServiceCount, "one entry per Service");

struct Source {
  const char* name;
  uint32_t services;  // 0: never blocked
};
// clang-format off
constexpr Source kNames[] = {
    // YouTube
    // Not ggpht.com and googleusercontent.com: Gmail, Maps and Play take pictures from there.
    {"youtube.com", bit(Service::kYoutube)},
    {"youtu.be", bit(Service::kYoutube)},
    {"yt.be", bit(Service::kYoutube)},
    {"ytimg.com", bit(Service::kYoutube)},
    {"googlevideo.com", bit(Service::kYoutube)},
    {"youtube-nocookie.com", bit(Service::kYoutube)},
    {"youtubekids.com", bit(Service::kYoutube)},
    {"youtubeeducation.com", bit(Service::kYoutube)},
    {"youtubegaming.com", bit(Service::kYoutube)},
    {"youtubemusic.com", bit(Service::kYoutube)},
    {"youtubetv.com", bit(Service::kYoutube)},
    {"youtube.googleapis.com", bit(Service::kYoutube)},
    {"youtubei.googleapis.com", bit(Service::kYoutube)},
    {"youtubeembeddedplayer.googleapis.com", bit(Service::kYoutube)},
    {"youtube-ui.l.google.com", bit(Service::kYoutube)},
    {"wide-youtube.l.google.com", bit(Service::kYoutube)},
    {"yt3.googleusercontent.com", bit(Service::kYoutube)},
    {"yt3.ggpht.com", bit(Service::kYoutube)},
    {"accounts.youtube.com", 0},  // part of every Google sign-in
    // TikTok
    // Not the names that all ByteDance apps share (byteoversea.com, ibytedtos.com, ibyteimg.com).
    {"tiktok.com", bit(Service::kTiktok)},
    {"tiktokv.com", bit(Service::kTiktok)},
    {"tiktokv.eu", bit(Service::kTiktok)},
    {"tiktokv.us", bit(Service::kTiktok)},
    {"tiktokcdn.com", bit(Service::kTiktok)},
    {"tiktokcdn-us.com", bit(Service::kTiktok)},
    {"tiktokcdn-eu.com", bit(Service::kTiktok)},
    {"tiktokeu-cdn.com", bit(Service::kTiktok)},
    {"tiktokrow-cdn.com", bit(Service::kTiktok)},
    {"tiktok-row.net", bit(Service::kTiktok)},
    {"tiktokw.eu", bit(Service::kTiktok)},
    {"tiktokw.us", bit(Service::kTiktok)},
    {"tiktokd.net", bit(Service::kTiktok)},
    {"tiktokd.org", bit(Service::kTiktok)},
    {"tiktokstaticb.com", bit(Service::kTiktok)},
    {"tiktokvapp.com", bit(Service::kTiktok)},
    {"tiktokshop.com", bit(Service::kTiktok)},
    {"tiktokglobalshopv.com", bit(Service::kTiktok)},
    {"tiktok-minis.com", bit(Service::kTiktok)},
    {"tiktokminis.us", bit(Service::kTiktok)},
    {"tik-tokapi.com", bit(Service::kTiktok)},
    {"ttwstatic.com", bit(Service::kTiktok)},
    {"ttlivecdn.com", bit(Service::kTiktok)},
    {"ttcdn-us.com", bit(Service::kTiktok)},
    {"ttoverseaus.net", bit(Service::kTiktok)},
    {"musical.ly", bit(Service::kTiktok)},
    {"muscdn.com", bit(Service::kTiktok)},
    // Instagram
    {"instagram.com", bit(Service::kInstagram)},
    {"cdninstagram.com", bit(Service::kInstagram)},
    {"ig.me", bit(Service::kInstagram)},
    {"igcdn.com", bit(Service::kInstagram)},
    {"igsonar.com", bit(Service::kInstagram)},
    {"igtv.com", bit(Service::kInstagram)},
    // Threads
    {"threads.com", bit(Service::kThreads)},
    {"threads.net", bit(Service::kThreads)},
    // Facebook and Messenger
    // facebook.com is also "Log in with Facebook" on other sites and in Instagram.
    {"facebook.com", bit(Service::kFacebook)},
    {"facebook.net", bit(Service::kFacebook)},
    {"fb.com", bit(Service::kFacebook)},
    {"fb.me", bit(Service::kFacebook)},
    {"fb.gg", bit(Service::kFacebook)},
    {"fb.watch", bit(Service::kFacebook)},
    {"fbsbx.com", bit(Service::kFacebook)},
    {"messenger.com", bit(Service::kFacebook)},
    {"m.me", bit(Service::kFacebook)},
    {"fbmessenger.com", bit(Service::kFacebook)},
    // WhatsApp
    // Calls and messages can also go to fixed addresses of Meta: not seen by a DNS blocker.
    {"whatsapp.com", bit(Service::kWhatsapp)},
    {"whatsapp.net", bit(Service::kWhatsapp)},
    {"wa.me", bit(Service::kWhatsapp)},
    // Snapchat
    {"snapchat.com", bit(Service::kSnapchat)},
    {"snap.com", bit(Service::kSnapchat)},
    {"sc-cdn.net", bit(Service::kSnapchat)},
    {"sc-gw.com", bit(Service::kSnapchat)},
    {"sc-static.net", bit(Service::kSnapchat)},
    {"snapkit.co", bit(Service::kSnapchat)},
    {"snap-dev.net", bit(Service::kSnapchat)},
    {"snapads.com", bit(Service::kSnapchat)},
    // X (Twitter)
    {"x.com", bit(Service::kX)},
    {"twitter.com", bit(Service::kX)},
    {"t.co", bit(Service::kX)},
    {"twimg.com", bit(Service::kX)},
    {"twttr.com", bit(Service::kX)},
    {"twttr.net", bit(Service::kX)},
    {"tweetdeck.com", bit(Service::kX)},
    {"pscp.tv", bit(Service::kX)},
    {"periscope.tv", bit(Service::kX)},
    {"twitter.map.fastly.net", bit(Service::kX)},
    // Reddit
    {"reddit.com", bit(Service::kReddit)},
    {"redd.it", bit(Service::kReddit)},
    {"redditmedia.com", bit(Service::kReddit)},
    {"redditstatic.com", bit(Service::kReddit)},
    {"redditspace.com", bit(Service::kReddit)},
    {"reddituploads.com", bit(Service::kReddit)},
    {"reddit.app.link", bit(Service::kReddit)},
    {"reddit.map.fastly.net", bit(Service::kReddit)},
    // Discord
    {"discord.com", bit(Service::kDiscord)},
    {"discord.gg", bit(Service::kDiscord)},
    {"discordapp.com", bit(Service::kDiscord)},
    {"discordapp.net", bit(Service::kDiscord)},
    {"discord.media", bit(Service::kDiscord)},
    {"discord.co", bit(Service::kDiscord)},
    {"discord.dev", bit(Service::kDiscord)},
    {"discord.new", bit(Service::kDiscord)},
    {"discord.gift", bit(Service::kDiscord)},
    {"discord.gifts", bit(Service::kDiscord)},
    {"dis.gd", bit(Service::kDiscord)},
    {"discordcdn.com", bit(Service::kDiscord)},
    {"discordapp.io", bit(Service::kDiscord)},
    {"discordsays.com", bit(Service::kDiscord)},
    {"discord-activities.com", bit(Service::kDiscord)},
    {"discordactivities.com", bit(Service::kDiscord)},
    {"discord-attachments-uploads-prd.storage.googleapis.com", bit(Service::kDiscord)},
    // Twitch
    // Not live-video.net: Amazon IVS, live video of many other sites.
    {"twitch.tv", bit(Service::kTwitch)},
    {"ttvnw.net", bit(Service::kTwitch)},
    {"jtvnw.net", bit(Service::kTwitch)},
    {"ext-twitch.tv", bit(Service::kTwitch)},
    {"twitchcdn.net", bit(Service::kTwitch)},
    {"twitchsvc.net", bit(Service::kTwitch)},
    // Netflix
    // Not fast.com (a speed test).
    {"netflix.com", bit(Service::kNetflix)},
    {"netflix.net", bit(Service::kNetflix)},
    {"nflxext.com", bit(Service::kNetflix)},
    {"nflximg.com", bit(Service::kNetflix)},
    {"nflximg.net", bit(Service::kNetflix)},
    {"nflxso.net", bit(Service::kNetflix)},
    {"nflxvideo.net", bit(Service::kNetflix)},
    {"nflxsearch.net", bit(Service::kNetflix)},
    // Disney+
    // Not bamgrid.com (sign-in for ESPN and others too), nor go.com and Disney's other sites.
    {"disneyplus.com", bit(Service::kDisney)},
    {"disney-plus.net", bit(Service::kDisney)},
    {"dssott.com", bit(Service::kDisney)},
    {"disneystreaming.com", bit(Service::kDisney)},
    // Prime Video
    // Not amazon.com, where the shop also shows videos, nor its picture servers.
    // The atv-ps names lead to amazonvideo.com, but a device asks for them.
    {"atv-ps.amazon.com", bit(Service::kPrimeVideo)},
    {"atv-ps-eu.amazon.com", bit(Service::kPrimeVideo)},
    {"atv-ps-eu.amazon.co.uk", bit(Service::kPrimeVideo)},
    {"primevideo.com", bit(Service::kPrimeVideo)},
    {"primevideo.tv", bit(Service::kPrimeVideo)},
    {"amazonvideo.com", bit(Service::kPrimeVideo)},
    {"aiv-cdn.net", bit(Service::kPrimeVideo)},
    {"pv-cdn.net", bit(Service::kPrimeVideo)},
    // Spotify
    {"spotify.com", bit(Service::kSpotify)},
    {"scdn.co", bit(Service::kSpotify)},
    {"spotifycdn.com", bit(Service::kSpotify)},
    {"spotifycdn.net", bit(Service::kSpotify)},
    {"pscdn.co", bit(Service::kSpotify)},
    {"spoti.fi", bit(Service::kSpotify)},
    {"spotify.link", bit(Service::kSpotify)},
    {"byspotify.com", bit(Service::kSpotify)},
    {"audio-ak-spotify-com.akamaized.net", bit(Service::kSpotify)},
    {"audio4-ak-spotify-com.akamaized.net", bit(Service::kSpotify)},
    {"heads-ak-spotify-com.akamaized.net", bit(Service::kSpotify)},
    {"heads4-ak-spotify-com.akamaized.net", bit(Service::kSpotify)},
    {"spotify.map.fastly.net", bit(Service::kSpotify)},
    {"spotify.map.fastlylb.net", bit(Service::kSpotify)},
    // Roblox
    {"roblox.com", bit(Service::kRoblox)},
    {"rbxcdn.com", bit(Service::kRoblox)},
    {"rbx.com", bit(Service::kRoblox)},
    {"rblx.com", bit(Service::kRoblox)},
    {"rbxinfra.net", bit(Service::kRoblox)},
    {"rbxtrk.com", bit(Service::kRoblox)},
    {"robloxlabs.com", bit(Service::kRoblox)},
    {"roblox-api.arkoselabs.com", bit(Service::kRoblox)},
    // Minecraft
    // Its sign-in needs xboxlive.com: blocking Xbox stops new sign-ins here too, and Minecraft
    // Education, the version for schools. Not minecraft-services.net, which that one needs:
    // https://edusupport.minecraft.net/hc/en-us/articles/360047118992
    {"education.minecraft.net", 0},
    {"minecraft.net", bit(Service::kMinecraft)},
    {"minecraftservices.com", bit(Service::kMinecraft)},
    {"mojang.com", bit(Service::kMinecraft)},
    // Fortnite and Epic Games
    // Not epicgames.dev and easyanticheat.net: other makers' games need them.
    {"epicgames.com", bit(Service::kEpic)},
    {"fortnite.com", bit(Service::kEpic)},
    {"epicgamescdn.com", bit(Service::kEpic)},
    {"fortnite-vod.akamaized.net", bit(Service::kEpic)},
    {"egdownload.fastly-edge.com", bit(Service::kEpic)},
    {"epicgames-download1.akamaized.net", bit(Service::kEpic)},
    // Steam
    {"steampowered.com", bit(Service::kSteam)},
    {"steamcommunity.com", bit(Service::kSteam)},
    {"steamstatic.com", bit(Service::kSteam)},
    {"steamcontent.com", bit(Service::kSteam)},
    {"steamusercontent.com", bit(Service::kSteam)},
    {"steam-chat.com", bit(Service::kSteam)},
    {"steam-api.com", bit(Service::kSteam)},
    {"steamgames.com", bit(Service::kSteam)},
    {"steamserver.net", bit(Service::kSteam)},
    {"steam.tv", bit(Service::kSteam)},
    {"s.team", bit(Service::kSteam)},
    {"steamcdn-a.akamaihd.net", bit(Service::kSteam)},
    {"steamcommunity-a.akamaihd.net", bit(Service::kSteam)},
    {"steamstore-a.akamaihd.net", bit(Service::kSteam)},
    {"steamusercontent-a.akamaihd.net", bit(Service::kSteam)},
    {"steamuserimages-a.akamaihd.net", bit(Service::kSteam)},
    {"steamvideo-a.akamaihd.net", bit(Service::kSteam)},
    {"steambroadcast.akamaized.net", bit(Service::kSteam)},
    {"steammobile.akamaized.net", bit(Service::kSteam)},
    {"steampipe.akamaized.net", bit(Service::kSteam)},
    {"steampipe-partner.akamaized.net", bit(Service::kSteam)},
    // PlayStation
    {"playstation.com", bit(Service::kPlaystation)},
    {"playstation.net", bit(Service::kPlaystation)},
    {"playstationnetwork.com", bit(Service::kPlaystation)},
    {"sonyentertainmentnetwork.com", bit(Service::kPlaystation)},
    // Xbox
    {"xbox.com", bit(Service::kXbox)},
    {"xboxlive.com", bit(Service::kXbox)},
    {"xboxservices.com", bit(Service::kXbox)},
    {"gamepass.com", bit(Service::kXbox)},
    {"xboxgamepass.com", bit(Service::kXbox)},
    // Telegram
    // The app also has fixed addresses built in: this blocks the site and links, rarely the app.
    {"telegram.org", bit(Service::kTelegram)},
    {"t.me", bit(Service::kTelegram)},
    {"telegram.me", bit(Service::kTelegram)},
    {"telegram.dog", bit(Service::kTelegram)},
    {"telegra.ph", bit(Service::kTelegram)},
    {"telesco.pe", bit(Service::kTelegram)},
    {"tdesktop.com", bit(Service::kTelegram)},
    {"stel.com", bit(Service::kTelegram)},
    {"tx.me", bit(Service::kTelegram)},
    {"cdn-telegram.org", bit(Service::kTelegram)},
    {"telegram-cdn.org", bit(Service::kTelegram)},
    // ChatGPT and other AI assistants
    // Not the answers inside Google Search, Bing, WhatsApp or X.
    {"chatgpt.com", bit(Service::kAi)},
    {"duck.ai", bit(Service::kAi)},
    {"openai.com", bit(Service::kAi)},
    {"chat.com", bit(Service::kAi)},
    {"sora.com", bit(Service::kAi)},
    {"oaistatic.com", bit(Service::kAi)},
    {"oaiusercontent.com", bit(Service::kAi)},
    {"claude.ai", bit(Service::kAi)},
    {"claude.com", bit(Service::kAi)},
    {"anthropic.com", bit(Service::kAi)},
    {"claudeusercontent.com", bit(Service::kAi)},
    {"gemini.google.com", bit(Service::kAi)},
    {"gemini.google", bit(Service::kAi)},
    {"bard.google.com", bit(Service::kAi)},
    {"gemini.gstatic.com", bit(Service::kAi)},
    {"copilot.microsoft.com", bit(Service::kAi)},
    {"copilot.com", bit(Service::kAi)},
    {"copilot.cloud.microsoft", bit(Service::kAi)},
    {"perplexity.ai", bit(Service::kAi)},
    {"perplexity.com", bit(Service::kAi)},
    {"pplx.ai", bit(Service::kAi)},
    {"grok.com", bit(Service::kAi)},
    {"x.ai", bit(Service::kAi)},
    {"deepseek.com", bit(Service::kAi)},
    {"poe.com", bit(Service::kAi)},
    {"poecdn.net", bit(Service::kAi)},
    {"mistral.ai", bit(Service::kAi)},
    // Not in the source: their own sites.
    {"meta.ai", bit(Service::kAi)},
    {"character.ai", bit(Service::kAi)},
    // Pictures and videos of both. With only one of them blocked they have to stay.
    {"fbcdn.net", bit(Service::kFacebook) | bit(Service::kInstagram)},
};
// clang-format on
constexpr size_t kNameCount = sizeof(kNames) / sizeof(kNames[0]);

constexpr size_t length(const char* s) {
  size_t n = 0;
  while (s[n]) n++;
  return n;
}

struct Entry {
  uint64_t hash = 0;
  uint32_t services = 0;
};

// Sorted by hash, made by the compiler.
struct Table {
  Entry at[kNameCount];
};
constexpr Table makeTable() {
  Table t{};
  for (size_t i = 0; i < kNameCount; i++) {
    Entry e;
    e.hash = blocklist::hashDomain(kNames[i].name, length(kNames[i].name));
    e.services = kNames[i].services;
    size_t k = i;
    for (; k > 0 && t.at[k - 1].hash > e.hash; k--) t.at[k] = t.at[k - 1];
    t.at[k] = e;
  }
  return t;
}
constexpr Table kTable = makeTable();
constexpr bool allDifferent() {
  for (size_t i = 1; i < kNameCount; i++)
    if (kTable.at[i - 1].hash == kTable.at[i].hash) return false;
  return true;
}
static_assert(allDifferent(), "a name is listed twice, or two names have one hash");

}  // namespace

const char* serviceId(size_t i) {
  return i < kServiceCount ? kServices[i].id : "";
}
const char* serviceName(size_t i) {
  return i < kServiceCount ? kServices[i].name : "";
}
int serviceById(const char* id, size_t len) {
  for (size_t i = 0; i < kServiceCount; i++)
    if (strlen(kServices[i].id) == len && memcmp(kServices[i].id, id, len) == 0) return static_cast<int>(i);
  return -1;
}

bool ServiceWalk::see(uint64_t hash) {
  if (done_) return false;
  size_t lo = 0, hi = kNameCount;
  while (lo < hi) {
    const size_t mid = (lo + hi) / 2;
    if (kTable.at[mid].hash < hash)
      lo = mid + 1;
    else
      hi = mid;
  }
  if (lo == kNameCount || kTable.at[lo].hash != hash) return false;
  const uint32_t of = kTable.at[lo].services;
  done_ = true;
  if (of == 0 || (of & blocked_) != of) return false;
  found_ = of;
  return true;
}

size_t serviceNames() {
  return kNameCount;
}

}  // namespace family
