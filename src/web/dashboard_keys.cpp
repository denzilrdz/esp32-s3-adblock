// The keys for other programs (ARCHITECTURE.md §9), and /api/pause, which the pause key opens: HTTP
// only; the keys are in lib/core/auth/random_key, the request and the answer in lib/core/clients/pause_api.

#include "clients/pause_api.h"
#include "web/dashboard.h"

namespace web {

auth::RandomKey& Dashboard::keyFor(bool pause) {
  if (pause) return *ctx_.pauseKey;
  return *ctx_.readKey;
}

// Shown in this answer and never again. A key that is in use is only replaced if the owner said so.
void Dashboard::handleKeyNew(bool pause) {
  if (!guard(Access::kAuth)) return;
  auth::RandomKey& own = keyFor(pause);
  if (own.exists() && ctx_.server->arg("replace") != "1") {
    sendText(409, "there is a key already; a new one replaces it");
    return;
  }
  char key[auth::RandomKey::kLength + 1];
  if (!own.make(*ctx_.random, key)) {
    sendText(507, "not saved: storage is full or failing");
    return;
  }
  ctx_.log->log(hal::LogLevel::kInfo, "web", pause ? "pause key made" : "read-only key made");
  ctx_.server->sendHeader("Cache-Control", "no-store");
  ctx_.server->send(200, "application/json", String("{\"key\":\"") + key + "\"}");
}

void Dashboard::handleKeyRemove(bool pause) {
  if (!guard(Access::kAuth)) return;
  if (!keyFor(pause).remove()) {
    sendText(507, "not removed: storage is full or failing; the key still works");
    return;
  }
  ctx_.log->log(hal::LogLevel::kInfo, "web", pause ? "pause key removed" : "read-only key removed");
  sendText(200, "key removed");
}

void Dashboard::handlePauseState() {
  if (!guard(Access::kPauseKey)) return;
  char body[clients::kPauseJsonCap];
  clients::writePauseJson(ctx_.clients->pauseState(), body, sizeof(body));
  ctx_.server->sendHeader("Cache-Control", "no-store");
  ctx_.server->sendHeader("X-Content-Type-Options", "nosniff");
  ctx_.server->send(200, "application/json", body);
}

// The pause of the dashboard, so the limits of profiles, bedtimes, bans and rewrites stay on.
void Dashboard::handlePauseSet() {
  if (!guard(Access::kPauseKey)) return;
  const String blocking = ctx_.server->arg("blocking"), minutes = ctx_.server->arg("minutes");
  const clients::PauseRequest r = clients::readPauseRequest(blocking.c_str(), minutes.c_str());
  const String from = ctx_.server->client().remoteIP().toString();
  switch (r.what) {
    case clients::PauseRequest::kBad: sendText(400, clients::kPauseUsage); return;
    case clients::PauseRequest::kResume:
      ctx_.clients->resume();
      ctx_.log->log(hal::LogLevel::kInfo, "web", "blocking resumed with the pause key from %s", from.c_str());
      sendText(200, "blocking resumed");
      return;
    case clients::PauseRequest::kPause:
      ctx_.clients->pause(r.minutes * 60);
      ctx_.log->log(hal::LogLevel::kInfo, "web", "blocking paused for %lu min with the pause key from %s",
                    static_cast<unsigned long>(r.minutes), from.c_str());
      sendText(200, "blocking paused");
      return;
  }
}

}  // namespace web
