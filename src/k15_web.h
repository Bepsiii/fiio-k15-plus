// k15_web.h: Ultra-lightweight embedded HTTP configurator for K15+ (TCP :15444).
// Runs inside k15-spotbridge's existing poll() loop: 0 extra daemons, 0% idle CPU, 0 heap allocs.

#ifndef K15_WEB_H
#define K15_WEB_H

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include "k15_lights.h"
#include "k15_version.h"
#include "k15_web_proto.h"

#define K15_WEB_PORT        15444
#define K15_WEB_MAX_CLIENTS 4
#define K15_WEB_TIMEOUT_MS  3000ULL

typedef struct {
    int fd;
    uint64_t opened_ms;
    char rx[K15_WEB_MAX_HDR + K15_WEB_MAX_BODY + 4];
    size_t rx_len;
    int sending;
    char tx_hdr[320];
    size_t tx_hdr_len;
    size_t tx_hdr_off;
    const char *tx_body;
    size_t tx_body_len;
    size_t tx_body_off;
    char tx_buf[5120];
} k15_web_client_t;

typedef struct {
    int srv_fd;
    k15_web_client_t clients[K15_WEB_MAX_CLIENTS];
    // Non-blocking background Govee scan / status worker (raw observations only)
    int scan_pipe_fd;
    pid_t scan_pid;
    size_t scan_got;
    k15_govee_scan_msg_t scan_rx;
    int govee_pwr[MAX_GOVEE_DEVS];
    char govee_pwr_id[MAX_GOVEE_DEVS][32];
    char govee_pwr_ip[MAX_GOVEE_DEVS][24];
    int govee_pwr_n;
    // Demand-driven 1 Hz K15 CPU & RAM telemetry (active only while browser is open)
    uint64_t last_web_req_ms;
    uint64_t prev_cpu_busy;
    uint64_t prev_cpu_tot;
    uint64_t last_stat_ms;
    int cpu_pct;
    unsigned long mem_total_kb;
    unsigned long mem_avail_kb;
    unsigned long uptime_sec;
} k15_web_srv_t;

// Snapshot of live bridge state passed to GET /api/status
typedef struct {
    int input_mode;
    int pc_connected;
    int spot_active;
    const char *np_source;
    const char *np_state;
    const char *np_title;
    const char *np_artist;
    const char *np_album;
    const char *np_format;
    uint32_t np_rate_milli;
    int np_lyrics;
    uint8_t c1[3];
    uint8_t c2[3];
    uint8_t art_c1[3];
    uint8_t art_c2[3];
} k15_web_ctx_t;

// Result flags returned back to k15-spotbridge main loop when browser mutates config or sends commands
typedef struct {
    int cfg_changed;
    int want_led_refresh;
    int want_govee_refresh;
    int want_govee_cancel;
    char ctl_cmds[8]; // queued 'p', 'n', 'b' commands
    int ctl_n;
} k15_web_act_t;

// Self-contained flagship dark Hi-Fi HTML/CSS/JS configurator stored strictly in .rodata (0 heap)
static const char k15_web_index_html[] =
"<!DOCTYPE html><html lang=en><head><meta charset=utf-8>"
"<meta name=viewport content=\"width=device-width,initial-scale=1\">"
"<title>K15+ Configurator</title><style>"
":root{--bg:#121316;--card:#1c1e22;--card2:#24272c;--line:#2d3138;--txt:#e4e9ef;--sub:#8f98a3;--acc:#61cfcc;--ok:#38d86c;--warn:#d8b044;--bad:#e06464}"
"*{box-sizing:border-box}body{margin:0;background:radial-gradient(circle at top,#1c2128 0%,var(--bg) 52%);color:var(--txt);font:14px/1.45 system-ui,-apple-system,Segoe UI,sans-serif;padding:18px 14px 36px}"
".wrap{max-width:720px;margin:0 auto;display:grid;gap:14px}"
".top{display:flex;justify-content:space-between;align-items:center;gap:10px;flex-wrap:wrap}"
".brand{display:flex;align-items:baseline;gap:8px}.brand b{font-size:22px;letter-spacing:.3px}.brand span{color:var(--acc)}.ver{font-size:12px;color:var(--sub);background:var(--card);border:1px solid var(--line);border-radius:99px;padding:2px 9px}"
".badges{display:flex;gap:7px;flex-wrap:wrap}.badge{display:inline-flex;align-items:center;gap:6px;background:var(--card);border:1px solid var(--line);border-radius:99px;padding:4px 11px;font-size:12px;color:var(--sub)}"
".dot{width:8px;height:8px;border-radius:50%;display:inline-block;flex:0 0 auto}.on{background:var(--ok)}.off{background:#6d757e}.unk{background:var(--warn)}"
".stats{display:grid;grid-template-columns:repeat(3,1fr);gap:10px}"
"@media(max-width:560px){.stats{grid-template-columns:1fr 1fr}}"
".scard{background:var(--card);border:1px solid var(--line);border-radius:12px;padding:10px 13px}"
".slbl{display:flex;justify-content:space-between;font-size:11px;text-transform:uppercase;letter-spacing:.7px;color:var(--sub);margin-bottom:6px}"
".slbl strong{color:var(--txt);font-size:13px;letter-spacing:0}"
".meter{height:5px;border-radius:5px;background:#2b2f36;overflow:hidden}.meter i{display:block;height:100%;background:var(--acc);border-radius:5px;transition:width .35s}"
".card{background:var(--card);border:1px solid var(--line);border-radius:15px;padding:16px 18px;box-shadow:0 8px 24px rgba(0,0,0,.22)}"
".chdr{display:flex;justify-content:space-between;align-items:center;gap:10px;margin-bottom:12px}"
".chdr h2{margin:0;font-size:12px;text-transform:uppercase;letter-spacing:.9px;color:var(--sub)}"
".gbar{height:4px;border-radius:4px;margin-bottom:13px;background:var(--line);transition:background .35s}"
".np{display:flex;justify-content:space-between;align-items:center;gap:12px;flex-wrap:wrap}"
".npt{font-size:19px;font-weight:650;color:#f5f8fc}.npa{color:var(--sub);font-size:13px;margin-top:3px}"
".ctl{display:flex;gap:8px}"
"button{background:var(--card2);color:var(--txt);border:1px solid var(--line);border-radius:10px;padding:8px 13px;font:inherit;cursor:pointer;transition:.12s}"
"button:hover{border-color:#535a66;background:#2b2f36}button:disabled{opacity:.5;cursor:default}"
"button.pri{background:var(--acc);color:#101417;border-color:var(--acc);font-weight:600}button.pri:hover{filter:brightness(1.06)}"
"button.sm{padding:5px 10px;font-size:12px;border-radius:8px}button.del{color:var(--bad)}"
".row{display:flex;justify-content:space-between;align-items:center;gap:14px;padding:10px 0;border-top:1px solid #262a30}"
".row:first-of-type{border-top:0;padding-top:2px}.row:last-child{padding-bottom:2px}"
".row small{display:block;color:var(--sub);font-size:12px;margin-top:1px}"
".seg{display:inline-flex;background:#131518;border:1px solid var(--line);border-radius:10px;padding:3px;gap:3px;flex-wrap:wrap}"
".seg button{background:transparent;border:0;padding:6px 11px;border-radius:7px;font-size:12px;color:var(--sub)}"
".seg button:hover{color:var(--txt);background:#1f2228}.seg button.on{background:var(--acc);color:#101417;font-weight:600}"
".sw{position:relative;width:44px;height:24px;flex:0 0 auto}.sw input{opacity:0;width:0;height:0}"
".sw span{position:absolute;inset:0;background:#343942;border-radius:99px;cursor:pointer;transition:.15s}"
".sw span:before{content:\"\";position:absolute;width:18px;height:18px;left:3px;top:3px;background:#f4f6f8;border-radius:50%;transition:.15s}"
".sw input:checked+span{background:var(--acc)}.sw input:checked+span:before{transform:translateX(20px)}"
".rng{display:flex;align-items:center;gap:9px;min-width:220px}input[type=range]{flex:1;accent-color:var(--acc)}"
".knobs{display:flex;justify-content:center;gap:28px;padding:10px 0 4px}"
".knob{display:flex;align-items:center;gap:8px;background:#14161a;border:1px solid var(--line);border-radius:99px;padding:7px 14px}"
".knob span{font-size:11px;color:var(--sub);margin-right:4px}"
".led{width:13px;height:13px;border-radius:50%;border:1px solid rgba(255,255,255,.18);transition:background .2s,box-shadow .2s}"
".cpick{display:grid;gap:10px;background:#16181c;border:1px solid var(--line);border-radius:12px;padding:12px;margin-top:8px}"
".cprow{display:flex;align-items:center;gap:10px;flex-wrap:wrap;justify-content:space-between}"
".cwell{display:flex;align-items:center;gap:8px;background:var(--card2);border:1px solid var(--line);border-radius:9px;padding:5px 10px}"
".cwell input[type=color]{width:28px;height:24px;border:0;background:none;padding:0;cursor:pointer}"
".cwell code{font-size:12px;color:var(--txt);text-transform:uppercase}"
".presets{display:flex;gap:7px;flex-wrap:wrap}"
".pre{display:inline-flex;align-items:center;gap:6px;padding:5px 9px;border-radius:99px;font-size:12px;background:var(--card2);border:1px solid var(--line);cursor:pointer}"
".pre i{width:18px;height:10px;border-radius:99px;display:inline-block}"
".gv{display:grid;gap:10px;margin-top:8px}.gitem{background:#16181c;border:1px solid var(--line);border-radius:11px;padding:11px;display:grid;gap:8px}"
".gtop{display:flex;justify-content:space-between;align-items:center;gap:8px;flex-wrap:wrap}"
".gmeta{display:flex;align-items:center;gap:8px;font-size:12px;color:var(--sub)}.gmeta strong{color:var(--txt);font-size:14px}"
".gctrls{display:flex;gap:8px;flex-wrap:wrap;align-items:center}"
"input[type=text],select{background:var(--card2);color:var(--txt);border:1px solid var(--line);border-radius:8px;padding:6px 9px;font:12px inherit}"
"input[type=text]{flex:1;min-width:130px}"
".hide{display:none!important}.msg{text-align:center;font-size:12px;color:var(--acc);min-height:18px}"
"</style></head><body><div class=wrap>"
"<div class=top><div class=brand><b>K15<span>+</span></b><span class=ver id=p-ver>v--</span></div>"
"<div class=badges><span class=badge><i class=\"dot on\"></i><span id=p-in>--</span></span>"
"<span class=badge><i class=\"dot off\" id=d-pc></i><span id=p-pc>PC Offline</span></span></div></div>"
"<div class=stats>"
"<div class=scard><div class=slbl><span>K15 CPU</span><strong id=s-cpu>--%</strong></div><div class=meter><i id=m-cpu style=width:0%></i></div></div>"
"<div class=scard><div class=slbl><span>K15 RAM</span><strong id=s-ram>--</strong></div><div class=meter><i id=m-ram style=width:0%></i></div></div>"
"<div class=scard><div class=slbl><span>Uptime</span><strong id=s-up>--</strong></div><div style=\"font-size:11px;color:var(--sub)\" id=s-free>-- free</div></div></div>"
"<div class=card><div class=gbar id=cbar></div><div class=np>"
"<div><div class=npt id=np-t>Idle</div><div class=npa id=np-a>Nothing playing</div></div>"
"<div class=ctl><button onclick=\"ctl('b')\" title=Previous>&#9664;&#9664;</button>"
"<button class=pri onclick=\"ctl('p')\" id=b-play>Play / Pause</button>"
"<button onclick=\"ctl('n')\" title=Next>&#9654;&#9654;</button></div></div></div>"
"<div class=card><div class=chdr><h2>Display &amp; Controls</h2></div>"
"<div class=row><div>Volume display<small>Stock FiiO shows the original 0-100 tick screen</small></div>"
"<div class=seg><button id=v0 onclick=\"setCfg({vol_style:0})\">Stock FiiO</button>"
"<button id=v1 onclick=\"setCfg({vol_style:1})\">Compact</button>"
"<button id=v2 onclick=\"setCfg({vol_style:2})\">Top Bar</button></div></div>"
"<div class=row><div>Auto-open USB Now Playing<small>Open automatically when Windows starts playback</small></div>"
"<label class=sw><input type=checkbox id=c-auto onchange=\"setCfg({auto_usb:this.checked?1:0})\"><span></span></label></div>"
"<div class=row><div>Start USB in Simple Lyrics view<small>Open straight to synced lyrics &amp; left scrub bar</small></div>"
"<label class=sw><input type=checkbox id=c-simp onchange=\"setCfg({simple_default:this.checked?1:0})\"><span></span></label></div>"
"<div class=row><div>Blurred artwork backdrop<small>Blends seamlessly behind FiiO's live top bar</small></div>"
"<label class=sw><input type=checkbox id=c-amb onchange=\"setCfg({ambient_bg:this.checked?22:0})\"><span></span></label></div>"
"<div class=\"row hide\" id=r-ambs><div>Backdrop intensity<small>How vivid the blurred album glow looks</small></div>"
"<div class=rng><input type=range id=c-ambs min=5 max=45 step=1 value=22 "
"oninput=\"$('v-ambs').textContent=this.value+'%'\" onchange=\"setCfg({ambient_bg:this.value})\">"
"<span id=v-ambs style=\"min-width:40px;text-align:right;font-size:12px\">22%</span></div></div>"
"<div class=row><div>Spectrum visualiser<small>Saved view for the 50 fps FFT screen</small></div>"
"<div class=seg><button id=f0 onclick=\"setCfg({fft_curve:0})\">Bars</button>"
"<button id=f1 onclick=\"setCfg({fft_curve:1})\">Curves</button></div></div>"
"<div class=row><div>Lyrics timing offset<small>Fine-tune synced lyric cues (-2000 to +2000 ms)</small></div>"
"<div class=rng><input type=range id=c-off min=-2000 max=2000 step=50 value=0 "
"oninput=\"$('v-off').textContent=(this.value>0?'+':'')+this.value+' ms'\" onchange=\"setCfg({lyrics_offset:this.value})\">"
"<span id=v-off style=\"min-width:60px;text-align:right;font-size:12px\">0 ms</span>"
"<button class=sm onclick=\"setCfg({lyrics_offset:0})\">0</button></div></div></div>"
"<div class=card><div class=chdr><h2>Knob Lighting &amp; Color Studio</h2></div>"
"<div class=row><div>Front knob RGB LEDs<small>Follows FiiO's hardware brightness setting</small></div>"
"<label class=sw><input type=checkbox id=c-ken onchange=\"setCfg({knob_enable:this.checked?1:0})\"><span></span></label></div>"
"<div class=row><div>Knob pattern</div><div class=seg>"
"<button id=k0 onclick=\"setCfg({knob_mode:0,knob_enable:1})\">Gradient</button>"
"<button id=k1 onclick=\"setCfg({knob_mode:1,knob_enable:1})\">Split</button>"
"<button id=k2 onclick=\"setCfg({knob_mode:2,knob_enable:1})\">Solid</button></div></div>"
"<div class=knobs><div class=knob><span>LEFT</span><i class=led id=l0></i><i class=led id=l1></i><i class=led id=l2></i></div>"
"<div class=knob><span>RIGHT</span><i class=led id=l3></i><i class=led id=l4></i><i class=led id=l5></i></div></div>"
"<div class=row><div>Color source<small>Sync to song cover art or lock custom colors</small></div>"
"<div class=seg><button id=m0 onclick=\"setCfg({color_mode:0})\">Album Art</button>"
"<button id=m1 onclick=\"setCfg({color_mode:1})\">Custom</button></div></div>"
"<div class=cpick id=cpbox><div class=cprow>"
"<label class=cwell><span>Primary</span><input type=color id=p-c1 value=#008cff oninput=\"previewCol()\" onchange=\"applyCol()\"><code id=h-c1>#008CFF</code></label>"
"<button class=sm onclick=\"swapCol()\" title=\"Swap colors\">&#8644; Swap</button>"
"<label class=cwell><span>Accent</span><input type=color id=p-c2 value=#61cfcc oninput=\"previewCol()\" onchange=\"applyCol()\"><code id=h-c2>#61CFCC</code></label></div>"
"<div class=presets id=presets></div></div></div>"
"<div class=card><div class=chdr><h2>Govee LAN Room Lights</h2>"
"<label style=\"display:flex;align-items:center;gap:8px;font-size:12px;color:var(--sub)\">Enable Govee"
"<span class=sw><input type=checkbox id=c-gui onchange=\"setCfg({govee_ui:this.checked?1:0,govee_enable:this.checked?1:0})\"><span></span></span></label></div>"
"<div id=g-off class=\"hide\" style=\"color:var(--sub);font-size:13px\">Govee room lighting is turned off and hidden from the K15 Lights menu.</div>"
"<div id=g-body><div class=row><div>Sync enabled ON lights<small>Strictly skips lights that are OFF or unreachable</small></div>"
"<div style=\"display:flex;align-items:center;gap:8px\">"
"<button class=sm onclick=\"scan('status')\" id=b-ref>Refresh</button>"
"<button class=\"sm pri\" onclick=\"scan('scan')\" id=b-scan>Scan LAN</button>"
"<label class=sw><input type=checkbox id=c-gen onchange=\"setCfg({govee_enable:this.checked?1:0})\"><span></span></label></div></div>"
"<div class=gv id=glist></div></div></div>"
"<div class=msg id=msg></div></div><script>"
"const $=id=>document.getElementById(id);let busy=false,lastGKey='',lastG=[],autoRef=false,curCfg=null;"
"const H={'X-K15':'1','Content-Type':'application/x-www-form-urlencoded'};"
"const PRE=[['FiiO Cyan','#008cff','#61cfcc'],['Warm Tube','#ff7a18','#ffb84d'],['Synthwave','#ff2e93','#00e5ff'],"
"['Emerald','#00c864','#38f9d7'],['Royal Violet','#7c4dff','#ff6ec7'],['Crimson','#e53935','#ff9100'],['Pure White','#f0f4f8','#90caf9']];"
"function mk(t,c,txt){const e=document.createElement(t);if(c)e.className=c;if(txt!==undefined)e.textContent=txt;return e;}"
"PRE.forEach((p,i)=>{const b=mk('button','pre');const sw=mk('i');sw.style.background='linear-gradient(90deg,'+p[1]+','+p[2]+')';b.append(sw,p[0]);b.addEventListener('click',()=>pickPre(i));$('presets').append(b);});"
"function note(t){$('msg').textContent=t||'';if(t)setTimeout(()=>{if($('msg').textContent===t)$('msg').textContent='';},2800);}"
"async function post(u,o){const r=await fetch(u,{method:'POST',headers:H,body:new URLSearchParams(o)});if(!r.ok){let m='HTTP '+r.status;try{const j=await r.json();if(j&&j.error)m=j.error;}catch(_){}throw new Error(m);}return r.json();}"
"async function setCfg(o){try{const d=await post('/api/config',o);render(d);note('Saved');}catch(e){note(e.message);poll();}}"
"async function ctl(c){try{await post('/api/ctl',{cmd:c});setTimeout(poll,250);}catch(e){note(e.message);}}"
"async function scan(m){try{$('b-scan').disabled=true;note(m==='scan'?'Scanning LAN...':'Refreshing status...');await post('/api/scan',{mode:m});setTimeout(poll,600);}catch(e){$('b-scan').disabled=false;note(e.message);}}"
"async function gSave(idx,fields){const item=lastG[idx];if(!item)return;try{const d=await post('/api/govee',Object.assign({idx,id:item.id||''},fields));lastGKey='';render(d);note('Saved light');}catch(e){note(e.message);poll();}}"
"function gDel(idx){const item=lastG[idx];if(!item)return;if(confirm('Forget '+(item.alias||item.sku)+'?'))gSave(idx,{action:'delete'});}"
"function hexRgb(h){const n=parseInt(h.slice(1),16);return[(n>>16)&255,(n>>8)&255,n&255];}"
"function mixHex(a,b,t){const A=hexRgb(a),B=hexRgb(b);return'#'+[0,1,2].map(i=>Math.round(A[i]+(B[i]-A[i])*t).toString(16).padStart(2,'0')).join('');}"
"function drawKnobs(en,mode,c1,c2){for(let i=0;i<6;i++){const el=$('l'+i);if(!en){el.style.background='#2a2d33';el.style.boxShadow='none';continue;}"
"const t=mode===0?i/5:(mode===1?(i<3?0:1):0);const c=mixHex(c1,c2,t);el.style.background=c;el.style.boxShadow='0 0 8px '+c;}}"
"function previewCol(){const c1=$('p-c1').value,c2=$('p-c2').value;$('h-c1').textContent=c1;$('h-c2').textContent=c2;"
"drawKnobs(curCfg?curCfg.knob_enable:1,curCfg?curCfg.knob_mode:0,c1,c2);}"
"function applyCol(){setCfg({color_mode:1,knob_enable:1,custom_c1:$('p-c1').value,custom_c2:$('p-c2').value});}"
"function swapCol(){const a=$('p-c1').value,b=$('p-c2').value;$('p-c1').value=b;$('p-c2').value=a;previewCol();applyCol();}"
"function pickPre(i){const p=PRE[i];$('p-c1').value=p[1];$('p-c2').value=p[2];previewCol();applyCol();}"
"function fmtUp(s){s=Math.floor(s||0);const d=Math.floor(s/86400),h=Math.floor((s%86400)/3600),m=Math.floor((s%3600)/60);return d?(d+'d '+h+'h'):(h?(h+'h '+m+'m'):(m+'m'));}"
"function render(d){if(!d||!d.cfg)return;const c=d.cfg,np=d.now_playing||{};curCfg=c;"
"$('p-ver').textContent='v'+d.version;$('p-in').textContent=d.input_name;"
"$('d-pc').className='dot '+(d.pc_connected?'on':'off');$('p-pc').textContent=d.pc_connected?'PC Connected':'PC Offline';"
"const cpu=Math.max(0,Math.min(100,d.cpu_pct||0));$('s-cpu').textContent=cpu+'%';$('m-cpu').style.width=cpu+'%';"
"const tot=d.mem_total_kb||1,av=d.mem_avail_kb||0,used=Math.max(0,tot-av),rp=Math.round((used*100)/tot);"
"$('s-ram').textContent=Math.round(used/1024)+' / '+Math.round(tot/1024)+' MB ('+rp+'%)';$('m-ram').style.width=rp+'%';"
"$('s-up').textContent=fmtUp(d.uptime_sec);$('s-free').textContent=Math.round(av/1024)+' MB available';"
"const c1=(d.colors&&d.colors.c1)||'#008cff',c2=(d.colors&&d.colors.c2)||'#61cfcc';"
"$('cbar').style.background='linear-gradient(90deg,'+c1+','+c2+')';"
"const act=np.state==='playing'||np.state==='paused';"
"$('np-t').textContent=act&&np.title?np.title:'Idle';"
"$('np-a').textContent=act?[np.artist,np.album,np.source,np.format].filter(Boolean).join(' · '):'Waiting for playback on '+d.input_name;"
"$('b-play').textContent=np.state==='playing'?'Pause':'Play';"
"for(let i=0;i<3;i++)$('v'+i).className=(c.vol_style===i)?'on':'';"
"$('c-auto').checked=!!c.auto_usb;$('c-simp').checked=!!c.simple_default;$('c-amb').checked=c.ambient_bg>0;"
"$('r-ambs').className='row'+(c.ambient_bg>0?'':' hide');"
"if(document.activeElement!==$('c-ambs')&&c.ambient_bg>0){$('c-ambs').value=c.ambient_bg;$('v-ambs').textContent=c.ambient_bg+'%';}"
"$('f0').className=c.fft_curve?'':'on';$('f1').className=c.fft_curve?'on':'';"
"if(document.activeElement!==$('c-off')){$('c-off').value=c.lyrics_offset;$('v-off').textContent=(c.lyrics_offset>0?'+':'')+c.lyrics_offset+' ms';}"
"$('c-ken').checked=!!c.knob_enable;for(let i=0;i<3;i++)$('k'+i).className=(c.knob_enable&&c.knob_mode===i)?'on':'';"
"$('m0').className=c.color_mode?'':'on';$('m1').className=c.color_mode?'on':'';"
"if(document.activeElement!==$('p-c1')&&document.activeElement!==$('p-c2')){"
"const cc1=c.custom_c1||'#008cff',cc2=c.custom_c2||'#61cfcc';$('p-c1').value=cc1;$('p-c2').value=cc2;$('h-c1').textContent=cc1;$('h-c2').textContent=cc2;"
"drawKnobs(c.knob_enable,c.knob_mode,c1,c2);}"
"$('c-gui').checked=!!c.govee_ui;$('g-off').className=c.govee_ui?'hide':'';$('g-body').className=c.govee_ui?'':'hide';"
"$('c-gen').checked=!!c.govee_enable;$('b-scan').disabled=!!d.scanning;$('b-scan').textContent=d.scanning?'Scanning...':'Scan LAN';"
"if(c.govee_ui){const g=d.govee||[];lastG=g;const gk=JSON.stringify(g);"
"if(!autoRef&&g.length&&!d.scanning&&g.every(x=>x.power_on===-1)){autoRef=true;scan('status');}"
"const ae=document.activeElement;const editing=ae&&ae.dataset&&ae.dataset.gidx!==undefined;"
"if(gk!==lastGKey&&!editing){lastGKey=gk;const el=$('glist');el.replaceChildren();"
"if(!g.length){const em=mk('div','','No Govee lights saved yet. Tap Scan LAN above.');em.style.cssText='color:var(--sub);font-size:13px;padding:6px 0';el.append(em);}"
"else{g.forEach(x=>{const it=mk('div','gitem'),top=mk('div','gtop'),meta=mk('div','gmeta');"
"const dc=x.power_on===1?'on':(x.power_on===0?'off':'unk'),dl=x.power_on===1?'ON':(x.power_on===0?'OFF':'Unknown');"
"meta.append(mk('span','dot '+dc),mk('strong','',x.alias||x.sku),mk('span','',x.sku+' · '+x.ip+' · '+dl));"
"const sw=mk('label','sw'),cb=mk('input');cb.type='checkbox';cb.checked=!!x.enabled;cb.addEventListener('change',()=>gSave(x.idx,{enabled:cb.checked?1:0}));"
"sw.append(cb,mk('span'));top.append(meta,sw);"
"const ct=mk('div','gctrls'),inp=mk('input');inp.type='text';inp.maxLength=23;inp.placeholder='Friendly alias';inp.value=x.alias||'';inp.dataset.gidx=String(x.idx);"
"const rb=mk('button','sm','Rename');rb.addEventListener('click',()=>gSave(x.idx,{alias:inp.value}));"
"const sel=mk('select');['Auto','Primary','Accent','Blend'].forEach((r,ri)=>{const op=mk('option','',r);op.value=String(ri);if(x.role===ri)op.selected=true;sel.append(op);});"
"sel.addEventListener('change',()=>gSave(x.idx,{role:sel.value}));"
"const db=mk('button','sm del','Forget');db.addEventListener('click',()=>gDel(x.idx));"
"ct.append(inp,rb,sel,db);it.append(top,ct);el.append(it);});}}}"
"if(d.scanning)setTimeout(poll,650);}"
"async function poll(){if(busy||document.hidden)return;busy=true;"
"try{const r=await fetch('/api/status',{cache:'no-store'});if(r.ok)render(await r.json());}catch(e){}finally{busy=false;}}"
"document.addEventListener('visibilitychange',()=>{if(!document.hidden)poll();});"
"poll();setInterval(poll,2500);</script></body></html>";

static inline const char *k15_input_mode_name(int mode) {
    switch (mode) {
        case 1: return "USB DAC";
        case 2: return "Coaxial";
        case 3: return "Optical";
        case 4: return "Bluetooth";
        case 5: return "AirPlay";
        case 6: return "Roon";
        case 7: return "Streaming";
        case 8: return "Local Play";
        default: return "Other";
    }
}

static inline void k15_web_sample_sys(k15_web_srv_t *s, uint64_t now) {
    if (s->last_stat_ms != 0 && (now - s->last_stat_ms) < 1000ULL) return;
    s->last_stat_ms = now;

    FILE *f = fopen("/proc/stat", "r");
    if (f) {
        char line[160];
        if (fgets(line, sizeof(line), f)) {
            unsigned long long u = 0, n = 0, sys = 0, id = 0, io = 0, irq = 0, sirq = 0, st = 0;
            if (sscanf(line, "cpu %llu %llu %llu %llu %llu %llu %llu %llu",
                       &u, &n, &sys, &id, &io, &irq, &sirq, &st) >= 4) {
                uint64_t busy = (uint64_t)(u + n + sys + irq + sirq + st);
                uint64_t tot  = busy + (uint64_t)(id + io);
                if (s->prev_cpu_tot > 0 && tot > s->prev_cpu_tot) {
                    uint64_t db = busy - s->prev_cpu_busy;
                    uint64_t dt = tot - s->prev_cpu_tot;
                    int pct = (int)((db * 100ULL + dt / 2ULL) / dt);
                    s->cpu_pct = pct < 0 ? 0 : (pct > 100 ? 100 : pct);
                }
                s->prev_cpu_busy = busy;
                s->prev_cpu_tot = tot;
            }
        }
        fclose(f);
    }

    f = fopen("/proc/meminfo", "r");
    if (f) {
        char line[128];
        unsigned long mt = 0, ma = 0;
        while (fgets(line, sizeof(line), f)) {
            if (sscanf(line, "MemTotal: %lu kB", &mt) == 1) continue;
            if (sscanf(line, "MemAvailable: %lu kB", &ma) == 1) continue;
            if (mt && ma) break;
        }
        fclose(f);
        if (mt) s->mem_total_kb = mt;
        if (ma) s->mem_avail_kb = ma;
    }

    f = fopen("/proc/uptime", "r");
    if (f) {
        double up = 0.0;
        if (fscanf(f, "%lf", &up) == 1 && up >= 0.0) s->uptime_sec = (unsigned long)up;
        fclose(f);
    }
}

static inline int k15_web_open_listener(void) {
    int fd = socket(AF_INET, SOCK_STREAM | O_NONBLOCK | O_CLOEXEC, 0);
    if (fd < 0) return -1;
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(K15_WEB_PORT);
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(fd, 4) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static inline void k15_web_init(k15_web_srv_t *s, int enable) {
    memset(s, 0, sizeof(*s));
    s->srv_fd = enable ? k15_web_open_listener() : -1;
    s->scan_pipe_fd = -1;
    s->scan_pid = -1;
    for (int i = 0; i < K15_WEB_MAX_CLIENTS; i++) s->clients[i].fd = -1;
}

static inline void k15_web_close_client(k15_web_client_t *c) {
    if (c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
    }
    c->rx_len = 0;
    c->sending = 0;
    c->tx_hdr_len = c->tx_hdr_off = 0;
    c->tx_body = NULL;
    c->tx_body_len = c->tx_body_off = 0;
}

static inline void k15_web_cancel_scan(k15_web_srv_t *s) {
    if (s->scan_pipe_fd >= 0) {
        close(s->scan_pipe_fd);
        s->scan_pipe_fd = -1;
    }
    if (s->scan_pid > 0) {
        kill(s->scan_pid, SIGTERM);
        s->scan_pid = -1;
    }
    s->scan_got = 0;
}

static inline void k15_web_set_enabled(k15_web_srv_t *s, int enable) {
    if (enable && s->srv_fd < 0) {
        s->srv_fd = k15_web_open_listener();
    } else if (!enable) {
        if (s->srv_fd >= 0) { close(s->srv_fd); s->srv_fd = -1; }
        for (int i = 0; i < K15_WEB_MAX_CLIENTS; i++) k15_web_close_client(&s->clients[i]);
        k15_web_cancel_scan(s);
        s->last_web_req_ms = 0;
        s->last_stat_ms = 0;
    }
}

static inline void k15_web_shutdown(k15_web_srv_t *s) {
    k15_web_set_enabled(s, 0);
}

static inline int k15_web_lookup_pwr(const k15_web_srv_t *s, const govee_dev_t *g) {
    for (int i = 0; i < s->govee_pwr_n; i++) {
        if ((g->id[0] && s->govee_pwr_id[i][0] && strcmp(g->id, s->govee_pwr_id[i]) == 0) ||
            (!g->id[0] && g->ip[0] && strcmp(g->ip, s->govee_pwr_ip[i]) == 0)) {
            return s->govee_pwr[i];
        }
    }
    return g->power_on;
}

static inline void k15_web_start_scan(k15_web_srv_t *s, const lights_cfg_t *cfg, int full_scan) {
    if (!cfg->govee_ui || s->scan_pipe_fd >= 0) return;
    int pfd[2];
    if (pipe(pfd) != 0) return;
    if (fcntl(pfd[0], F_SETFL, O_NONBLOCK) < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return;
    }
    fcntl(pfd[0], F_SETFD, FD_CLOEXEC);
    fcntl(pfd[1], F_SETFD, FD_CLOEXEC);

    lights_cfg_t snap = *cfg;
    pid_t pid = fork();
    if (pid == 0) {
        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGHUP, SIG_IGN);
        for (int fd = 3; fd < 64; fd++) {
            if (fd != pfd[1]) close(fd);
        }
        k15_govee_scan_msg_t msg;
        govee_run_scan_msg(&snap, full_scan, full_scan ? 1500 : 450, &msg);
        const uint8_t *p = (const uint8_t *)&msg;
        size_t rem = sizeof(msg);
        while (rem > 0) {
            ssize_t w = write(pfd[1], p, rem);
            if (w <= 0) break;
            p += w;
            rem -= (size_t)w;
        }
        close(pfd[1]);
        _exit(0);
    } else if (pid > 0) {
        close(pfd[1]);
        s->scan_pipe_fd = pfd[0];
        s->scan_pid = pid;
        s->scan_got = 0;
    } else {
        close(pfd[0]);
        close(pfd[1]);
    }
}

static inline int k15_web_poll_scan(k15_web_srv_t *s, lights_cfg_t *cfg) {
    if (s->scan_pipe_fd < 0) return 0;
    uint8_t *dst = (uint8_t *)&s->scan_rx;
    for (;;) {
        ssize_t r = read(s->scan_pipe_fd, dst + s->scan_got, sizeof(s->scan_rx) - s->scan_got);
        if (r > 0) {
            s->scan_got += (size_t)r;
            if (s->scan_got >= sizeof(s->scan_rx)) {
                int saved = 0;
                if (cfg->govee_ui) {
                    if (govee_apply_scan_msg(cfg, &s->scan_rx, &saved) == 0 && cfg->govee_ui) {
                        s->govee_pwr_n = 0;
                        for (int i = 0; i < s->scan_rx.pwr_count && i < MAX_GOVEE_DEVS; i++) {
                            int idx = s->govee_pwr_n++;
                            s->govee_pwr[idx] = s->scan_rx.pwr[i].power_on;
                            strncpy(s->govee_pwr_id[idx], s->scan_rx.pwr[i].id,
                                    sizeof(s->govee_pwr_id[idx]) - 1);
                            s->govee_pwr_id[idx][sizeof(s->govee_pwr_id[idx]) - 1] = '\0';
                            strncpy(s->govee_pwr_ip[idx], s->scan_rx.pwr[i].ip,
                                    sizeof(s->govee_pwr_ip[idx]) - 1);
                            s->govee_pwr_ip[idx][sizeof(s->govee_pwr_ip[idx]) - 1] = '\0';
                        }
                    } else {
                        s->govee_pwr_n = 0;
                    }
                } else {
                    s->govee_pwr_n = 0;
                }
                close(s->scan_pipe_fd);
                s->scan_pipe_fd = -1;
                s->scan_pid = -1;
                s->scan_got = 0;
                return saved;
            }
        } else if (r == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) {
            close(s->scan_pipe_fd);
            s->scan_pipe_fd = -1;
            s->scan_pid = -1;
            s->scan_got = 0;
            return 0;
        } else {
            return 0;
        }
    }
}

static inline void k15_web_begin_resp(k15_web_client_t *c, int code, const char *status,
                                      const char *ctype, const char *body, size_t body_len) {
    int n = snprintf(c->tx_hdr, sizeof(c->tx_hdr),
                     "HTTP/1.1 %d %s\r\n"
                     "Content-Type: %s\r\n"
                     "Content-Length: %zu\r\n"
                     "Cache-Control: no-store\r\n"
                     "X-Content-Type-Options: nosniff\r\n"
                     "Content-Security-Policy: default-src 'self' 'unsafe-inline'; base-uri 'none'; frame-ancestors 'none'\r\n"
                     "Connection: close\r\n\r\n",
                     code, status, ctype, body_len);
    if (n < 0 || (size_t)n >= sizeof(c->tx_hdr)) {
        k15_web_close_client(c);
        return;
    }
    c->tx_hdr_len = (size_t)n;
    c->tx_hdr_off = 0;
    c->tx_body = body;
    c->tx_body_len = body_len;
    c->tx_body_off = 0;
    c->sending = 1;
}

static inline void k15_web_appendf(char *buf, size_t cap, size_t *len, const char *fmt, ...) {
    if (*len + 1 >= cap) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + *len, cap - *len, fmt, ap);
    va_end(ap);
    if (n > 0) {
        size_t add = (size_t)n;
        if (*len + add >= cap) *len = cap - 1;
        else *len += add;
    }
}

static inline void k15_web_send_status_json(k15_web_client_t *c, const k15_web_srv_t *s,
                                            const lights_cfg_t *cfg, const k15_web_ctx_t *ctx) {
    char e_src[96], e_st[48], e_title[520], e_art[520], e_alb[520], e_fmt[96];
    k15_json_escape(e_src,   sizeof(e_src),   ctx->np_source);
    k15_json_escape(e_st,    sizeof(e_st),    ctx->np_state);
    k15_json_escape(e_title, sizeof(e_title), ctx->np_title);
    k15_json_escape(e_art,   sizeof(e_art),   ctx->np_artist);
    k15_json_escape(e_alb,   sizeof(e_alb),   ctx->np_album);
    k15_json_escape(e_fmt,   sizeof(e_fmt),   ctx->np_format);

    size_t len = 0;
    char *b = c->tx_buf;
    size_t cap = sizeof(c->tx_buf);

    k15_web_appendf(b, cap, &len,
        "{\"version\":\"%s\",\"input_mode\":%d,\"input_name\":\"%s\","
        "\"cpu_pct\":%d,\"mem_total_kb\":%lu,\"mem_avail_kb\":%lu,\"uptime_sec\":%lu,"
        "\"pc_connected\":%s,\"scanning\":%s,"
        "\"colors\":{\"c1\":\"#%02x%02x%02x\",\"c2\":\"#%02x%02x%02x\"},"
        "\"now_playing\":{\"source\":\"%s\",\"state\":\"%s\",\"title\":\"%s\","
        "\"artist\":\"%s\",\"album\":\"%s\",\"format\":\"%s\","
        "\"rate_milli\":%u,\"lyrics\":%s},"
        "\"cfg\":{\"knob_enable\":%d,\"knob_mode\":%d,\"govee_enable\":%d,\"govee_ui\":%d,"
        "\"fft_curve\":%d,\"auto_usb\":%d,\"ambient_bg\":%d,"
        "\"simple_default\":%d,\"lyrics_offset\":%d,\"vol_style\":%d,"
        "\"color_mode\":%d,\"custom_c1\":\"#%06x\",\"custom_c2\":\"#%06x\",\"web_enable\":%d},"
        "\"govee\":[",
        K15_PLUS_VERSION, ctx->input_mode, k15_input_mode_name(ctx->input_mode),
        s->cpu_pct, s->mem_total_kb, s->mem_avail_kb, s->uptime_sec,
        ctx->pc_connected ? "true" : "false",
        (s->scan_pipe_fd >= 0) ? "true" : "false",
        ctx->c1[0], ctx->c1[1], ctx->c1[2], ctx->c2[0], ctx->c2[1], ctx->c2[2],
        e_src, e_st, e_title, e_art, e_alb, e_fmt,
        ctx->np_rate_milli, ctx->np_lyrics ? "true" : "false",
        cfg->knob_enable ? 1 : 0, cfg->knob_mode,
        (cfg->govee_ui && cfg->govee_enable) ? 1 : 0, cfg->govee_ui ? 1 : 0,
        cfg->fft_curve ? 1 : 0, cfg->auto_usb ? 1 : 0, cfg->ambient_bg,
        cfg->simple_default ? 1 : 0, cfg->lyrics_offset, cfg->vol_style,
        cfg->color_mode ? 1 : 0,
        (unsigned)(cfg->custom_c1 & 0xFFFFFFu), (unsigned)(cfg->custom_c2 & 0xFFFFFFu),
        cfg->web_enable ? 1 : 0);

    if (cfg->govee_ui) {
        for (int i = 0; i < cfg->govee_count && i < MAX_GOVEE_DEVS; i++) {
            const govee_dev_t *g = &cfg->govee[i];
            char e_ip[48], e_sku[48], e_id[64], e_al[64];
            k15_json_escape(e_ip,  sizeof(e_ip),  g->ip);
            k15_json_escape(e_sku, sizeof(e_sku), g->sku);
            k15_json_escape(e_id,  sizeof(e_id),  g->id);
            k15_json_escape(e_al,  sizeof(e_al),  g->alias);
            int pwr = k15_web_lookup_pwr(s, g);
            k15_web_appendf(b, cap, &len,
                "%s{\"idx\":%d,\"ip\":\"%s\",\"sku\":\"%s\",\"id\":\"%s\","
                "\"alias\":\"%s\",\"role\":%d,\"enabled\":%d,\"power_on\":%d}",
                i ? "," : "", i, e_ip, e_sku, e_id, e_al,
                g->role, g->enabled ? 1 : 0, pwr);
        }
    }
    k15_web_appendf(b, cap, &len, "]}");
    k15_web_begin_resp(c, 200, "OK", "application/json; charset=utf-8", b, len);
}

static inline void k15_web_send_err(k15_web_client_t *c, int code, const char *status) {
    int n = snprintf(c->tx_buf, sizeof(c->tx_buf), "{\"error\":\"%s\"}", status);
    if (n < 0) n = 0;
    k15_web_begin_resp(c, code, status, "application/json; charset=utf-8", c->tx_buf, (size_t)n);
}

typedef struct {
    const char *body;
    size_t body_len;
    lights_cfg_t prev;
} k15_web_cfg_mut_t;

static inline int k15_web_parse_opt_int(const char *body, size_t len, const char *key,
                                        int min_v, int max_v, int *present, int *out) {
    char val[32];
    int rc = k15_form_get_checked(body, len, key, val, sizeof(val));
    if (rc < 0) return -1;
    if (rc == 0) { *present = 0; return 0; }
    if (!k15_parse_int_range(val, min_v, max_v, out)) return -1;
    *present = 1;
    return 0;
}

static inline int k15_web_cfg_mut(lights_cfg_t *fresh, void *ud) {
    k15_web_cfg_mut_t *m = (k15_web_cfg_mut_t *)ud;
    m->prev = *fresh;
    int p = 0, iv = 0;
    char val[32];
    uint32_t hx = 0;

    if (k15_web_parse_opt_int(m->body, m->body_len, "knob_enable", 0, 1, &p, &iv) < 0) return -400;
    if (p) fresh->knob_enable = iv;
    if (k15_web_parse_opt_int(m->body, m->body_len, "knob_mode", 0, 2, &p, &iv) < 0) return -400;
    if (p) fresh->knob_mode = iv;
    if (k15_web_parse_opt_int(m->body, m->body_len, "govee_ui", 0, 1, &p, &iv) < 0) return -400;
    if (p) { fresh->govee_ui = iv; if (!iv) fresh->govee_enable = 0; }
    if (k15_web_parse_opt_int(m->body, m->body_len, "govee_enable", 0, 1, &p, &iv) < 0) return -400;
    if (p) fresh->govee_enable = fresh->govee_ui ? iv : 0;
    if (k15_web_parse_opt_int(m->body, m->body_len, "fft_curve", 0, 1, &p, &iv) < 0) return -400;
    if (p) fresh->fft_curve = iv;
    if (k15_web_parse_opt_int(m->body, m->body_len, "auto_usb", 0, 1, &p, &iv) < 0) return -400;
    if (p) fresh->auto_usb = iv;
    if (k15_web_parse_opt_int(m->body, m->body_len, "ambient_bg", 0, 45, &p, &iv) < 0) return -400;
    if (p) fresh->ambient_bg = (iv == 0) ? 0 : (iv == 1 ? 22 : (iv < 5 ? 5 : iv));
    if (k15_web_parse_opt_int(m->body, m->body_len, "simple_default", 0, 1, &p, &iv) < 0) return -400;
    if (p) fresh->simple_default = iv;
    if (k15_web_parse_opt_int(m->body, m->body_len, "lyrics_offset", -2000, 2000, &p, &iv) < 0) return -400;
    if (p) fresh->lyrics_offset = iv;
    if (k15_web_parse_opt_int(m->body, m->body_len, "vol_style", 0, 2, &p, &iv) < 0) return -400;
    if (p) fresh->vol_style = iv;
    if (k15_web_parse_opt_int(m->body, m->body_len, "color_mode", 0, 1, &p, &iv) < 0) return -400;
    if (p) fresh->color_mode = iv;

    int rc1 = k15_form_get_checked(m->body, m->body_len, "custom_c1", val, sizeof(val));
    if (rc1 < 0) return -400;
    if (rc1 == 1) {
        if (!k15_parse_hex_rgb(val, &hx)) return -400;
        fresh->custom_c1 = hx;
    }
    int rc2 = k15_form_get_checked(m->body, m->body_len, "custom_c2", val, sizeof(val));
    if (rc2 < 0) return -400;
    if (rc2 == 1) {
        if (!k15_parse_hex_rgb(val, &hx)) return -400;
        fresh->custom_c2 = hx;
    }
    return 0;
}

typedef struct {
    const char *body;
    size_t body_len;
    int deleted;
    int sync_affected;
} k15_web_govee_mut_t;

static inline int k15_web_govee_mut(lights_cfg_t *fresh, void *ud) {
    k15_web_govee_mut_t *m = (k15_web_govee_mut_t *)ud;
    m->deleted = 0;
    m->sync_affected = 0;
    if (!fresh->govee_ui) return -409;

    char val[64], req_id[40];
    int idx = -1;
    int r_idx = k15_form_get_checked(m->body, m->body_len, "idx", val, sizeof(val));
    if (r_idx != 1 || !k15_parse_int_range(val, 0, fresh->govee_count - 1, &idx))
        return -400;

    int r_id = k15_form_get_checked(m->body, m->body_len, "id", req_id, sizeof(req_id));
    if (r_id < 0) return -400;
    if (r_id == 1 && req_id[0] && fresh->govee[idx].id[0] &&
        strcmp(req_id, fresh->govee[idx].id) != 0)
        return -409;

    int r_act = k15_form_get_checked(m->body, m->body_len, "action", val, sizeof(val));
    if (r_act < 0) return -400;
    if (r_act == 1) {
        if (strcmp(val, "delete") != 0) return -400;
        govee_remove_idx(fresh, idx);
        m->deleted = 1;
        return 0;
    }

    int p = 0, iv = 0;
    if (k15_web_parse_opt_int(m->body, m->body_len, "enabled", 0, 1, &p, &iv) < 0) return -400;
    if (p && fresh->govee[idx].enabled != iv) {
        fresh->govee[idx].enabled = iv;
        if (iv && fresh->govee_ui) fresh->govee_enable = 1;
        m->sync_affected = 1;
    }
    if (k15_web_parse_opt_int(m->body, m->body_len, "role", 0, 3, &p, &iv) < 0) return -400;
    if (p && fresh->govee[idx].role != iv) {
        fresh->govee[idx].role = iv;
        m->sync_affected = 1;
    }
    int r_al = k15_form_get_checked(m->body, m->body_len, "alias", val, sizeof(val));
    if (r_al < 0) return -400;
    if (r_al == 1) {
        k15_sanitize_alias(fresh->govee[idx].alias, sizeof(fresh->govee[idx].alias), val);
    }
    return 0;
}

static inline void k15_web_dispatch(k15_web_srv_t *s, k15_web_client_t *c,
                                    const k15_http_req_t *req, uint64_t now,
                                    lights_cfg_t *cfg, const k15_web_ctx_t *ctx,
                                    k15_web_act_t *act) {
    s->last_web_req_ms = now;
    if (!req->is_post && (strcmp(req->path, "/") == 0 || strcmp(req->path, "/index.html") == 0)) {
        k15_web_begin_resp(c, 200, "OK", "text/html; charset=utf-8",
                           k15_web_index_html, sizeof(k15_web_index_html) - 1);
        return;
    }
    if (!req->is_post && strcmp(req->path, "/api/status") == 0) {
        k15_web_sample_sys(s, now);
        k15_web_send_status_json(c, s, cfg, ctx);
        return;
    }
    if (req->is_post && strcmp(req->path, "/api/config") == 0) {
        k15_web_cfg_mut_t m;
        memset(&m, 0, sizeof(m));
        m.body = req->body;
        m.body_len = req->content_len;
        int changed = 0;
        int trc = lights_cfg_transact(cfg, k15_web_cfg_mut, &m, &changed);
        if (trc == -400) { k15_web_send_err(c, 400, "Bad Request"); return; }
        if (trc != 0)    { k15_web_send_err(c, 500, "Failed to Save Config"); return; }

        if (!cfg->govee_ui) {
            k15_web_cancel_scan(s);
            s->govee_pwr_n = 0;
        }
        if (changed) {
            act->cfg_changed = 1;
            int color_changed = (cfg->color_mode != m.prev.color_mode ||
                                 cfg->custom_c1 != m.prev.custom_c1 ||
                                 cfg->custom_c2 != m.prev.custom_c2);
            if (cfg->knob_enable != m.prev.knob_enable ||
                cfg->knob_mode != m.prev.knob_mode || color_changed)
                act->want_led_refresh = 1;
            if (cfg->govee_ui != m.prev.govee_ui ||
                cfg->govee_enable != m.prev.govee_enable ||
                cfg->knob_mode != m.prev.knob_mode || color_changed) {
                if (!cfg->govee_ui || !cfg->govee_enable) act->want_govee_cancel = 1;
                else act->want_govee_refresh = 1;
            }
        }
        k15_web_ctx_t out_ctx = *ctx;
        if (cfg->color_mode) {
            out_ctx.c1[0] = (uint8_t)((cfg->custom_c1 >> 16) & 255u);
            out_ctx.c1[1] = (uint8_t)((cfg->custom_c1 >> 8) & 255u);
            out_ctx.c1[2] = (uint8_t)(cfg->custom_c1 & 255u);
            out_ctx.c2[0] = (uint8_t)((cfg->custom_c2 >> 16) & 255u);
            out_ctx.c2[1] = (uint8_t)((cfg->custom_c2 >> 8) & 255u);
            out_ctx.c2[2] = (uint8_t)(cfg->custom_c2 & 255u);
        } else {
            memcpy(out_ctx.c1, ctx->art_c1, 3);
            memcpy(out_ctx.c2, ctx->art_c2, 3);
        }
        k15_web_send_status_json(c, s, cfg, &out_ctx);
        return;
    }
    if (req->is_post && strcmp(req->path, "/api/govee") == 0) {
        k15_web_govee_mut_t m;
        memset(&m, 0, sizeof(m));
        m.body = req->body;
        m.body_len = req->content_len;
        int changed = 0;
        int trc = lights_cfg_transact(cfg, k15_web_govee_mut, &m, &changed);
        if (trc == -400) { k15_web_send_err(c, 400, "Bad Request"); return; }
        if (trc == -409) { k15_web_send_err(c, 409, "Conflict"); return; }
        if (trc != 0)    { k15_web_send_err(c, 500, "Failed to Save Config"); return; }

        if (changed) {
            act->cfg_changed = 1;
            if (m.deleted) {
                act->want_govee_cancel = 1;
            } else if (m.sync_affected) {
                if (cfg->govee_ui && cfg->govee_enable) act->want_govee_refresh = 1;
                else act->want_govee_cancel = 1;
            }
        }
        k15_web_send_status_json(c, s, cfg, ctx);
        return;
    }
    if (req->is_post && strcmp(req->path, "/api/scan") == 0) {
        if (!cfg->govee_ui) {
            k15_web_send_err(c, 409, "Govee Disabled");
            return;
        }
        char mode[16] = "scan";
        int rm = k15_form_get_checked(req->body, req->content_len, "mode", mode, sizeof(mode));
        if (rm < 0 || (rm == 1 && strcmp(mode, "scan") != 0 && strcmp(mode, "status") != 0)) {
            k15_web_send_err(c, 400, "Bad Request");
            return;
        }
        int full = (strcmp(mode, "status") != 0);
        k15_web_start_scan(s, cfg, full);
        k15_web_send_status_json(c, s, cfg, ctx);
        return;
    }
    if (req->is_post && strcmp(req->path, "/api/ctl") == 0) {
        char cmd[8];
        if (k15_form_get_checked(req->body, req->content_len, "cmd", cmd, sizeof(cmd)) != 1 ||
            (strcmp(cmd, "p") != 0 && strcmp(cmd, "n") != 0 && strcmp(cmd, "b") != 0)) {
            k15_web_send_err(c, 400, "Bad Request");
            return;
        }
        int can_ctl = ((ctx->input_mode == 1 && ctx->pc_connected) ||
                       (ctx->input_mode == 7 && ctx->spot_active));
        if (!can_ctl) {
            k15_web_send_err(c, 409, "No Active Playback Source");
            return;
        }
        if (act->ctl_n >= (int)sizeof(act->ctl_cmds)) {
            k15_web_send_err(c, 503, "Command Queue Full");
            return;
        }
        act->ctl_cmds[act->ctl_n++] = cmd[0];
        k15_web_begin_resp(c, 200, "OK", "application/json; charset=utf-8", "{\"ok\":true}", 11);
        return;
    }
    k15_web_send_err(c, 404, "Not Found");
}

static inline void k15_web_flush_tx(k15_web_client_t *c) {
    while (c->fd >= 0 && c->sending) {
        if (c->tx_hdr_off < c->tx_hdr_len) {
            ssize_t w = send(c->fd, c->tx_hdr + c->tx_hdr_off,
                             c->tx_hdr_len - c->tx_hdr_off, MSG_NOSIGNAL);
            if (w > 0) { c->tx_hdr_off += (size_t)w; continue; }
            if (w < 0 && errno == EINTR) continue;
            if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
            k15_web_close_client(c);
            return;
        }
        if (c->tx_body && c->tx_body_off < c->tx_body_len) {
            ssize_t w = send(c->fd, c->tx_body + c->tx_body_off,
                             c->tx_body_len - c->tx_body_off, MSG_NOSIGNAL);
            if (w > 0) { c->tx_body_off += (size_t)w; continue; }
            if (w < 0 && errno == EINTR) continue;
            if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
            k15_web_close_client(c);
            return;
        }
        k15_web_close_client(c);
        return;
    }
}

static inline int k15_web_fill_poll(const k15_web_srv_t *s, struct pollfd *pfds,
                                    int base, int *srv_idx, int *scan_idx, int cli_idx[K15_WEB_MAX_CLIENTS]) {
    int n = base;
    *srv_idx = -1;
    *scan_idx = -1;
    if (s->srv_fd >= 0) {
        *srv_idx = n;
        pfds[n].fd = s->srv_fd;
        pfds[n].events = POLLIN;
        n++;
    }
    if (s->scan_pipe_fd >= 0) {
        *scan_idx = n;
        pfds[n].fd = s->scan_pipe_fd;
        pfds[n].events = POLLIN;
        n++;
    }
    for (int i = 0; i < K15_WEB_MAX_CLIENTS; i++) {
        cli_idx[i] = -1;
        if (s->clients[i].fd >= 0) {
            cli_idx[i] = n;
            pfds[n].fd = s->clients[i].fd;
            pfds[n].events = s->clients[i].sending ? POLLOUT : POLLIN;
            n++;
        }
    }
    return n;
}

static inline void k15_web_service(k15_web_srv_t *s, const struct pollfd *pfds,
                                   int srv_idx, int scan_idx, const int cli_idx[K15_WEB_MAX_CLIENTS],
                                   uint64_t now, lights_cfg_t *cfg,
                                   const k15_web_ctx_t *ctx, k15_web_act_t *act) {
    memset(act, 0, sizeof(*act));
    if (s->srv_fd >= 0 && s->last_web_req_ms != 0 && (now - s->last_web_req_ms) <= 10000ULL) {
        k15_web_sample_sys(s, now);
    }

    if (scan_idx >= 0 && (pfds[scan_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
        if (k15_web_poll_scan(s, cfg)) act->cfg_changed = 1;
    }

    if (srv_idx >= 0 && (pfds[srv_idx].revents & POLLIN)) {
        for (int tries = 0; tries < 4; tries++) {
            int cfd = accept(s->srv_fd, NULL, NULL);
            if (cfd < 0) break;
            int slot = -1;
            for (int i = 0; i < K15_WEB_MAX_CLIENTS; i++) {
                if (s->clients[i].fd < 0) { slot = i; break; }
            }
            if (slot < 0) {
                close(cfd);
                continue;
            }
            int fl = fcntl(cfd, F_GETFL, 0);
            if (fl < 0 || fcntl(cfd, F_SETFL, fl | O_NONBLOCK) < 0) {
                close(cfd);
                continue;
            }
            fcntl(cfd, F_SETFD, FD_CLOEXEC);
            k15_web_client_t *c = &s->clients[slot];
            k15_web_close_client(c);
            c->fd = cfd;
            c->opened_ms = now;
        }
    }

    for (int i = 0; i < K15_WEB_MAX_CLIENTS; i++) {
        k15_web_client_t *c = &s->clients[i];
        if (c->fd < 0) continue;
        if (now - c->opened_ms > K15_WEB_TIMEOUT_MS) {
            k15_web_close_client(c);
            continue;
        }
        int pi = cli_idx[i];
        if (pi < 0) continue;
        short rev = pfds[pi].revents;
        if (rev & (POLLERR | POLLNVAL)) {
            k15_web_close_client(c);
            continue;
        }
        if (c->sending) {
            if (rev & POLLHUP) { k15_web_close_client(c); continue; }
            if (rev & POLLOUT) k15_web_flush_tx(c);
            continue;
        }
        if (rev & (POLLIN | POLLHUP)) {
            size_t cap = sizeof(c->rx) - 1;
            while (c->fd >= 0 && !c->sending && c->rx_len < cap) {
                ssize_t r = recv(c->fd, c->rx + c->rx_len, cap - c->rx_len, 0);
                if (r > 0) {
                    c->rx_len += (size_t)r;
                    c->rx[c->rx_len] = '\0';
                    k15_http_req_t req;
                    int pr = k15_http_parse(c->rx, c->rx_len, &req);
                    if (pr == 1) {
                        k15_web_dispatch(s, c, &req, now, cfg, ctx, act);
                        k15_web_flush_tx(c);
                    } else if (pr < 0) {
                        const char *st_s = (pr == -403) ? "Forbidden"
                                         : (pr == -405) ? "Method Not Allowed"
                                         : (pr == -413) ? "Payload Too Large"
                                         : (pr == -415) ? "Unsupported Media Type"
                                         : "Bad Request";
                        k15_web_send_err(c, -pr, st_s);
                        k15_web_flush_tx(c);
                    }
                } else if (r == 0) {
                    k15_web_close_client(c);
                } else if (errno == EINTR) {
                    continue;
                } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    break;
                } else {
                    k15_web_close_client(c);
                }
            }
            if (c->fd >= 0 && !c->sending && c->rx_len >= cap) {
                k15_web_send_err(c, 413, "Payload Too Large");
                k15_web_flush_tx(c);
            }
        }
    }
}

#endif // K15_WEB_H
