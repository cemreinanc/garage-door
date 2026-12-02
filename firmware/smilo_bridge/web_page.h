// The bridge's web page, served from flash at "/". Polls /log and /status and
// sends button presses to /cmd as ordinary serial commands. The door buttons
// follow the output mode: one Door button for RF, Up/Down (+ Stop in hold
// mode) for relays.
#pragma once
#include <pgmspace.h>

static const char WEB_PAGE[] PROGMEM = R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Smilo bridge</title>
<style>
:root{--bg:#f4f4f5;--card:#fff;--fg:#18181b;--mut:#71717a;--bd:#e4e4e7;--acc:#2563eb;--accfg:#fff;--on:#16a34a}
@media(prefers-color-scheme:dark){:root{--bg:#09090b;--card:#18181b;--fg:#f4f4f5;--mut:#a1a1aa;--bd:#27272a;--acc:#3b82f6;--on:#22c55e}}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--fg);font:15px/1.4 system-ui,-apple-system,sans-serif}
main{max-width:640px;margin:0 auto;padding:16px}
h1{font-size:20px;margin:4px 0 2px}
#st{color:var(--mut);font-size:13px;margin-bottom:14px;min-height:18px}
section{background:var(--card);border:1px solid var(--bd);border-radius:12px;padding:14px;margin-bottom:12px}
h2{font-size:12px;text-transform:uppercase;letter-spacing:.05em;color:var(--mut);margin:0 0 10px}
.g{display:grid;grid-template-columns:1fr 1fr;gap:8px}
.g3{display:grid;grid-template-columns:1fr 1fr 1fr;gap:8px}
button{font:inherit;padding:12px 8px;border-radius:10px;border:1px solid var(--bd);background:var(--card);color:var(--fg);cursor:pointer;touch-action:manipulation}
button:active{transform:scale(.97)}
button.busy{opacity:.55}
button.sel{border-color:var(--acc);color:var(--acc);font-weight:600}
button.moving{background:var(--on);border-color:var(--on)}
.big{padding:24px 8px;font-size:18px;font-weight:600;background:var(--acc);color:var(--accfg);border-color:var(--acc)}
.wide{grid-column:1/-1}
.row{display:flex;align-items:center;gap:8px;margin-top:8px}
.row span{min-width:110px;color:var(--mut);font-size:13px}
.row button{flex:1;padding:9px 6px}
.hint{color:var(--mut);font-size:12px;margin:8px 0 0}
.hide{display:none!important}
pre{margin:0;height:280px;overflow:auto;font:12px/1.45 ui-monospace,Menlo,monospace;white-space:pre-wrap;word-break:break-word}
form{display:flex;gap:8px;margin-top:10px}
input{flex:1;min-width:0;font:inherit;padding:10px;border-radius:10px;border:1px solid var(--bd);background:var(--bg);color:var(--fg)}
a{color:inherit}
</style></head><body><main>
<h1>Smilo bridge</h1>
<div id="st">connecting...</div>

<section><h2>Door</h2>
<div id="rf" class="g">
<button class="big wide" id="bdoor" data-c="door">Door</button>
</div>
<div id="rl" class="g3 hide" style="margin-top:8px">
<button class="big" id="bu" data-c="up">Up</button>
<button class="big" id="bs" data-c="stop">Stop</button>
<button class="big" id="bd" data-c="down">Down</button>
</div>
<p class="hint" id="dh">Same as a learned Smilo press.</p>
</section>

<section><h2>Settings</h2>
<div class="row"><span>Output</span>
<button id="o_rf" data-c="mode rf">RF</button>
<button id="o_relay" data-c="mode relay">Relays</button></div>
<div class="row"><span>Relay behavior</span>
<button id="r_pulse" data-c="relaymode pulse">Pulse</button>
<button id="r_hold" data-c="relaymode hold">Hold</button>
<button id="r_cycle" data-c="relaymode cycle">Cycle</button></div>
<p class="hint">Pulse length, hold gap, max run and send duration: commands <code>pulse</code>, <code>holdgap</code>, <code>maxrun</code>, <code>txtime</code> below.</p>
</section>

<section><h2>Setup</h2>
<div class="g">
<button data-c="learn 1">Learn remote 1</button>
<button data-c="learn 2">Learn remote 2</button>
<button data-c="capture 1">Record door code</button>
<button data-c="capture 2">Record test code</button>
<button data-c="send 1">Send door code</button>
<button data-c="send 2">Send test code</button>
<button data-c="selftest 1">Self-test door code</button>
<button data-c="selftest 2">Self-test test code</button>
<button data-c="sniff 10">Sniff 10 s</button>
<button data-c="rec 4">Record raw 4 s</button>
<button class="wide" data-c="list">List remotes, codes, settings</button>
</div>
<p class="hint">Learn = pair the next Smilo button you press. Record = hold the Cuppon remote button near the bridge.</p>
</section>

<section><h2>Log</h2>
<pre id="log"></pre>
<form id="f"><input id="i" placeholder="any command, e.g. help" autocomplete="off" autocapitalize="off" spellcheck="false"><button>Send</button></form>
</section>
<p class="hint">Firmware <span id="fw">?</span> &middot; <a href="/update">update (OTA)</a></p>
</main>
<script>
const $=id=>document.getElementById(id),L=$('log'),S=$('st');
let next=0;
function cmd(c,b){
  if(b)b.classList.add('busy');
  return fetch('/cmd',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:'c='+encodeURIComponent(c)})
    .catch(()=>{}).finally(()=>{if(b)b.classList.remove('busy');stat(true)});
}
document.querySelectorAll('button[data-c]').forEach(b=>b.onclick=()=>cmd(b.dataset.c,b));
$('f').onsubmit=e=>{
  e.preventDefault();const i=$('i'),v=i.value.trim();
  if(v)cmd(v);i.value='';
};
async function poll(){
  try{
    const r=await fetch('/log?from='+next,{cache:'no-store'});
    const t=await r.text(),n=+r.headers.get('X-Next');
    if(n<next)L.textContent='';
    next=n;
    if(t){
      const atEnd=L.scrollTop+L.clientHeight>=L.scrollHeight-8;
      L.textContent=(L.textContent+t).slice(-20000);
      if(atEnd)L.scrollTop=L.scrollHeight;
    }
  }catch(e){}
  setTimeout(poll,700);
}
let timer;
async function stat(once){
  try{
    const s=await(await fetch('/status',{cache:'no-store'})).json();
    const relay=s.out==='relay',hold=s.rb==='hold',cycle=s.rb==='cycle',latch=relay&&(hold||cycle);
    S.textContent=s.ip+' · '+s.rssi+' dBm · up '+Math.floor(s.up/60)+' min · '+
      s.keys+' remote key(s) · door code '+(s.c1?'yes':'none')+' · MQTT '+(s.mqtt?'on':'off')+' · '+s.mode;
    $('fw').textContent=s.build||'?';
    $('rf').classList.toggle('hide',relay&&!cycle);
    $('rl').classList.toggle('hide',!relay);
    $('bs').classList.toggle('hide',!latch);
    $('rl').style.gridTemplateColumns=latch?'1fr 1fr 1fr':'1fr 1fr';
    $('bdoor').textContent=relay&&cycle?'Door (next: '+(s.next==='up'?'open':s.next==='down'?'close':'stop')+')':'Door';
    $('bu').classList.toggle('moving',s.mv==='up');
    $('bd').classList.toggle('moving',s.mv==='down');
    $('dh').textContent=!relay?'Sends the recorded Cuppon code, same as a learned Smilo press.'
      :cycle?'Cycle: each Smilo press (or Door) goes open, stop, close, stop. A move ends by itself after the max run time; then the next press moves again.'
      :('A Smilo press alternates up/down (next: '+s.next+'). '+(hold?'Hold: Up/Down here run until Stop or the max run time.':'Pulse: a short press on the relay.'));
    $('o_rf').classList.toggle('sel',!relay);$('o_relay').classList.toggle('sel',relay);
    $('r_pulse').classList.toggle('sel',!hold&&!cycle);$('r_hold').classList.toggle('sel',hold);$('r_cycle').classList.toggle('sel',cycle);
  }catch(e){S.textContent='offline, retrying...'}
  if(once!==true){clearTimeout(timer);timer=setTimeout(stat,1000)}
}
poll();stat();
</script>
</body></html>
)HTML";
