// The setup pages' looks (skill web-ui): Ocean colours, the phone's own font, light or dark
// as the phone. They work without a script; scripts only add "Show password" and hints.

#include <cstring>

#include "portal/flow.h"

namespace portal {

using util::JoinProblem;
using util::WifiSecurity;

namespace {

// Plain CSS that phones from about 2017 understand.
constexpr std::string_view kHead =
    "<!doctype html><html lang=en><meta charset=utf-8>"
    "<meta name=viewport content=\"width=device-width,initial-scale=1\"><title>S3 AdBlock</title><style>"
    ":root{color-scheme:dark light;--a:#3b63f5;--err:#ff9184;--card:#101216;--in:#20242c;--sub:#a7acb6;"
    "--pg:#000;--ink:#fff;--ln:#7d828b;--e:#2c3038}"
    "@media(prefers-color-scheme:light){:root{--a:#2f56ea;--err:#b3261e;--card:#fff;--in:#eef1f6;"
    "--sub:#555b67;--pg:#e1e5ec;--ink:#121112;--ln:#74777e;--e:#d3d7de}}"
    "*{box-sizing:border-box}html{-webkit-text-size-adjust:100%}"
    "body{margin:0;background:var(--pg);color:var(--ink);"
    "font:400 16px/1.42 system-ui,-apple-system,\"Segoe UI\",Roboto,sans-serif}"
    "h1,h2,p,ol{margin:0;padding:0;font-weight:400}ol{list-style:none}svg{display:block}b{font-weight:600}"
    "h1{font-size:32px;line-height:1.08;font-weight:300;letter-spacing:-.02em}"
    "h2{font-size:17px;color:var(--sub);margin:22px 0 0 22px}"
    "main{max-width:480px;margin:0 auto;padding:12px 12px 32px}"
    ".br{display:flex;align-items:center;font-size:18px;font-weight:500;padding:4px 8px 14px}"
    ".br svg{margin-right:10px}.br span{margin-left:auto;font-weight:400;font-size:15px;color:var(--sub)}"
    ".pn{position:relative;overflow:hidden;background:var(--a);color:#fff;border-radius:30px;"
    "padding:22px 22px 24px;min-height:150px;display:flex;flex-direction:column;justify-content:flex-end}"
    ".pn svg{position:absolute;right:-24px;top:-24px;width:132px;height:132px}.pn p{margin-top:8px}"
    ".pn h1,.pn p{max-width:calc(100% - 88px);text-wrap:balance}.nb{white-space:nowrap}"
    ".c{background:var(--card);border:1px solid var(--e);border-radius:30px;padding:20px 22px;margin-top:"
    "12px}.f{padding:6px}"
    ".nt{display:flex;background:var(--in);border:2px solid var(--err);border-radius:24px;padding:14px "
    "16px;margin-top:12px}.nt svg{flex:none;margin:1px 11px 0 0;color:var(--err)}"
    ".nt.i{border-color:var(--e)}.nt.i svg{color:var(--ink)}"
    "h1,.c p,.nt div,.nw span,.st div,.h,.bt{min-width:0;overflow-wrap:anywhere;word-break:break-word}"
    ".nt div,.nw span,.st div{flex:1}"
    ".bt{-webkit-appearance:none;appearance:none;display:block;width:100%;min-height:50px;border-radius:"
    "25px;border:1px solid transparent;background:var(--ink);color:var(--card);font:inherit;font-weight:500;"
    "text-align:center;padding:12px 20px;margin-top:18px;cursor:pointer;text-decoration:none;"
    "touch-action:manipulation;transition:transform .12s}.bt:active,.nw:active{transform:scale(.97)}"
    ".b2{background:var(--in);color:var(--ink);border-color:var(--ln);font-weight:400;margin-top:10px}"
    ".nw{-webkit-appearance:none;appearance:none;display:flex;align-items:center;width:100%;min-height:58px;"
    "padding:9px 14px;border:0;border-radius:24px;background:none;color:inherit;font:inherit;"
    "text-align:left;text-decoration:none;cursor:pointer}.nw:hover{background:var(--in)}"
    ".nw span{padding-right:12px}.nw small,.h{font-size:14.5px;color:var(--sub)}.nw small{display:block}"
    ".nw svg{flex:none;margin-left:10px;fill:none;stroke:currentColor;stroke-width:1.8;"
    "stroke-linecap:round;stroke-linejoin:round}"
    ".l{display:block;font-size:14.5px;color:var(--sub);margin:18px 0 6px 18px}.l:first-child{margin-top:0}"
    ".t{-webkit-appearance:none;appearance:none;display:block;width:100%;height:50px;border-radius:25px;"
    "border:1.5px solid var(--ln);background:var(--in);color:var(--ink);font:inherit;padding:0 18px;"
    "transition:border-color .24s,box-shadow .24s}"
    ".t.er{border-color:var(--err);box-shadow:0 0 0 1px var(--err)}"
    ".t:focus{outline:0;border-color:var(--ink);box-shadow:0 0 0 2px var(--ink)}"
    ".t[readonly]{color:var(--sub)}.h{margin:7px 18px 0}"
    ".ck{display:flex;align-items:center;min-height:46px;margin:6px 0 0 6px;font-size:15.5px;"
    "cursor:pointer}.ck[hidden]{display:none}"
    ".ck input{width:24px;height:24px;margin:0 11px 0 6px;accent-color:var(--a)}"
    "a:focus-visible,button:focus-visible,.ck input:focus-visible{outline:3px solid var(--ink);"
    "outline-offset:3px}"
    ".st li{display:flex;padding:9px 0}.st i{flex:none;width:32px;height:32px;border-radius:16px;"
    "background:var(--in);font-style:normal;text-align:center;line-height:32px;margin-right:13px}"
    ".st div{padding-top:4px}"
    ".bk{display:inline-flex;min-height:44px;align-items:center;padding:0 18px;color:var(--sub);"
    "text-decoration:none}"
    ".ar{stroke-dasharray:1;animation:ar .6s cubic-bezier(.2,.8,.2,1) backwards}"
    "@keyframes ar{from{stroke-dashoffset:1}to{stroke-dashoffset:0}}"
    ".c,.nt{animation:in .26s cubic-bezier(.2,.8,.2,1) backwards}"
    "@keyframes in{from{opacity:0;transform:translateY(10px)}}"
    "@media(prefers-reduced-motion:reduce){*{animation:none!important;transition:none!important}}"
    "</style><main><div class=br><svg width=30 height=30 viewBox=\"0 0 30 30\" aria-hidden=true>"
    "<circle cx=15 cy=15 r=15 fill=\"var(--a)\" /><path d=\"M8 15h9M22 9.5v11\" stroke=#fff stroke-width=4 "
    "stroke-linecap=round /></svg>S3 AdBlock";

// Icons used once per row, defined once per page.
constexpr std::string_view kSymbols =
    "<svg width=0 height=0 style=\"position:absolute\" aria-hidden=true>"
    "<symbol id=k viewBox=\"0 0 24 24\"><path d=\"M7 11V8a5 5 0 0 1 10 0v3M6 11h12v9H6z\" /></symbol>"
    "<symbol id=g viewBox=\"0 0 24 24\"><path d=\"M9 6l6 6-6 6\" /></symbol>"
    "<symbol id=b viewBox=\"0 0 20 16\"><path d=\"M1.75 14.25v-1.5m5 1.5v-5m5 5v-8.5m5 8.5v-12\" /></symbol>"
    "<symbol id=b1 viewBox=\"0 0 20 16\" stroke-width=3.5><use xlink:href=#b opacity=.28 /><path d=\"M1.75 "
    "14.25v-1.5\" /></symbol>"
    "<symbol id=b2 viewBox=\"0 0 20 16\" stroke-width=3.5><use xlink:href=#b opacity=.28 /><path d=\"M1.75 "
    "14.25v-1.5m5 1.5v-5\" /></symbol>"
    "<symbol id=b3 viewBox=\"0 0 20 16\" stroke-width=3.5><use xlink:href=#b opacity=.28 /><path d=\"M1.75 "
    "14.25v-1.5m5 1.5v-5m5 5v-8.5\" /></symbol>"
    "<symbol id=b4 viewBox=\"0 0 20 16\" stroke-width=3.5><use xlink:href=#b opacity=.28 /><path d=\"M1.75 "
    "14.25v-1.5m5 1.5v-5m5 5v-8.5m5 8.5v-12\" /></symbol>"
    "</svg>";

constexpr std::string_view kStroke =
    " fill=none stroke=currentColor stroke-width=1.8 stroke-linecap=round stroke-linejoin=round ";

// `full` of the three arcs are drawn, the rest are only tracks.
void panel(Html& out, int full) {
  static const char* const kArcs[3] = {"M12 100A88 88 0 1 0 100 12", "M36 100A64 64 0 1 0 100 36",
                                       "M60 100A40 40 0 1 0 100 60"};
  out.raw(
      "<div class=pn><svg viewBox=\"0 0 200 200\" fill=none stroke=currentColor stroke-width=15 "
      "stroke-linecap=round aria-hidden=true>");
  for (int i = 0; i < 3; i++) {
    out.raw("<path opacity=.2 d=\"").raw(kArcs[i]).raw("\" />");
    if (3 - i <= full) out.raw("<path class=ar pathLength=1 d=\"").raw(kArcs[i]).raw("\" />");
  }
  out.raw("</svg><h1>");
}

void top(Html& out, const char* step, int full) {
  out.raw(kHead);
  if (step) out.raw("<span>").raw(step).raw("</span>");
  out.raw("</div>");
  panel(out, full);
}

enum class Tone : uint8_t { kError, kInfo };

void openNote(Html& out, Tone tone, bool announce = false) {
  out.raw(tone == Tone::kInfo ? "<div class=\"nt i\"" : "<div class=nt");
  if (announce) out.raw(" role=alert");
  out.raw("><svg width=20 height=20 viewBox=\"0 0 24 24\" aria-hidden=true").raw(kStroke);
  out.raw("><circle cx=12 cy=12 r=8.5 /><path d=\"");
  out.raw(tone == Tone::kInfo ? "M12 11v5M12 8v.1" : "M12 8v4.5M12 15.9v.1").raw("\" /></svg><div>");
}

void note(Html& out, Tone tone, const char* words) {
  openNote(out, tone, true);
  out.raw(words).raw("</div></div>");
}

// A name for people to read. One that has nothing to see gets words instead.
void name(Html& out, const char* ssid) {
  if (hasVisible(ssid))
    out.text(ssid);
  else
    out.raw("(name without letters)");
}

void bars(Html& out, int lit) {
  const auto n = static_cast<unsigned>(lit);
  out.raw("<svg width=20 height=16 role=img aria-label=\"signal ").number(n);
  out.raw(" of 4\"><use xlink:href=#b").number(n).raw(" /></svg>");
}

constexpr std::string_view kArrow = "<svg width=20 height=20 aria-hidden=true><use xlink:href=#g /></svg>";

// Hidden until a script runs: without one the box would do nothing.
constexpr std::string_view kShowPassword =
    "<label class=ck hidden><input type=checkbox onchange=\"var q=document.querySelectorAll('[data-p]');"
    "for(var i=0;i<q.length;i++)q[i].type=this.checked?'text':'password'\">Show password</label>"
    "<script>document.querySelector('.ck').hidden=false</script>";

constexpr std::string_view kPasswordHints =
    "<script>(function(){var n=document.getElementById('n'),r=document.getElementById('r'),"
    "h=document.getElementById('nh'),m=document.getElementById('rh');n.oninput=r.oninput=function(){"
    "var v=n.value,l=v.length,u={},k=0;for(var i=0;i<l;i++)if(!u[v[i]]){u[v[i]]=1;k++}"
    "h.textContent=!l?'10 or more characters, not your Wi-Fi password.':"
    "l<10?(10-l)+' more character'+(l===9?'':'s')+' needed.':"
    "k<5?'Easy to guess: too few different characters.':"
    "l<14?'Long enough. Another word makes it stronger.':'Good and long.';"
    "m.textContent=!r.value?'':r.value===v?'Both are the same.':"
    "v.indexOf(r.value)===0?'':'Not the same as above.'}})()</script>";

}  // namespace

void Flow::render(Html& out) const {
  switch (page_) {
    case Page::kNetworks: renderNetworks(out); break;
    case Page::kFailed: renderFailed(out); break;
    case Page::kSearching: renderSearching(out); break;
    case Page::kJoin: renderJoin(out); break;
    case Page::kPassword: renderPassword(out); break;
    case Page::kPress: renderPress(out); break;
    case Page::kEnded: renderEnded(out); break;
    case Page::kBusy: renderBusy(out); break;
    case Page::kSaved: renderSaved(out); break;
  }
  out.raw("</main></html>");
}

// Networks as buttons: one tap, no script. The value is the name in hex, because a form
// can't send back a name that isn't valid text.
void Flow::renderList(Html& out, const char* except) const {
  out.raw("<form action=/join><div class=\"c f\">");
  for (size_t i = 0; i < count_; i++) {
    const util::ScanEntry& e = networks_[i];
    if (strcmp(e.ssid, except) == 0) continue;
    out.raw("<button class=nw name=x value=").hex(e.ssid).raw("><span>");
    name(out, e.ssid);
    if (e.security == WifiSecurity::kOldPsk || e.security == WifiSecurity::kOther)
      out.raw("<small>May not work</small>");
    if (e.security == WifiSecurity::kOpen)
      out.raw("<small>No password</small></span>");
    else
      out.raw(
          "</span><svg width=18 height=18 role=img aria-label=\"needs a password\">"
          "<use xlink:href=#k /></svg>");
    bars(out, util::signalBars(e.rssi));
    out.raw("</button>");
  }
  out.raw("</div></form>");
}

void Flow::renderMore(Html& out, bool searchButton) const {
  out.raw(
      "<div class=\"c f\"><a class=nw href=/join><span>Other network<small>Type the name, also for a "
      "hidden one</small></span>");
  out.raw(kArrow).raw("</a>");
  // A POST: a phone that reloads its last page on coming back must not start a search.
  if (searchButton)
    out.raw(
           "<form method=post action=/scan><button class=nw><span>Search again<small>If yours is "
           "missing</small></span>")
        .raw(kArrow)
        .raw("</button></form>");
  out.raw(
      "</div><p class=h style=\"margin-top:16px\">Only 2.4 GHz networks work. This setup network has no "
      "password: set the blocker up at home. It closes as soon as the blocker joins your Wi-Fi.</p>");
}

void Flow::renderNetworks(Html& out) const {
  if (count_ == 0) {
    top(out, step(1), 0);
    out.raw("No <span class=nb>Wi-Fi</span> found</h1></div>");
  } else {
    top(out, step(1), 1);
    out.raw("Choose your <span class=nb>Wi-Fi</span></h1><p>The blocker will join it.</p></div>");
  }
  out.raw(kSymbols);
  if (error_) note(out, errorIsNote_ ? Tone::kInfo : Tone::kError, error_);
  if (count_ == 0) {
    note(out, Tone::kError, "Move the blocker closer to your router, then search again.");
    out.raw("<form method=post action=/scan><button class=bt>Search again</button></form>");
  } else {
    renderList(out, "");
  }
  renderMore(out, count_ != 0);
}

void Flow::renderOpenTwinHelp(Html& out) const {
  out.raw("Is your network really without a password? ")
      .raw(start_.savedInFirmware ? "Then change it in src/secrets.h."
                                  : "Hold BOOT for 10 seconds, let go, and set it up again. That also "
                                    "removes the blocker’s password.");
}

void Flow::renderFailed(Html& out) const {
  const char* saved = start_.savedSsid;
  const util::ScanEntry* listed = find(saved);
  const bool twin = openTwin();
  top(out, nullptr, 0);
  out.raw("That didn’t work</h1></div>").raw(kSymbols);
  if (error_) note(out, errorIsNote_ ? Tone::kInfo : Tone::kError, error_);

  const bool unclear = start_.problem == JoinProblem::kUnclear || start_.problem == JoinProblem::kNone;
  openNote(out, Tone::kError);
  switch (start_.problem) {
    case JoinProblem::kPassword:
      out.raw("<b>Probably the wrong password for ");
      name(out, saved);
      out.raw(".</b> Check capital letters and similar signs like 0 and O.");
      break;
    case JoinProblem::kNotFound:
      out.raw("<b>Couldn’t find ");
      name(out, saved);
      if (!twin)
        out.raw(listed ? ".</b> It shows up now, so try again."
                       : ".</b> It may be a 5 GHz network. The blocker needs 2.4 GHz.");
      break;
    case JoinProblem::kNoAddress:
      out.raw("<b>Joined ");
      name(out, saved);
      out.raw(", but the router gave no address.</b> Restart the router and try again.");
      break;
    case JoinProblem::kSecurity:
      out.raw("<b>Found ");
      name(out, saved);
      if (twin) break;
      out.raw(", but its security is too old or doesn’t fit, or the router is still starting.</b> ");
      out.raw(start_.savedHasPassword ? "The blocker needs WPA2 or WPA3. You can change that in the router."
                                      : "It may have a password now.");
      break;
    case JoinProblem::kNone:
    case JoinProblem::kUnclear:
      out.raw("<b>Couldn’t join ");
      name(out, saved);
      if (twin) break;
      out.raw(".</b> The cause isn’t clear. ");
      out.raw(start_.savedHasPassword
                  ? "Check the password first, then move the blocker closer to the router."
                  : "Move the blocker closer to the router and try again.");
  }
  const bool security = start_.problem == JoinProblem::kSecurity;
  if (twin && (start_.problem == JoinProblem::kNotFound || security || unclear)) {
    out.raw(security ? ", but" : ".</b> There is one with this name, but");
    out.raw(" without a password.").raw(security ? "</b>" : "").raw(" The blocker won’t join that one. ");
    renderOpenTwinHelp(out);
  }
  out.raw("</div></div>");

  const bool askAgain = start_.savedHasPassword ? unclear || start_.problem == JoinProblem::kPassword ||
                                                      (security && twin) || !canTryAgain()
                                                : security;
  if (askAgain || !canTryAgain()) {
    out.raw("<form action=/join><button class=bt name=x value=").hex(saved).raw(">");
    if (askAgain) {
      out.raw(start_.savedHasPassword ? "Enter the password again" : "Enter the password");
    } else {
      out.raw("Try ");
      name(out, saved);
      out.raw(" again");
    }
    out.raw("</button></form>");
  }
  if (canTryAgain() && start_.problem != JoinProblem::kPassword) {
    out.raw("<form method=post action=/retry><button class=\"bt").raw(askAgain ? " b2" : "").raw("\">Try ");
    name(out, saved);
    out.raw(" again</button></form>");
  }
  if (count_ > (listed ? 1U : 0U)) {
    out.raw("<h2>Or pick another network</h2>");
    renderList(out, saved);
  }
  renderMore(out, true);
  out.raw("<p class=h>Nobody on this setup network? Then the blocker tries <b>");
  name(out, saved);
  out.raw("</b> again by itself every 3 minutes.</p>");
}

void Flow::renderSearching(Html& out) const {
  top(out, nullptr, 1);
  out.raw(
      "Searching again</h1></div><div class=c><p><b>This setup network may disappear for a few "
      "seconds.</b></p><ol class=st><li><i>1</i><div>Wait until <b>");
  out.text(start_.accessPoint);
  out.raw(
      "</b> is back in your phone’s Wi-Fi list.</div></li><li><i>2</i><div>Join it again. The setup page "
      "opens with the new list.</div></li><li><i>3</i><div>No page? Open <b>http://192.168.4.1</b>."
      "</div></li></ol><p>Still connected? Wait 5 seconds.</p><a class=bt href=/>Show the new "
      "list</a></div>");
}

void Flow::renderJoin(Html& out) const {
  top(out, step(1), error_ ? 0 : 1);
  out.raw(typed_ ? "Other network" : "Join your <span class=nb>Wi-Fi</span>").raw("</h1></div>");
  if (error_) note(out, Tone::kError, error_);
  out.raw("<form class=c method=post action=/wifisave><label class=l for=s>");
  if (typed_) {
    out.raw("Network name</label><input class=t id=s name=s value=\"").text(ssid_);
    out.raw("\" required maxlength=32 autocapitalize=off autocomplete=off autocorrect=off spellcheck=false>");
  } else {
    out.raw("Network</label><input class=t id=s value=\"");
    name(out, ssid_);
    out.raw("\" readonly><input type=hidden name=x value=").hex(ssid_).raw(">");
  }
  if (security_ == WifiSecurity::kOpen) {
    const util::ScanEntry* listed = find(ssid_);
    out.raw("<input type=hidden name=o value=1><p class=h>")
        .raw(listed && listed->security == WifiSecurity::kOpen
                 ? "This network has no password. Anyone nearby can join it. Does yours have a password? Go "
                   "back and use Other network."
                 : "You entered no password. The blocker then joins any network with this name that has "
                   "none, and anyone nearby can set one up.")
        .raw("</p>");
  } else {
    out.raw("<label class=l for=p>Wi-Fi password</label><input class=\"t").raw(error_ ? " er" : "");
    out.raw(
        "\" id=p name=p type=password data-p maxlength=64 autocomplete=current-password "
        "aria-describedby=ph");
    switch (security_) {
      case WifiSecurity::kPsk:
        out.raw(
            " required minlength=8><p class=h id=ph>8 or more characters. It’s often on a sticker on the "
            "router.");
        break;
      case WifiSecurity::kOldPsk:
      case WifiSecurity::kOther:
        out.raw(security_ == WifiSecurity::kOldPsk ? " required minlength=8" : " required");
        out.raw(
            "><p class=h id=ph>This may not work: the blocker needs a network with a WPA2 or "
            "WPA3 password.");
        break;
      default: out.raw(" minlength=8><p class=h id=ph>Leave it empty if the network has none.");
    }
    if (openTwin() && strcmp(ssid_, start_.savedSsid) == 0) {
      out.raw(" ");
      renderOpenTwinHelp(out);
    }
    out.raw("</p>").raw(kShowPassword);
  }
  out.raw("<button class=bt>").raw(step(1) ? "Continue" : "Save and join");
  out.raw("</button></form><a class=bk href=/>‹ All networks</a>");
}

void Flow::renderPassword(Html& out) const {
  top(out, step(2), 2);
  out.raw("Choose a password for the blocker</h1></div>");
  if (error_) note(out, Tone::kError, error_);
  out.raw(
      "<form class=c method=post action=/password><input type=hidden name=username autocomplete=username "
      "value=\"");
  out.text(passwords_.user()).raw("\"><input type=hidden name=k value=").raw(token_);
  out.raw(
      "><p>You need it to open the blocker’s page. Write it down or let your phone save it.</p>"
      "<label class=l for=n>New password</label><input class=t id=n name=n type=password data-p "
      "maxlength=64 autocomplete=new-password required minlength=10 aria-describedby=nh>"
      "<p class=h id=nh aria-live=polite>10 or more characters, not your Wi-Fi password.</p>"
      "<label class=l for=r>Once more</label><input class=\"t");
  out.raw(error_ ? " er" : "");
  out.raw(
      "\" id=r name=r type=password data-p maxlength=64 autocomplete=new-password required minlength=10 "
      "aria-describedby=rh><p class=h id=rh aria-live=polite></p>");
  out.raw(kShowPassword).raw("<button class=bt>").raw(start_.needsPress ? "Continue" : "Save and join");
  out.raw("</button></form>").raw(kPasswordHints);
}

// The page asks again by itself, without a script. It must not move each time it does.
void Flow::renderPress(Html& out) const {
  top(out, passwords_.canSetInitial() ? step(3) : step(2), 2);
  out.raw(contested_ ? "Don’t press <span class=nb>the button</span>"
                     : "Press <span class=nb>the button</span>");
  out.raw("</h1></div><meta http-equiv=refresh content=\"3;url=/wait?k=")
      .raw(token_)
      .raw("\"><style>*{animation:none!important}</style>");
  if (contested_) {
    openNote(out, Tone::kError);
    out.raw(
        "<b>The button is switched off.</b> Somebody else is trying to set up the blocker too. Nothing "
        "will be saved. You can start again in ");
    out.number(secondsLeft() + kPressPauseMs / 1000).raw(" seconds.</div></div>");
    return;
  }
  out.raw("<div class=c><p>Press the <b>BOOT</b> button on the blocker once to finish. It will join <b>");
  name(out, pendingSsid_);
  out.raw(
         "</b>.</p><p class=h style=\"margin:12px 0 0\">This shows that you are at the blocker, and not "
         "somebody nearby who joined this network. A short press, and not the button marked RST. Until "
         "then nothing is saved. You have ")
      .number(secondsLeft())
      .raw(
          " seconds.</p></div><p class=h><b>Seconds not counting down? Don’t press.</b> Then this page is "
          "out "
          "of date.</p><p class=h>Not what you entered? Don’t press either. Wait until the time is up, then "
          "start again.</p>");
}

void Flow::renderEnded(Html& out) const {
  top(out, nullptr, 0);
  out.raw(press_ == Press::kFailed ? "Setup isn’t finished</h1></div>" : "Nothing was saved</h1></div>");
  note(out, Tone::kError,
       press_ == Press::kFailed ? "The blocker couldn’t save all of it. Set it up again."
       : contested_             ? "Somebody else was trying to set up the blocker too."
                                : "Nobody pressed the BOOT button within 2 minutes.");
  out.raw("<a class=bt href=/>Start again</a>");
}

void Flow::renderBusy(Html& out) const {
  top(out, nullptr, 0);
  out.raw("Please wait</h1></div>");
  openNote(out, Tone::kInfo);
  out.raw(
      "<b>Someone is already finishing the setup.</b> Is it you, on another page or phone? Go back to that "
      "page.</div></div><div class=c><p>Is it not you? Then don’t press the button on the blocker. Without "
      "it "
      "nothing is saved. Try again in 2 minutes.</p><a class=bt href=/>Try again</a></div>"
      "<p class=h>Always busy, or the button is broken? Set the blocker up in another place or later. Or "
      "install it again over USB with “Erase device”: that also removes your rules.</p>");
}

void Flow::renderSaved(Html& out) const {
  top(out, nullptr, 2);
  out.raw("Saved. Now joining ");
  name(out, ssid_);
  out.raw("</h1></div>");
  openNote(out, Tone::kInfo);
  out.raw(
      "<b>Take a screenshot of this page.</b> It can’t follow you to another Wi-Fi.</div></div>"
      "<div class=c><ol class=st><li><i>1</i><div>Put this phone back on your normal Wi-Fi.</div></li>"
      "<li><i>2</i><div>Open <b>http://");
  out.text(start_.hostname).raw(".local</b> and log in ");
  if (strcmp(passwords_.user(), "admin") != 0) out.raw("as <b>").text(passwords_.user()).raw("</b> ");
  out.raw(newPassword_ ? "with your new password" : "with the blocker’s password");
  out.raw(".</div></li><li><i>3</i><div>Doesn’t open? Look for <b>").text(start_.hostname);
  out.raw(
      "</b> in your router’s device list and open its address.</div></li></ol></div>"
      "<p class=h style=\"margin-top:14px\">If <b>");
  out.text(start_.accessPoint);
  out.raw(
      "</b> is still in your phone’s Wi-Fi list after about a minute, joining didn’t work. Join it again "
      "to see why.</p>");
}

}  // namespace portal
