// A second blocker that follows the first (ARCHITECTURE.md §8.7): HTTP and this board's lists only. The
// key, the sealed messages, what is copied and when, and the words are in lib/core/follow, which
// tools/sim_board runs too.

#include <WiFi.h>
#include <lwip/sockets.h>

#include "util/net.h"
#include "web/dashboard.h"

namespace web {

class Dashboard::FollowBoard final : public follow::IBoard {
 public:
  explicit FollowBoard(Dashboard& dashboard) : d_(dashboard) {}

  bool storageOk() override { return d_.storageOk(); }
  const config::AppConfig& settings() override { return *d_.ctx_.config; }
  void collect(follow::Collected& out) override {
    bool complete;
    collectSettings(d_.ctx_, out.data);
    collectLists(d_.ctx_, out.data, complete, out.noMemory);  // null: can't be read
    out.uploaded = d_.ctx_.blocklist->status().source == update::ListSource::kUploaded;
  }
  bool save(follow::Part part, const config::Backup& b) override;
  bool restartAllowed() override { return !d_.ctx_.health || d_.ctx_.health->restartAllowed(); }

 private:
  Dashboard& d_;
};

// As handleImportDone() saves them.
bool Dashboard::FollowBoard::save(follow::Part part, const config::Backup& b) {
  using follow::Part;
  const DashboardContext& c = d_.ctx_;
  if (c.alive) c.alive();
  switch (part) {
    case Part::kSettings:
      if (!config::save(*c.kv, b.settings)) return false;
      *c.config = b.settings;
      if (c.applyLive) c.applyLive(b.settings);
      return true;
    case Part::kListUrl:
      return c.blocklist->setUrl(b.blocklistUrl.c_str()) == app::BlocklistManager::SetUrl::kSaved;
    case Part::kListTime: return c.blocklist->setTime(b.blocklistHour, b.blocklistMinute);
    case Part::kRules: {
      rules::RuleStatus block, allow;
      c.blocklist->replaceRules(b.blockRules, b.allowRules, block, allow);
      return block == rules::RuleStatus::kOk && allow == rules::RuleStatus::kOk;
    }
    case Part::kBans: return c.clients->replaceBans(*b.bans) == clients::DeviceStatus::kOk;
    case Part::kNames: return c.clients->replaceNames(*b.names) == clients::DeviceStatus::kOk;
    case Part::kRewrites: {
      size_t ended = 0;
      bool noRoom = false;
      return c.rewrites->replacePermanent(*b.rewrites, ended, noRoom);
    }
    case Part::kProfiles: return c.profiles->replaceAll(*b.profiles) == family::Status::kOk;
  }
  return false;
}

void Dashboard::followTick() {
  if (!ctx_.follow) return;
  FollowBoard board(*this);
  const bool restart = ctx_.follow->tick(board);  // has asked restartAllowed() before it saved anything
  if (restart && board.restartAllowed()) saveAndRestart("settings copied from the main blocker");
}

void Dashboard::sendSaid(const follow::Said& said) {
  sendText(said.code, said.text);
}

void Dashboard::handleFollow() {
  if (!guard(Access::kRead)) return;
  String body;
  if (!ctx_.follow || !ctx_.follow->writeStatus(body)) {
    sendText(503, "not enough memory");
    return;
  }
  ctx_.server->sendHeader("Cache-Control", "no-store");
  ctx_.server->send(200, "application/json", body);
}

void Dashboard::handleFollowKey() {
  if (!guard(Access::kAuth)) return;
  if (!ctx_.follow) {
    sendText(503, "not enough memory");
    return;
  }
  FollowBoard board(*this);
  char key[follow::kKeyText];
  const follow::Said said = ctx_.follow->makeKey(board, key);
  if (said.code != 200) {
    sendSaid(said);
    return;
  }
  ctx_.log->log(hal::LogLevel::kInfo, "follow", "a key for a second blocker was made");
  ctx_.server->sendHeader("Cache-Control", "no-store");  // shown this once
  ctx_.server->send(200, "application/json", String("{\"key\":\"") + key + "\"}");
}

void Dashboard::handleFollowKeyRemove() {
  if (!guard(Access::kAuth)) return;
  sendSaid(ctx_.follow ? ctx_.follow->removeKey() : follow::Said{503, "not enough memory"});
}

void Dashboard::handleFollowStart() {
  if (!guard(Access::kAuth)) return;
  if (!ctx_.follow) {
    sendText(503, "not enough memory");
    return;
  }
  FollowBoard board(*this);
  const String address = ctx_.server->arg("address"), key = ctx_.server->arg("key");
  sendSaid(ctx_.follow->start(board, address.c_str(), key.c_str(),
                              ntohl(static_cast<uint32_t>(WiFi.localIP())), ctx_.hostname));
}

void Dashboard::handleFollowStop() {
  if (!guard(Access::kAuth)) return;
  sendSaid(ctx_.follow ? ctx_.follow->stop() : follow::Said{503, "not enough memory"});
}

void Dashboard::handleFollowNow() {
  if (!guard(Access::kAuth)) return;
  sendSaid(ctx_.follow ? ctx_.follow->now(ctx_.server->arg("empty") == "1")
                       : follow::Said{503, "not enough memory"});
}

// Without a login: the pairing key says who asks. Nothing on this board changes.
void Dashboard::handleFollowPull() {
  if (!guard(Access::kPublic) || !reply(postChecks())) return;
  WebServer& s = *ctx_.server;
  const uint32_t from = ntohl(static_cast<uint32_t>(s.client().remoteIP()));
  if (!ctx_.follow || !util::isPrivateIpv4(from)) {
    sendText(403, "wrong key");
    return;
  }
  util::TextBlock out;
  const String m = s.arg("m");
  FollowBoard board(*this);
  const follow::Said said = ctx_.follow->pull(from, m.c_str(), m.length(), board, out);
  if (said.code == 200) {
    s.sendHeader("Cache-Control", "no-store");
    sendBody(out.data(), out.size(), "application/octet-stream", false);
    return;
  }
  if (said.code == 403)  // at most five in a row from one address, then it has to wait
    ctx_.log->log(hal::LogLevel::kWarn, "follow", "wrong key from %s",
                  s.client().remoteIP().toString().c_str());
  if (said.code == 429) s.sendHeader("Retry-After", String(ctx_.follow->retryAfterSeconds(from)));
  sendSaid(said);
}

}  // namespace web
