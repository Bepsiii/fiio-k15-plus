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
    char tx_hdr[224];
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
    // Non-blocking background Govee scan / status worker
    int scan_pipe_fd;
    pid_t scan_pid;
    size_t scan_got;
    int scan_is_full;
    lights_cfg_t scan_rx;
    int govee_pwr[MAX_GOVEE_DEVS];
    char govee_pwr_id[MAX_GOVEE_DEVS][32];
    char govee_pwr_ip[MAX_GOVEE_DEVS][24];
    int govee_pwr_n;
} k15_web_srv_t;

// Snapshot of live bridge state passed to GET /api/status
typedef struct {
    int input_mode;
    int pc_connected;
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
} k15_web_ctx_t;

// Result flags returned back to k15-spotbridge main loop when browser mutates config or sends a command
typedef struct {
    int cfg_changed;
    int want_led_refresh;
    int want_govee_refresh;
    int want_govee_cancel;
    char ctl_cmd[4]; // "p", "n", "b" or ""
} k15_web_act_t;

// Self-contained dark FiiO-styled HTML/CSS/JS configurator stored strictly in .rodata (0 heap)
static const char k15_web_index_html[] =
"<!DOCTYPE html><html lang=en><head><meta charset=utf-8>"
"<meta name=viewport content=\"width=device-width,initial-scale=1\">"
"<title>K15+ Configurator</title><style>"
":root{--bg:#191a1c;--card:#252627;--line:#35373a;--txt:#dce2e8;--sub:#969ea6;--acc:#61cfcc;--ok:#38d86c;--warn:#cfa838;--bad:#e06464}"
"*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--txt);font:15px/1.45 system-ui,-apple-system,Segoe UI,sans-serif;padding:16px}"
".wrap{max-width:680px;margin:0 auto;display:grid;gap:14px}"
".top{display:flex;justify-content:space-between;align-items:center;gap:10px;flex-wrap:wrap}"
".brand{font-size:20px;font-weight:700;letter-spacing:.3px}.brand span{color:var(--acc)}"
".pills{display:flex;gap:8px;flex-wrap:wrap;font-size:12px;color:var(--sub)}"
".pill{background:var(--card);border:1px solid var(--line);border-radius:99px;padding:3px 10px}"
".card{background:var(--card);border:1px solid var(--line);border-radius:14px;padding:16px}"
".card h2{margin:0 0 12px;font-size:13px;text-transform:uppercase;letter-spacing:.8px;color:var(--sub);display:flex;justify-content:space-between;align-items:center}"
".bar{height:4px;border-radius:4px;margin-bottom:12px;background:var(--line)}"
".np{display:flex;justify-content:space-between;align-items:center;gap:12px;flex-wrap:wrap}"
".npt{font-size:18px;font-weight:600;color:#f2f6fa}.npa{color:var(--sub);font-size:14px;margin-top:2px}"
".ctl{display:flex;gap:8px}"
"button,.seg button{background:#313336;color:var(--txt);border:1px solid var(--line);border-radius:10px;padding:8px 13px;font:inherit;cursor:pointer}"
"button:hover{border-color:#54585e}button.pri{background:var(--acc);color:#141618;border-color:var(--acc);font-weight:600}"
"button.sm{padding:5px 10px;font-size:13px;border-radius:8px}button.del{color:var(--bad)}"
".row{display:flex;justify-content:space-between;align-items:center;gap:12px;padding:9px 0;border-top:1px solid #2e3033}"
".row:first-of-type{border-top:0;padding-top:2px}.row small{display:block;color:var(--sub);font-size:12px}"
".seg{display:inline-flex;background:#1d1e20;border:1px solid var(--line);border-radius:10px;padding:3px;gap:3px}"
".seg button{background:transparent;border:0;padding:6px 12px;border-radius:7px;font-size:13px;color:var(--sub)}"
".seg button.on{background:var(--acc);color:#141618;font-weight:600}"
".sw{position:relative;width:46px;height:26px;flex:0 0 auto}"
".sw input{opacity:0;width:0;height:0}"
".sw span{position:absolute;inset:0;background:#3a3d42;border-radius:99px;cursor:pointer;transition:.15s}"
".sw span:before{content:\"\";position:absolute;width:20px;height:20px;left:3px;top:3px;background:#f4f6f8;border-radius:50%;transition:.15s}"
".sw input:checked+span{background:var(--acc)}.sw input:checked+span:before{transform:translateX(20px)}"
".rng{display:flex;align-items:center;gap:10px;min-width:210px}input[type=range]{flex:1;accent-color:var(--acc)}"
".gv{display:grid;gap:10px}.gitem{background:#1e1f21;border:1px solid var(--line);border-radius:11px;padding:11px;display:grid;gap:8px}"
".gtop{display:flex;justify-content:space-between;align-items:center;gap:8px;flex-wrap:wrap}"
".gmeta{display:flex;align-items:center;gap:8px;font-size:13px;color:var(--sub)}"
".dot{width:9px;height:9px;border-radius:50%;display:inline-block}.on{background:var(--ok)}.off{background:#767e86}.unk{background:var(--warn)}"
".gctrls{display:flex;gap:8px;flex-wrap:wrap;align-items:center}"
"input[type=text],select{background:#282a2d;color:var(--txt);border:1px solid var(--line);border-radius:8px;padding:6px 9px;font:13px inherit}"
"input[type=text]{flex:1;min-width:130px}"
".msg{text-align:center;font-size:12px;color:var(--sub);min-height:18px}"
"</style></head><body><div class=wrap>"
"<div class=top><div class=brand>K15<span>+</span> Configurator</div>"
"<div class=pills><span class=pill id=p-ver>v--</span><span class=pill id=p-in>--</span>"
"<span class=pill id=p-pc>PC --</span><span class=pill id=p-mem>-- MB free</span></div></div>"
"<div class=card><div class=bar id=cbar></div><div class=np>"
"<div><div class=npt id=np-t>Idle</div><div class=npa id=np-a>Nothing playing</div></div>"
"<div class=ctl><button onclick=\"ctl('b')\" title=Previous>&#9664;&#9664;</button>"
"<button class=pri onclick=\"ctl('p')\" id=b-play>Play / Pause</button>"
"<button onclick=\"ctl('n')\" title=Next>&#9654;&#9654;</button></div></div></div>"
"<div class=card><h2>Display &amp; USB UI</h2>"
"<div class=row><div>Auto-open USB Now Playing<small>Open automatically when Windows starts playing</small></div>"
"<label class=sw><input type=checkbox id=c-auto onchange=\"setCfg({auto_usb:this.checked?1:0})\"><span></span></label></div>"
"<div class=row><div>Start USB in Simple Lyrics view<small>Open directly to synced lyrics &amp; left scrub bar</small></div>"
"<label class=sw><input type=checkbox id=c-simp onchange=\"setCfg({simple_default:this.checked?1:0})\"><span></span></label></div>"
"<div class=row><div>Ambient blurred backdrop<small>Subtle blurred album-art tint behind USB Now Playing</small></div>"
"<label class=sw><input type=checkbox id=c-amb onchange=\"setCfg({ambient_bg:this.checked?1:0})\"><span></span></label></div>"
"<div class=row><div>Spectrum style<small>Saved preference for the 50 fps FFT view</small></div>"
"<div class=seg><button id=f0 onclick=\"setCfg({fft_curve:0})\">Bars</button>"
"<button id=f1 onclick=\"setCfg({fft_curve:1})\">Curves</button></div></div>"
"<div class=row><div>Lyrics timing offset<small>Fine-tune synced lyric cues (-2000 to +2000 ms)</small></div>"
"<div class=rng><input type=range id=c-off min=-2000 max=2000 step=50 value=0 "
"oninput=\"$('v-off').textContent=(this.value>0?'+':'')+this.value+' ms'\" "
"onchange=\"setCfg({lyrics_offset:this.value})\">"
"<span id=v-off style=\"min-width:68px;text-align:right;font-size:13px\">0 ms</span></div></div></div>"
"<div class=card><h2>Knob LED Lighting</h2>"
"<div class=row><div>Match front knob LEDs to artwork<small>Follows FiiO brightness level</small></div>"
"<label class=sw><input type=checkbox id=c-ken onchange=\"setCfg({knob_enable:this.checked?1:0})\"><span></span></label></div>"
"<div class=row><div>Knob mode</div><div class=seg>"
"<button id=k0 onclick=\"setCfg({knob_mode:0,knob_enable:1})\">Gradient</button>"
"<button id=k1 onclick=\"setCfg({knob_mode:1,knob_enable:1})\">Split</button>"
"<button id=k2 onclick=\"setCfg({knob_mode:2,knob_enable:1})\">Solid</button></div></div></div>"
"<div class=card><h2>Govee LAN Room Lights"
"<span><button class=sm onclick=\"scan('status')\" id=b-ref>Refresh</button> "
"<button class=\"sm pri\" onclick=\"scan('scan')\" id=b-scan>Scan LAN</button></span></h2>"
"<div class=row><div>Sync enabled ON lights<small>Strictly skips lights that are OFF or unreachable</small></div>"
"<label class=sw><input type=checkbox id=c-gen onchange=\"setCfg({govee_enable:this.checked?1:0})\"><span></span></label></div>"
"<div class=gv id=glist></div></div>"
"<div class=msg id=msg></div></div><script>"
"const $=id=>document.getElementById(id);let busy=false,lastGKey='',lastG=[],autoRef=false;"
"const H={'X-K15':'1','Content-Type':'application/x-www-form-urlencoded'};"
"function note(t){$('msg').textContent=t||'';}"
"async function post(u,o){const r=await fetch(u,{method:'POST',headers:H,body:new URLSearchParams(o)});"
"if(!r.ok)throw new Error('HTTP '+r.status);return r.json();}"
"async function setCfg(o){try{const d=await post('/api/config',o);render(d);note('Saved');}catch(e){note(e.message);}}"
"async function ctl(c){try{await post('/api/ctl',{cmd:c});setTimeout(poll,250);}catch(e){note(e.message);}}"
"async function scan(m){try{$('b-scan').disabled=true;note(m==='scan'?'Scanning LAN...':'Refreshing status...');"
"await post('/api/scan',{mode:m});setTimeout(poll,600);}catch(e){$('b-scan').disabled=false;note(e.message);}}"
"async function gSave(idx,fields){const item=lastG[idx];if(!item)return;"
"try{const d=await post('/api/govee',Object.assign({idx,id:item.id||''},fields));"
"lastGKey='';render(d);note('Saved light');}catch(e){note(e.message);}}"
"function gDel(idx){const item=lastG[idx];if(!item)return;"
"if(confirm('Forget '+(item.alias||item.sku)+'?'))gSave(idx,{action:'delete'});}"
"function esc(s){return String(s||'').replace(/[&<>\"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','\"':'&quot;',\"'\":'&#39;'}[c]));}"
"function render(d){if(!d||!d.cfg)return;const c=d.cfg,np=d.now_playing||{};"
"$('p-ver').textContent='v'+d.version;$('p-in').textContent=d.input_name;"
"$('p-pc').textContent=d.pc_connected?'PC Connected':'PC Offline';"
"$('p-mem').textContent=Math.round((d.mem_avail_kb||0)/1024)+' MB free';"
"const c1=(d.colors&&d.colors.c1)||'#008cff',c2=(d.colors&&d.colors.c2)||'#50c8ff';"
"$('cbar').style.background='linear-gradient(90deg,'+c1+','+c2+')';"
"const act=np.state==='playing'||np.state==='paused';"
"$('np-t').textContent=act&&np.title?np.title:'Idle';"
"$('np-a').textContent=act?[np.artist,np.album,np.source,np.format].filter(Boolean).join(' · '):'Waiting for playback on '+d.input_name;"
"$('b-play').textContent=np.state==='playing'?'Pause':'Play';"
"$('c-auto').checked=!!c.auto_usb;$('c-simp').checked=!!c.simple_default;"
"$('c-amb').checked=!!c.ambient_bg;$('c-ken').checked=!!c.knob_enable;$('c-gen').checked=!!c.govee_enable;"
"$('f0').className=c.fft_curve?'':'on';$('f1').className=c.fft_curve?'on':'';"
"for(let i=0;i<3;i++)$('k'+i).className=(c.knob_enable&&c.knob_mode===i)?'on':'';"
"if(document.activeElement!==$('c-off')){$('c-off').value=c.lyrics_offset;"
"$('v-off').textContent=(c.lyrics_offset>0?'+':'')+c.lyrics_offset+' ms';}"
"$('b-scan').disabled=!!d.scanning;$('b-scan').textContent=d.scanning?'Scanning...':'Scan LAN';"
"const g=d.govee||[];lastG=g;const gk=JSON.stringify(g);"
"if(!autoRef&&g.length&&!d.scanning&&g.every(x=>x.power_on===-1)){autoRef=true;scan('status');}"
"const ae=document.activeElement;const editing=ae&&ae.dataset&&ae.dataset.gidx!==undefined;"
"if(gk!==lastGKey&&!editing){lastGKey=gk;const el=$('glist');"
"if(!g.length){el.innerHTML='<div style=\"color:var(--sub);font-size:13px;padding:6px 0\">No Govee lights saved yet. Tap Scan LAN above.</div>';}"
"else{el.innerHTML=g.map(x=>{"
"const dc=x.power_on===1?'on':(x.power_on===0?'off':'unk');"
"const dl=x.power_on===1?'ON':(x.power_on===0?'OFF':'Unknown');"
"return '<div class=gitem><div class=gtop><div class=gmeta><span class=\"dot '+dc+'\"></span>'"
"+'<strong>'+esc(x.alias||x.sku)+'</strong><span>'+esc(x.sku)+' · '+esc(x.ip)+' · '+dl+'</span></div>'"
"+'<label class=sw><input type=checkbox '+(x.enabled?'checked':'')+' onchange=\"gSave('+x.idx+',{enabled:this.checked?1:0})\"><span></span></label></div>'"
"+'<div class=gctrls><input type=text maxlength=23 placeholder=\"Friendly alias\" value=\"'+esc(x.alias)+'\" data-gidx=\"'+x.idx+'\" id=\"ga-'+x.idx+'\">'"
"+'<button class=sm onclick=\"gSave('+x.idx+',{alias:$(\\'ga-'+x.idx+'\\').value})\">Rename</button>'"
"+'<select onchange=\"gSave('+x.idx+',{role:this.value})\">'"
"+['Auto','Primary','Accent','Blend'].map((r,ri)=>'<option value='+ri+(x.role===ri?' selected':'')+'>'+r+'</option>').join('')+'</select>'"
"+'<button class=\"sm del\" onclick=\"gDel('+x.idx+')\">Forget</button></div></div>';"
"}).join('');}}"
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

static inline unsigned long k15_read_mem_avail_kb(void) {
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) return 0;
    char line[128];
    unsigned long kb = 0;
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "MemAvailable: %lu kB", &kb) == 1) break;
    }
    fclose(f);
    return kb;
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
    if (s->scan_pipe_fd >= 0) return; // Already scanning
    int pfd[2];
    if (pipe(pfd) != 0) return;
    fcntl(pfd[0], F_SETFL, O_NONBLOCK);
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
        if (full_scan) {
            govee_scan_and_merge(&snap, 1500);
        } else {
            govee_query_status(&snap, 450);
        }
        const uint8_t *p = (const uint8_t *)&snap;
        size_t rem = sizeof(snap);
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
        s->scan_is_full = full_scan ? 1 : 0;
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
                if (s->scan_is_full) {
                    if (govee_reconcile(cfg, s->scan_rx.govee, s->scan_rx.govee_count)) {
                        lights_save_cfg(cfg);
                        saved = 1;
                    }
                }
                // Cache live power states keyed by device ID / IP
                s->govee_pwr_n = 0;
                for (int i = 0; i < s->scan_rx.govee_count && i < MAX_GOVEE_DEVS; i++) {
                    int idx = s->govee_pwr_n++;
                    s->govee_pwr[idx] = s->scan_rx.govee[i].power_on;
                    strncpy(s->govee_pwr_id[idx], s->scan_rx.govee[i].id, sizeof(s->govee_pwr_id[idx]) - 1);
                    s->govee_pwr_id[idx][sizeof(s->govee_pwr_id[idx]) - 1] = '\0';
                    strncpy(s->govee_pwr_ip[idx], s->scan_rx.govee[i].ip, sizeof(s->govee_pwr_ip[idx]) - 1);
                    s->govee_pwr_ip[idx][sizeof(s->govee_pwr_ip[idx]) - 1] = '\0';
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
        "\"mem_avail_kb\":%lu,\"pc_connected\":%s,\"scanning\":%s,"
        "\"colors\":{\"c1\":\"#%02x%02x%02x\",\"c2\":\"#%02x%02x%02x\"},"
        "\"now_playing\":{\"source\":\"%s\",\"state\":\"%s\",\"title\":\"%s\","
        "\"artist\":\"%s\",\"album\":\"%s\",\"format\":\"%s\","
        "\"rate_milli\":%u,\"lyrics\":%s},"
        "\"cfg\":{\"knob_enable\":%d,\"knob_mode\":%d,\"govee_enable\":%d,"
        "\"fft_curve\":%d,\"auto_usb\":%d,\"ambient_bg\":%d,"
        "\"simple_default\":%d,\"lyrics_offset\":%d,\"web_enable\":%d},"
        "\"govee\":[",
        K15_PLUS_VERSION, ctx->input_mode, k15_input_mode_name(ctx->input_mode),
        k15_read_mem_avail_kb(), ctx->pc_connected ? "true" : "false",
        (s->scan_pipe_fd >= 0) ? "true" : "false",
        ctx->c1[0], ctx->c1[1], ctx->c1[2], ctx->c2[0], ctx->c2[1], ctx->c2[2],
        e_src, e_st, e_title, e_art, e_alb, e_fmt,
        ctx->np_rate_milli, ctx->np_lyrics ? "true" : "false",
        cfg->knob_enable ? 1 : 0, cfg->knob_mode, cfg->govee_enable ? 1 : 0,
        cfg->fft_curve ? 1 : 0, cfg->auto_usb ? 1 : 0, cfg->ambient_bg ? 1 : 0,
        cfg->simple_default ? 1 : 0, cfg->lyrics_offset, cfg->web_enable ? 1 : 0);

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
    k15_web_appendf(b, cap, &len, "]}");
    k15_web_begin_resp(c, 200, "OK", "application/json; charset=utf-8", b, len);
}

static inline void k15_web_send_err(k15_web_client_t *c, int code, const char *status) {
    int n = snprintf(c->tx_buf, sizeof(c->tx_buf), "{\"error\":\"%s\"}", status);
    if (n < 0) n = 0;
    k15_web_begin_resp(c, code, status, "application/json; charset=utf-8", c->tx_buf, (size_t)n);
}

static inline void k15_web_dispatch(k15_web_srv_t *s, k15_web_client_t *c,
                                    const k15_http_req_t *req, lights_cfg_t *cfg,
                                    const k15_web_ctx_t *ctx, k15_web_act_t *act) {
    if (!req->is_post && (strcmp(req->path, "/") == 0 || strcmp(req->path, "/index.html") == 0)) {
        k15_web_begin_resp(c, 200, "OK", "text/html; charset=utf-8",
                           k15_web_index_html, sizeof(k15_web_index_html) - 1);
        return;
    }
    if (!req->is_post && strcmp(req->path, "/api/status") == 0) {
        k15_web_send_status_json(c, s, cfg, ctx);
        return;
    }
    if (req->is_post && strcmp(req->path, "/api/config") == 0) {
        lights_cfg_t prev = *cfg;
        char val[32];
        int iv = 0;
        if (k15_form_get(req->body, req->content_len, "knob_enable", val, sizeof(val)) &&
            k15_parse_int_range(val, 0, 1, &iv)) cfg->knob_enable = iv;
        if (k15_form_get(req->body, req->content_len, "knob_mode", val, sizeof(val)) &&
            k15_parse_int_range(val, 0, 2, &iv)) cfg->knob_mode = iv;
        if (k15_form_get(req->body, req->content_len, "govee_enable", val, sizeof(val)) &&
            k15_parse_int_range(val, 0, 1, &iv)) cfg->govee_enable = iv;
        if (k15_form_get(req->body, req->content_len, "fft_curve", val, sizeof(val)) &&
            k15_parse_int_range(val, 0, 1, &iv)) cfg->fft_curve = iv;
        if (k15_form_get(req->body, req->content_len, "auto_usb", val, sizeof(val)) &&
            k15_parse_int_range(val, 0, 1, &iv)) cfg->auto_usb = iv;
        if (k15_form_get(req->body, req->content_len, "ambient_bg", val, sizeof(val)) &&
            k15_parse_int_range(val, 0, 1, &iv)) cfg->ambient_bg = iv;
        if (k15_form_get(req->body, req->content_len, "simple_default", val, sizeof(val)) &&
            k15_parse_int_range(val, 0, 1, &iv)) cfg->simple_default = iv;
        if (k15_form_get(req->body, req->content_len, "lyrics_offset", val, sizeof(val)) &&
            k15_parse_int_range(val, -2000, 2000, &iv)) cfg->lyrics_offset = iv;

        if (memcmp(&prev, cfg, sizeof(*cfg)) != 0) {
            lights_save_cfg(cfg);
            act->cfg_changed = 1;
            if (cfg->knob_enable != prev.knob_enable || cfg->knob_mode != prev.knob_mode)
                act->want_led_refresh = 1;
            if (cfg->govee_enable != prev.govee_enable || cfg->knob_mode != prev.knob_mode) {
                if (!cfg->govee_enable) act->want_govee_cancel = 1;
                else act->want_govee_refresh = 1;
            }
        }
        k15_web_send_status_json(c, s, cfg, ctx);
        return;
    }
    if (req->is_post && strcmp(req->path, "/api/govee") == 0) {
        char val[64], req_id[40];
        int idx = -1;
        if (!k15_form_get(req->body, req->content_len, "idx", val, sizeof(val)) ||
            !k15_parse_int_range(val, 0, cfg->govee_count - 1, &idx)) {
            k15_web_send_err(c, 400, "Bad Request");
            return;
        }
        if (k15_form_get(req->body, req->content_len, "id", req_id, sizeof(req_id)) &&
            req_id[0] && cfg->govee[idx].id[0] && strcmp(req_id, cfg->govee[idx].id) != 0) {
            k15_web_send_err(c, 409, "Conflict");
            return;
        }
        if (k15_form_get(req->body, req->content_len, "action", val, sizeof(val)) &&
            strcmp(val, "delete") == 0) {
            govee_remove_idx(cfg, idx);
            lights_save_cfg(cfg);
            act->cfg_changed = 1;
            act->want_govee_cancel = 1;
            k15_web_send_status_json(c, s, cfg, ctx);
            return;
        }
        int iv = 0;
        int sync_affected = 0;
        if (k15_form_get(req->body, req->content_len, "enabled", val, sizeof(val)) &&
            k15_parse_int_range(val, 0, 1, &iv)) {
            if (cfg->govee[idx].enabled != iv) {
                cfg->govee[idx].enabled = iv;
                if (iv) cfg->govee_enable = 1;
                sync_affected = 1;
            }
        }
        if (k15_form_get(req->body, req->content_len, "role", val, sizeof(val)) &&
            k15_parse_int_range(val, 0, 3, &iv)) {
            if (cfg->govee[idx].role != iv) {
                cfg->govee[idx].role = iv;
                sync_affected = 1;
            }
        }
        if (k15_form_get(req->body, req->content_len, "alias", val, sizeof(val))) {
            k15_sanitize_alias(cfg->govee[idx].alias, sizeof(cfg->govee[idx].alias), val);
        }
        lights_save_cfg(cfg);
        act->cfg_changed = 1;
        if (sync_affected) {
            if (cfg->govee_enable) act->want_govee_refresh = 1;
            else act->want_govee_cancel = 1;
        }
        k15_web_send_status_json(c, s, cfg, ctx);
        return;
    }
    if (req->is_post && strcmp(req->path, "/api/scan") == 0) {
        char mode[16] = "scan";
        k15_form_get(req->body, req->content_len, "mode", mode, sizeof(mode));
        int full = (strcmp(mode, "status") != 0);
        k15_web_start_scan(s, cfg, full);
        k15_web_send_status_json(c, s, cfg, ctx);
        return;
    }
    if (req->is_post && strcmp(req->path, "/api/ctl") == 0) {
        char cmd[8];
        if (k15_form_get(req->body, req->content_len, "cmd", cmd, sizeof(cmd)) &&
            (strcmp(cmd, "p") == 0 || strcmp(cmd, "n") == 0 || strcmp(cmd, "b") == 0)) {
            act->ctl_cmd[0] = cmd[0];
            act->ctl_cmd[1] = '\0';
            k15_web_begin_resp(c, 200, "OK", "application/json; charset=utf-8", "{\"ok\":true}", 11);
        } else {
            k15_web_send_err(c, 400, "Bad Request");
        }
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
        // Complete response sent (Connection: close)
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
            if (fl >= 0) fcntl(cfd, F_SETFL, fl | O_NONBLOCK);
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
                        k15_web_dispatch(s, c, &req, cfg, ctx, act);
                        k15_web_flush_tx(c);
                    } else if (pr < 0) {
                        const char *st_s = (pr == -403) ? "Forbidden"
                                         : (pr == -405) ? "Method Not Allowed"
                                         : (pr == -413) ? "Payload Too Large"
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
