#pragma once
#include <Arduino.h>

namespace web {

inline const char kDiagnosticsPage[] PROGMEM = R"HTML(<!doctype html>
<html lang=en><head><meta charset=utf-8><meta name=viewport content="width=device-width,initial-scale=1">
<title>AdBlock · Diagnostics</title>
<style>
:root{color-scheme:light dark;font:15px system-ui,sans-serif;--line:#8885;--muted:#777}
body{max-width:980px;margin:0 auto;padding:16px}h1{font-size:24px;margin:16px 0}
a{color:inherit}button{font:inherit;padding:8px 12px;border:1px solid var(--line);border-radius:8px;cursor:pointer}
.row{display:flex;flex-wrap:wrap;gap:12px;align-items:center;margin:16px 0}
.card{border:1px solid var(--line);border-radius:12px;padding:16px;margin:12px 0}
dl{display:grid;grid-template-columns:1fr 1fr;gap:8px 12px;margin:0}dd{margin:0;overflow-wrap:anywhere}dt{font-weight:500}
h2{font-size:18px;margin:0 0 12px}p{line-height:1.5}.hint{font-size:13px}
@media(min-width:660px){#boots{display:grid;grid-template-columns:1fr 1fr;gap:12px}#boots .card{margin:0}}
</style></head><body>
<a href=/#device>← Dashboard</a><h1>Diagnostics</h1>
<p id=version></p><div class=row><button id=refresh>Refresh</button><button id=export disabled>Export JSON report</button></div>
<p role=status id=status>Loading diagnostics…</p>
<div class=card id=memory hidden><h2>Historical minimum free memory</h2><dl id=mins></dl></div>
<h2>Boot history</h2><p class=hint>Current boot and up to seven previous boots. Past figures are checkpoints, not complete logs; activity since the last checkpoint (normally up to 15 minutes) may be lost on restart. Wi-Fi events include reconnect attempts; upstream failures count resolver health failures, not client queries. Blocklist failures count completed failed update and install attempts.</p>
<div id=boots></div>
<script>
const $=id=>document.getElementById(id);
const el=(tag,text)=>{const n=document.createElement(tag);if(text!==undefined)n.textContent=text;return n};
const bytes=n=>n===null?'Not recorded':Number(n).toLocaleString()+' B';
const pair=(dl,k,v)=>dl.append(el('dt',k),el('dd',v));
let pending=false;
async function request(download){
 if(pending)return;pending=true;$('refresh').disabled=true;$('export').disabled=true;
 try{
  const c=new AbortController(),timer=setTimeout(()=>c.abort(),15000);
  let r;
  try{r=await fetch('/api/diagnostics'+(download?'?download=1':''),{cache:'no-store',signal:c.signal});
   if(r.status===401){location.href='/';return}
   if(!r.ok)throw Error('HTTP '+r.status);
   if(download){const blob=await r.blob(),a=el('a');a.href=URL.createObjectURL(blob);a.download='adblock-diagnostics.json';document.body.append(a);a.click();a.remove();setTimeout(()=>URL.revokeObjectURL(a.href),4000);return}
   const data=await r.json(),d=data.diagnostics;
   $('version').textContent='Firmware v'+data.version+(data.build?' · '+data.build:'');
   $('status').textContent=d.checkpointOk?'History saved periodically to flash.':'Warning: last flash checkpoint failed; history may not survive restart.';
   $('mins').replaceChildren();pair($('mins'),'Internal heap',bytes(d.lifetimeHeapMin));pair($('mins'),'PSRAM',bytes(d.lifetimePsramMin));$('memory').hidden=false;
   $('boots').replaceChildren(...d.boots.map((b,i)=>{const card=el('section'),dl=el('dl');card.className='card';card.append(el('h2',(i===0?'Current boot':'Previous boot')+' #'+b.boot),dl);
    pair(dl,'Restart reason',b.restartCause+(b.restartNote?' · '+b.restartNote:''));
    pair(dl,'Wi-Fi disconnect events',b.wifiDisconnects);pair(dl,'Last non-local Wi-Fi reason code',b.lastWifiReason||'None recorded');
    pair(dl,'Upstream DNS failures',b.upstreamFailures);pair(dl,'Blocklist update failures',b.blocklistFailures);
    pair(dl,'Last blocklist failure',b.lastBlocklistFailure||'None recorded');
    pair(dl,'Minimum heap',bytes(b.heapMin));pair(dl,'Minimum PSRAM',bytes(b.psramMin));return card}));
  }finally{clearTimeout(timer)}
 }catch(e){$('status').textContent='Unable to '+(download?'export':'load')+' diagnostics: '+e.message}
 finally{pending=false;$('refresh').disabled=false;$('export').disabled=false}
}
$('refresh').onclick=()=>request(false);$('export').onclick=()=>request(true);request(false);
</script></body></html>)HTML";

}  // namespace web
