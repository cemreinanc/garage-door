// The bridge's web page, served from flash at "/". Polls /log and /status and
// sends button presses to /cmd as ordinary serial commands.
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
button.moving{background:var(--on);border-color:var(--on);color:#fff}
.big{padding:20px 8px;font-size:18px;font-weight:600}
.wide{grid-column:1/-1}
.ds{display:flex;justify-content:space-between;align-items:baseline;gap:8px}
#ds{font-size:22px;font-weight:600}
#dp{font-size:22px;color:var(--mut);font-variant-numeric:tabular-nums}
.bar{height:10px;border-radius:5px;background:var(--bd);overflow:hidden;margin:10px 0 14px}
#bf{height:100%;width:0;background:var(--acc);transition:width .5s linear}
.row{display:flex;align-items:center;gap:8px;margin-top:8px}
.row span{min-width:110px;color:var(--mut);font-size:13px}
.row button{flex:1;padding:9px 6px}
.row b{min-width:44px;text-align:right;font-variant-numeric:tabular-nums}
.rem{display:grid;grid-template-columns:22px 1fr auto auto;gap:8px;align-items:center;margin-top:8px}
.rem b{color:var(--mut);font-size:13px}
.rem button{padding:9px 12px}
.key{min-width:0;overflow-wrap:anywhere;font:13px ui-monospace,Menlo,monospace}
.key.learn{color:var(--acc);font-weight:600}
.hint{color:var(--mut);font-size:12px;margin:8px 0 0}
.hide{display:none!important}
pre{margin:0;height:280px;overflow:auto;font:12px/1.45 ui-monospace,Menlo,monospace;white-space:pre-wrap;word-break:break-word}
form{display:flex;gap:8px;margin-top:10px}
input{flex:1;min-width:0;font:inherit;padding:10px;border-radius:10px;border:1px solid var(--bd);background:var(--bg);color:var(--fg)}
input[type=range]{padding:0;border:0;background:none;accent-color:var(--acc)}
input[type=number]{flex:0 0 90px;padding:8px}
a{color:inherit}
</style></head><body><main>
<h1>Smilo bridge</h1>
<div id="st">connecting...</div>

<section><h2>Door</h2>
<div class="ds"><span id="ds">...</span><span id="dp"></span></div>
<div class="bar"><div id="bf"></div></div>
<div class="g3">
<button class="big" id="bo" data-c="open">Open</button>
<button class="big" id="bs" data-c="stop">Stop</button>
<button class="big" id="bc" data-c="close">Close</button>
</div>
<div class="row" id="gr"><span>Go to</span><input type="range" id="gp" min="0" max="100" step="1" value="0"><b id="gv"></b></div>
<div id="unk" class="hide">
<p class="hint">The bridge doesn't know where the door is. Open or close it fully once, or tell it where the door is now:</p>
<div class="g" style="margin-top:8px"><button data-c="setpos 0">It's closed now</button><button data-c="setpos 100">It's open now</button></div>
</div>
<p class="hint" id="dh"></p>
</section>

<section><h2>Remotes</h2>
<div class="rem"><b>1</b><span class="key" id="k1"></span><button data-c="learn 1">Learn</button><button data-c="forget 1">Forget</button></div>
<div class="rem"><b>2</b><span class="key" id="k2"></span><button data-c="learn 2">Learn</button><button data-c="forget 2">Forget</button></div>
<div class="rem"><b>3</b><span class="key" id="k3"></span><button data-c="learn 3">Learn</button><button data-c="forget 3">Forget</button></div>
<div class="rem"><b>4</b><span class="key" id="k4"></span><button data-c="learn 4">Learn</button><button data-c="forget 4">Forget</button></div>
<p class="hint">Learn, then press the Smilo button within 15 s. Each slot shows the remote's serial number and button. The FLASH button on the board does the same: each short press picks the next slot.</p>
</section>

<section><h2>Settings</h2>
<div class="row"><span>Remote button</span>
<button id="b_hold" data-c="behavior hold">Hold</button>
<button id="b_cycle" data-c="behavior cycle">Cycle</button></div>
<div class="row"><span>Open time (s)</span><input type="number" id="ot" min="3" max="180" step="0.1"><button data-t="opentime" data-i="ot">Save</button></div>
<div class="row"><span>Close time (s)</span><input type="number" id="ct" min="3" max="180" step="0.1"><button data-t="closetime" data-i="ct">Save</button></div>
<p class="hint">Hold: the door moves while the remote button is held. Cycle: each press goes open, stop, close, stop. Open and close time: time a full move with a stopwatch, from start until the motor stops at its limit.</p>
</section>

<section><h2>Diagnostics</h2>
<div class="g">
<button data-c="sniff 10">Sniff 10 s</button>
<button data-c="raw">Dump next Smilo frame</button>
<button class="wide" data-c="list">List remotes and settings</button>
</div>
</section>

<section><h2>Log</h2>
<pre id="log"></pre>
<form id="f"><input id="i" placeholder="any command, e.g. help" autocomplete="off" autocapitalize="off" spellcheck="false"><button>Send</button></form>
</section>
<p class="hint">Firmware <span id="fw">?</span> &middot; <a href="/update">update (OTA)</a></p>
</main>
<script>
const $=id=>document.getElementById(id),L=$('log'),S=$('st'),G=$('gp');
let next=0,drag=false;
function cmd(c,b){
  if(b)b.classList.add('busy');
  return fetch('/cmd',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:'c='+encodeURIComponent(c)})
    .catch(()=>{}).finally(()=>{if(b)b.classList.remove('busy');stat(true)});
}
document.querySelectorAll('button[data-c]').forEach(b=>b.onclick=()=>cmd(b.dataset.c,b));
document.querySelectorAll('button[data-t]').forEach(b=>b.onclick=()=>{
  const v=$(b.dataset.i).value;if(v)cmd(b.dataset.t+' '+v,b);
});
G.oninput=()=>{drag=true;$('gv').textContent=G.value+'%'};
G.onchange=()=>{drag=false;cmd('pos '+G.value)};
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
const NAMES={closed:'Closed',open:'Open',stopped:'Stopped',opening:'Opening...',closing:'Closing...',unknown:'Position unknown'};
let timer;
async function stat(once){
  let fast=false;
  try{
    const s=await(await fetch('/status',{cache:'no-store'})).json();
    const known=s.pos>=0,moving=s.door==='opening'||s.door==='closing';
    fast=moving;
    S.textContent=s.ip+' · '+s.rssi+' dBm · up '+Math.floor(s.up/60)+' min · MQTT '+(s.mqtt?'on':'off')+' · '+s.mode;
    $('fw').textContent=s.build||'?';
    $('ds').textContent=NAMES[s.door]||s.door;
    $('dp').textContent=known&&s.door!=='open'&&s.door!=='closed'?s.pos+'%':'';
    $('bf').style.width=(known?s.pos:0)+'%';
    $('bo').classList.toggle('moving',s.door==='opening');
    $('bc').classList.toggle('moving',s.door==='closing');
    $('unk').classList.toggle('hide',known||moving);
    $('gr').classList.toggle('hide',!known);
    if(!drag&&known){G.value=s.pos;$('gv').textContent=s.pos+'%'}
    $('dh').textContent='A remote press will '+s.next+' the door.';
    for(let i=0;i<4;i++){
      const k=$('k'+(i+1)),v=s.keys[i];
      k.textContent=s.learn===i+1?'press it now...':v?v.replace('/',' · btn '):'(empty)';
      k.classList.toggle('learn',s.learn===i+1);
    }
    $('b_hold').classList.toggle('sel',s.beh==='hold');$('b_cycle').classList.toggle('sel',s.beh==='cycle');
    for(const [id,v] of [['ot',s.ot],['ct',s.ct]])if(document.activeElement!==$(id))$(id).value=v;
  }catch(e){S.textContent='offline, retrying...'}
  if(once!==true){clearTimeout(timer);timer=setTimeout(stat,fast?400:1000)}
}
poll();stat();
</script>
</body></html>
)HTML";
