#include "config_paths.h"
#include "html_legacy.h"
#include "assets.h"
#include "auth.h"
#include "http.h"
#include "io.h"
#include "proc.h"
#include "routes_bt.h"
#include "routes_ir.h"
#include "sysconfig.h"
#include "wifi_mode.h"

static void page_head(FILE *f, const char *title) {
    int cloud_blocked = load_cloud_blocker();
    fprintf(f,
        "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n"
        "<!doctype html><html><head><meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<title>");
    html(f, title);
    fputs(
        "</title><style>"
        ":root{color-scheme:light;--bg:#f5f7f9;--fg:#182321;--muted:#687672;--line:#dce3e1;--panel:#fff;--soft:#f2f6f5;--soft2:#eaf6f4;--accent:#0f766e;--accent2:#32649d;--bad:#b42318;--ok:#087443;--warn:#a05a00;--wash:#fafcfb;--shadow:0 10px 28px rgba(25,41,37,.07)}"
        "*{box-sizing:border-box}html,body{width:100%;max-width:100%;overflow-x:hidden}body{margin:0;background:var(--bg);color:var(--fg);font:14px/1.48 system-ui,-apple-system,Segoe UI,sans-serif}"
        "header{position:sticky;top:0;background:rgba(255,255,255,.98);backdrop-filter:saturate(1.15) blur(12px);border-bottom:1px solid var(--line);padding:12px 20px;z-index:3}"
        ".topbar{max-width:1280px;margin:0 auto;display:flex;align-items:center;justify-content:space-between;gap:16px}.brand{display:flex;align-items:center;gap:11px}.brand-mark{width:34px;height:34px;border-radius:8px;background:var(--accent);display:grid;place-items:center;color:#fff;font-weight:750}.brand h1{letter-spacing:0}.brand small{display:block;color:var(--muted);font-size:12px}.top-status{display:flex;gap:8px;flex-wrap:wrap;justify-content:flex-end}"
        ".app-shell{max-width:1280px;margin:0 auto;padding:22px 20px;display:grid;grid-template-columns:236px minmax(0,1fr);gap:22px}.side-menu{position:sticky;top:78px;align-self:start;display:grid;gap:5px;background:var(--panel);border:1px solid var(--line);border-radius:10px;padding:9px;box-shadow:var(--shadow);min-width:0;max-width:100%}.menu-item{display:grid;grid-template-columns:34px 1fr;gap:10px;align-items:center;text-align:left;border:0;background:transparent;color:var(--fg);border-radius:8px;padding:10px 11px;box-shadow:none;min-height:54px}.menu-item>*{min-width:0}.menu-item:hover{background:var(--soft)}.menu-item span:first-child{width:28px;height:28px;border-radius:8px;display:grid;place-items:center;background:#edf3f2;color:var(--accent);font-size:0;position:relative}.menu-item span:first-child:before{content:\"\";display:block;width:13px;height:13px;border:2px solid currentColor;border-radius:4px}.menu-item[data-view-target=control] span:first-child:before{width:16px;height:16px;border-radius:50%;box-shadow:inset 0 0 0 4px #fff}.menu-item[data-view-target=ir] span:first-child:before{width:15px;height:9px;border-radius:9px}.menu-item[data-view-target=lab] span:first-child:before{width:15px;height:15px;border-radius:50%;box-shadow:inset 0 0 0 3px #fff}.menu-item[data-view-target=bluetooth] span:first-child:before{width:15px;height:15px;border-radius:50%;border-width:2px;box-shadow:0 -5px 0 -3px currentColor,0 5px 0 -3px currentColor}.menu-item[data-view-target=mqtt] span:first-child:before{width:14px;height:14px;border-radius:50%;border-width:2px}.menu-item[data-view-target=wifi] span:first-child:before{width:15px;height:10px;border:0;border-top:2px solid currentColor;border-radius:50%}.menu-item[data-view-target=backup] span:first-child:before{width:15px;height:12px;border-radius:3px}.menu-item[data-view-target=system] span:first-child:before{width:13px;height:13px;border-radius:50%}.menu-item strong{display:block;font-size:13px;line-height:1.15;overflow-wrap:anywhere}.menu-item small{display:block;color:var(--muted);font-size:11px;margin-top:2px;line-height:1.15;overflow-wrap:anywhere}.menu-item.active{background:var(--soft2);color:#0c514d}.menu-item.active span:first-child{background:#fff;box-shadow:inset 0 0 0 1px rgba(15,118,110,.14)}.content{min-width:0;max-width:100%;display:grid;gap:18px}.section{display:none;scroll-margin-top:94px;min-width:0;max-width:100%}.section.active{display:grid;gap:15px}.section-head{display:flex;align-items:end;justify-content:space-between;gap:12px;padding:2px 0 4px}.section-lead{max-width:100%;color:var(--muted);font-size:13px;margin-top:5px;overflow-wrap:break-word}"
        "h1{font-size:20px;margin:0}h2{font-size:24px;line-height:1.12;margin:0;font-weight:750}h3{font-size:15px;margin:0 0 10px}.panel h2{font-size:18px;line-height:1.2;margin:0 0 6px}.muted{color:var(--muted)}.mini{font-size:12px}.nowrap{white-space:nowrap}.subtle{font-size:12px;color:var(--muted);margin-top:2px}.help{font-size:12px;color:var(--muted);margin-top:5px}.help,.muted,.subtle,.callout{overflow-wrap:anywhere}.callout{border:1px solid #dbe7ef;border-left:4px solid var(--accent2);background:#fbfdff;border-radius:8px;padding:12px 14px;margin:0 0 12px;color:#263a52}.callout strong{display:block;margin-bottom:2px}.quick-actions{display:grid;grid-template-columns:repeat(auto-fit,minmax(190px,1fr));gap:12px;margin-top:14px}.quick-actions button{min-height:72px;text-align:left;background:#fff;color:var(--fg);border-color:var(--line);box-shadow:0 1px 2px rgba(20,40,32,.04);padding:14px}.quick-actions button strong{display:block;margin-bottom:4px}.quick-actions button:hover{border-color:#b9c8c4;background:#fbfefd}"
        ".grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(280px,1fr));gap:14px}.cards{display:grid;grid-template-columns:repeat(auto-fit,minmax(170px,1fr));gap:12px}.dashboard-cards{grid-template-columns:repeat(auto-fit,minmax(145px,1fr));gap:12px}.panel,.stat,.setup-shell{background:var(--panel);border:1px solid var(--line);border-radius:8px;padding:16px;box-shadow:0 1px 2px rgba(20,40,32,.04);min-width:0;max-width:100%}.panel>*,.stat>*,.setup-shell>*{min-width:0;max-width:100%}.stat{min-height:92px;padding:17px}.stat .value{font-size:20px;font-weight:700;margin-top:5px}.stat .label{text-transform:uppercase;letter-spacing:0;color:var(--muted);font-size:11px}"
        ".kv{display:grid;grid-template-columns:132px 1fr;gap:6px 10px}.badge,.pill{display:inline-flex;align-items:center;border:1px solid var(--line);border-radius:999px;padding:3px 9px;background:var(--wash);font-size:12px}.ok{color:var(--ok)}.bad{color:var(--bad)}.warn{color:var(--warn)}"
        "label{display:block;margin:10px 0 4px;color:var(--muted);font-size:12px}input,select,textarea{width:100%;max-width:100%;min-width:0;padding:10px 11px;border:1px solid var(--line);border-radius:6px;background:#fff;color:var(--fg);min-height:38px}input:focus,select:focus,textarea:focus{outline:2px solid rgba(15,118,110,.16);border-color:var(--accent)}textarea{min-height:88px;resize:vertical}.textarea-tall{min-height:190px;font-family:ui-monospace,SFMono-Regular,Consolas,monospace;font-size:12px}"
        "input[type=checkbox]{width:auto;min-height:0}.row{display:grid;grid-template-columns:1fr 1fr;gap:12px}.actions{display:flex;gap:8px;flex-wrap:wrap;margin-top:14px}"
        "button,a.button{border:1px solid var(--accent);background:var(--accent);color:#fff;border-radius:6px;padding:9px 12px;min-height:38px;cursor:pointer;font-weight:650;transition:border-color .12s,background .12s,box-shadow .12s,transform .08s;text-decoration:none;line-height:1.15}button:hover,a.button:hover{box-shadow:0 2px 8px rgba(15,118,110,.12)}button:active,a.button:active{transform:translateY(1px)}button:focus-visible,a.button:focus-visible,input:focus-visible,select:focus-visible,textarea:focus-visible{outline:2px solid rgba(15,118,110,.28);outline-offset:2px}a.button{display:inline-flex;align-items:center;justify-content:center}.secondary{background:#fff;color:var(--accent)}.danger{border-color:var(--bad);color:var(--bad);background:#fff}.ghost{background:var(--wash);border-color:var(--line);color:var(--fg)}"
        "pre{white-space:pre-wrap;word-break:break-word;margin:0;background:var(--soft);border-radius:6px;padding:10px;max-height:340px;overflow:auto}details{border:1px solid var(--line);border-radius:8px;background:var(--panel);padding:11px 13px}summary{cursor:pointer;font-weight:650}"
        ".msg{border-left:4px solid var(--accent2);padding:10px 12px;background:#f8fbff;border-radius:8px}.table{width:100%;border-collapse:collapse}.table th,.table td{border-top:1px solid var(--line);padding:7px;text-align:left;vertical-align:top}.device-list{display:grid;gap:14px}.command-list{display:grid;gap:8px}.command{display:grid;grid-template-columns:1fr auto;gap:10px;align-items:center;border-top:1px solid var(--line);padding-top:10px}.command .command-editor{grid-column:1/-1;background:var(--wash)}.command-editor{margin-top:10px}.command-preview{max-height:110px;background:#fff;border:1px solid var(--line);margin-top:6px}.bt-saved{grid-column:1/-1}.bt-device-card{border-top:1px solid var(--line);padding-top:14px;margin-top:14px}.bt-device-card h4{margin:0 0 4px;font-size:15px}.save-script-box{border-top:1px solid var(--line);padding-top:10px;margin-top:4px}.export-list{display:flex;gap:8px;flex-wrap:wrap}.hidden{display:none!important}.preview{display:grid;gap:6px;max-height:260px;overflow:auto;border:1px solid var(--line);border-radius:6px;padding:8px;background:var(--soft)}.preview label{display:grid;grid-template-columns:auto 1fr;gap:8px;align-items:start;margin:0;color:var(--fg)}.match{width:100%;text-align:left;background:#fff;color:var(--fg);border-color:var(--line);padding:8px;white-space:normal;overflow-wrap:anywhere;word-break:break-word}.match strong{color:var(--accent2)}"
        ".ir-stored-layout{display:grid;grid-template-columns:minmax(230px,.34fr) minmax(0,1fr);gap:14px;align-items:start;margin-bottom:15px}.ir-stored-layout>*,.ir-control-layout>*,.ir-device-workspace>*{min-width:0;max-width:100%}.ir-device-picks{display:grid;gap:8px}.ir-device-pick{display:grid;grid-template-columns:1fr auto;gap:8px;align-items:center;text-align:left;background:#fff;color:var(--fg);border-color:var(--line);padding:11px}.ir-device-pick:hover,.ir-device-pick.active{background:var(--soft2);border-color:#b9d8d3}.ir-device-pick strong{display:block}.ir-device-workspace{display:none;gap:14px;min-width:0;max-width:100%}.ir-device-workspace.active{display:grid}.ir-work-head{display:flex;align-items:start;justify-content:space-between;gap:12px}.ir-control-layout{display:grid;grid-template-columns:minmax(250px,360px) minmax(0,1fr);gap:16px;align-items:start}.ir-remote-card{display:grid;justify-items:center;gap:10px;width:100%;min-width:0;max-width:100%}.ir-remote-card>.help{justify-self:stretch;width:100%;max-width:100%;white-space:normal}.ir-remote-shell{width:100%;display:grid;place-items:center;background:linear-gradient(180deg,#f7faf9,#edf3f1);border:1px solid var(--line);border-radius:8px;padding:10px}.ir-remote-skin{position:relative;width:min(100%,315px);aspect-ratio:591/1280}.ir-remote-skin img{display:block;width:100%;height:100%;object-fit:contain;border-radius:12px;box-shadow:0 14px 34px rgba(10,18,16,.18)}.remote-hotspot{position:absolute;min-height:0;padding:0;border-radius:999px;border:1px solid rgba(15,118,110,.55);background:rgba(15,118,110,.12);color:transparent;box-shadow:0 0 0 1px rgba(255,255,255,.18) inset;touch-action:manipulation;margin:0}.remote-hotspot button{width:100%;height:100%;min-height:0;padding:0;border:0;background:transparent;color:transparent;box-shadow:none;border-radius:inherit}.remote-hotspot button:hover{box-shadow:none}.remote-hotspot:hover,.remote-hotspot.sending{background:rgba(15,118,110,.28);border-color:#00a899;box-shadow:0 0 0 2px rgba(255,255,255,.5),0 8px 18px rgba(0,0,0,.2)}.remote-hotspot:focus-within{outline:2px solid #fff;outline-offset:2px}.remote-hotspot.disabled{background:transparent;border-color:transparent;box-shadow:none;cursor:default;pointer-events:none}.ir-quick-grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(128px,1fr));gap:8px}.ir-remote-card .ir-quick-grid{width:100%}.ir-quick-grid .ir-send-form button{width:100%;background:#fff;color:var(--accent);border-color:var(--line);text-align:left;min-height:42px}.ir-quick-grid .ir-send-form button:hover,.ir-quick-grid .ir-send-form button.sending{background:var(--soft2);border-color:var(--accent)}.ir-unmapped{width:100%;border-top:1px solid var(--line);padding-top:10px}.ir-command-tools{display:grid;gap:10px}.ir-command-row{display:grid;grid-template-columns:minmax(0,1fr) auto;gap:10px;align-items:center;border-top:1px solid var(--line);padding-top:10px}.ir-command-row form{margin:0}.ir-status{min-height:20px}.sr-only{position:absolute;width:1px;height:1px;padding:0;margin:-1px;overflow:hidden;clip:rect(0,0,0,0);white-space:nowrap;border:0}"
        ".setup-shell{padding:0;overflow:hidden}.wizard-top{display:flex;align-items:center;justify-content:space-between;gap:12px;padding:16px 18px;border-bottom:1px solid var(--line);background:#fff}.wizard-top h3{margin:0}.wizard-grid{display:grid;grid-template-columns:210px 1fr;min-height:420px}.stepper{border-right:1px solid var(--line);background:#f8fbfa;padding:12px;display:grid;align-content:start;gap:6px}.step{display:grid;grid-template-columns:28px 1fr;gap:9px;align-items:center;width:100%;text-align:left;background:transparent;color:var(--fg);border-color:transparent;padding:10px}.step span{width:26px;height:26px;border-radius:999px;display:grid;place-items:center;background:#fff;border:1px solid var(--line);color:var(--accent);font-weight:750}.step.active{background:#fff;border-color:var(--line);box-shadow:0 1px 2px rgba(20,40,32,.04)}.wizard-body{padding:18px;min-width:0;max-width:100%}.wizard-panel{display:none;min-width:0;max-width:100%}.wizard-panel.active{display:block}.wizard-status{min-height:20px;margin-top:10px;color:var(--muted)}.device-sync{display:grid;grid-template-columns:1fr auto;gap:10px;align-items:end}.guide-steps{display:grid;gap:8px;margin:10px 0 12px}.guide-step{display:grid;grid-template-columns:28px 1fr;gap:10px;align-items:start;border:1px solid var(--line);background:var(--wash);border-radius:8px;padding:9px 10px}.guide-step>*{min-width:0}.guide-step b{width:22px;height:22px;border-radius:999px;background:var(--soft2);color:var(--accent);display:grid;place-items:center;font-size:12px}.lab-layout,.bt-layout{display:grid;grid-template-columns:minmax(0,1.05fr) minmax(320px,.95fr);gap:14px;min-width:0}.lab-layout>*,.bt-layout>*{min-width:0}.bt-script-layout{display:grid;grid-template-columns:1fr;gap:12px;min-width:0}.bt-script-tools{display:grid;gap:8px;align-content:start;min-width:0}.lab-toolbar{display:grid;grid-template-columns:repeat(auto-fit,minmax(150px,1fr));gap:10px}.lab-quick{display:grid;grid-template-columns:repeat(auto-fit,minmax(160px,1fr));gap:8px;margin:10px 0 12px}.lab-quick button{text-align:left;min-height:50px;background:#fff;color:var(--accent);border-color:var(--accent)}.lab-quick button:hover{background:#f8fbfa;border-color:#0b625c}.lab-quick button .queue-meta{color:var(--muted);font-weight:600}.lab-presets,.queue-tools{display:flex;gap:7px;flex-wrap:wrap;margin-top:10px}.lab-presets button,.queue-tools button{padding:6px 9px;font-size:12px}.lab-advanced{margin-top:12px}.inline-check{display:inline-flex;align-items:center;gap:8px;margin-top:10px}.lab-summary{display:flex;justify-content:space-between;gap:10px;align-items:center;border:1px solid var(--line);border-radius:8px;background:var(--wash);padding:9px 10px;margin:8px 0;color:var(--muted);font-size:12px}.queue-list{display:grid;gap:7px;max-height:390px;overflow:auto;border:1px solid var(--line);border-radius:8px;background:var(--soft);padding:8px}.queue-row{display:grid;grid-template-columns:auto 1fr auto;gap:9px;align-items:start;background:#fff;border:1px solid var(--line);border-radius:7px;padding:8px}.queue-row strong{display:block}.queue-meta{color:var(--muted);font-size:11px;overflow-wrap:anywhere}.meter{height:8px;border-radius:999px;background:#e7eeec;overflow:hidden}.meter span{display:block;height:100%;width:0;background:var(--accent)}button:disabled{opacity:.55;cursor:not-allowed;transform:none}.kb-panel{width:100%;max-width:100%;min-width:0;margin-top:10px;overflow-x:auto;overflow-y:hidden;padding-bottom:6px;-webkit-overflow-scrolling:touch}.kb-row{display:flex;gap:3px;margin-bottom:3px;justify-content:flex-start;min-width:max-content}.kb-key{min-width:36px;height:38px;padding:0 6px;border:1px solid var(--line);border-radius:5px;background:#fff;cursor:pointer;font-size:12px;font-family:inherit;display:inline-flex;align-items:center;justify-content:center;flex-shrink:0;transition:background .06s,color .06s;color:var(--fg)}.kb-key:hover{background:var(--soft);border-color:var(--accent)}.kb-key.kb-on{background:var(--accent);color:#fff;border-color:var(--accent)}.kb-15{min-width:54px}.kb-2{min-width:72px}.kb-225{min-width:82px}.kb-25{min-width:90px}.kb-275{min-width:100px}.kb-sp{flex:1;min-width:180px;max-width:360px}.kb-fwd{margin-bottom:8px}"
        "@media(max-width:980px){.ir-stored-layout,.ir-control-layout{grid-template-columns:minmax(0,1fr)}.ir-remote-skin{width:min(100%,250px)}}"
        "@media(max-width:860px){header{padding:12px 14px}.topbar{max-width:none;width:100%}.app-shell{width:100%;max-width:100%;grid-template-columns:minmax(0,1fr);padding:14px;gap:16px}.side-menu{position:sticky;top:62px;z-index:2;display:flex;max-width:100%;overflow-x:auto;gap:6px;border-radius:10px;box-shadow:0 4px 16px rgba(25,41,37,.06);scrollbar-width:thin}.menu-item{min-width:168px}.row,.wizard-grid,.device-sync,.lab-layout,.bt-layout,.bt-script-layout{grid-template-columns:minmax(0,1fr)}.kv{grid-template-columns:1fr}.command,.ir-command-row{grid-template-columns:1fr}.stepper{border-right:0;border-bottom:1px solid var(--line);grid-template-columns:repeat(2,1fr)}}"
        "@media(max-width:520px){body{font-size:13px}header{position:static;padding:10px}.topbar{align-items:flex-start;flex-direction:column;gap:8px}.brand-mark{width:30px;height:30px}.brand h1{font-size:16px}.top-status{justify-content:flex-start}.app-shell{padding:10px;gap:14px}.side-menu{position:static;display:grid;grid-template-columns:minmax(0,1fr);gap:7px;padding:7px}.menu-item{min-width:0;min-height:46px;padding:8px;grid-template-columns:28px 1fr}.menu-item span:first-child{width:24px;height:24px}.menu-item strong{font-size:12px}.menu-item small{font-size:10px}.section-head,.ir-work-head{align-items:flex-start;flex-direction:column}.panel,.stat,.wizard-body{padding:14px}.grid,.cards,.quick-actions,.lab-toolbar,.lab-quick{grid-template-columns:minmax(0,1fr)}.guide-step{grid-template-columns:24px 1fr;padding:8px}.actions button,.actions a.button{width:100%}.ir-quick-grid{grid-template-columns:minmax(0,1fr) minmax(0,1fr)}.ir-remote-shell{padding:8px}.ir-remote-skin{width:min(100%,230px)}.kb-panel{margin-left:-2px;margin-right:-2px}.kb-key{min-width:32px;height:36px;font-size:11px}.kb-15{min-width:48px}.kb-2{min-width:64px}.kb-225{min-width:74px}.kb-sp{min-width:150px}}"
        "@media(max-width:420px){.side-menu{grid-template-columns:minmax(0,1fr)}.menu-item{min-height:46px}}"
        "</style><link rel='stylesheet' href='/assets/activity-ui.css'></head><body>",
        f);
    fprintf(f,
        "<header><div class='topbar'><div class='brand'><div class='brand-mark'>H</div><div><h1>Harmony Hub Control</h1><small>Local smart home console</small></div></div><div class='top-status'><span class='pill'>Local control</span><span class='pill %s'>Logitech cloud %s</span></div></div></header><main class='app-shell'><aside class='side-menu' aria-label='Main menu'><button type='button' class='menu-item active' data-view-target='overview'><span>D</span><div><strong>Dashboard</strong><small>Status</small></div></button><button type='button' class='menu-item' data-view-target='activities'><span>A</span><div><strong>Activities</strong><small>Scenes and routing</small></div></button><button type='button' class='menu-item' data-view-target='control'><span>R</span><div><strong>Control</strong><small>Send buttons</small></div></button><button type='button' class='menu-item' data-view-target='ir'><span>IR</span><div><strong>IR Setup</strong><small>Add remotes</small></div></button><button type='button' class='menu-item' data-view-target='lab'><span>L</span><div><strong>Bulk IR Test</strong><small>Queue IR codes</small></div></button><button type='button' class='menu-item' data-view-target='bluetooth'><span>BT</span><div><strong>Bluetooth</strong><small>Keyboard</small></div></button><button type='button' class='menu-item' data-view-target='mqtt'><span>M</span><div><strong>MQTT</strong><small>Home Assistant</small></div></button><button type='button' class='menu-item' data-view-target='wifi'><span>W</span><div><strong>Wi-Fi</strong><small>Network</small></div></button><button type='button' class='menu-item' data-view-target='backup'><span>B</span><div><strong>Backup</strong><small>Import/export</small></div></button><button type='button' class='menu-item' data-view-target='system'><span>S</span><div><strong>System</strong><small>Logs/update</small></div></button></aside><div class='content'>",
        cloud_blocked ? "ok" : "warn",
        cloud_blocked ? "blocked" : "allowed");
}

static void page_end(FILE *f) {
    fputs("<script>const REMOTE_SKIN_SRC='data:image/jpeg;base64,", f);
    write_remote_skin_jpg_b64(f);
    fputs("';", f);
    fputs(
        "const $=id=>document.getElementById(id);"
        "if('scrollRestoration' in history)history.scrollRestoration='manual';"
        "document.querySelectorAll('[data-remote-skin]').forEach(img=>{img.src=REMOTE_SKIN_SRC;});"
        "function showView(name){let panel='';if(name&&name.startsWith('ir-')){panel=name.slice(3);name='ir';}if(!name)name='overview';let found=false;document.querySelectorAll('[data-view]').forEach(s=>{const on=s.dataset.view===name;s.classList.toggle('active',on);if(on)found=true;});if(!found&&name!=='overview'){showView('overview');return;}document.querySelectorAll('[data-view-target]').forEach(b=>b.classList.toggle('active',b.dataset.viewTarget===name));if(location.hash!=='#'+name)history.replaceState(null,'','#'+name);if(name==='ir'&&panel)setTimeout(()=>showWizardPanel(panel),0);window.scrollTo(0,0);setTimeout(()=>window.scrollTo(0,0),0);}"
        "document.querySelectorAll('[data-view-target]').forEach(b=>b.addEventListener('click',()=>showView(b.dataset.viewTarget)));"
        "showView((location.hash||'#overview').slice(1));"
        "const importFile=$('importFile');if(importFile){importFile.addEventListener('change',()=>{const file=importFile.files&&importFile.files[0];if(!file)return;const reader=new FileReader();reader.onload=()=>{const box=document.querySelector('textarea[name=payload]');if(box)box.value=reader.result||''};reader.readAsText(file);});}"
        "const cap=$('captureNow');if(cap){cap.addEventListener('click',async()=>{const s=$('captureStatus'),raw=$('captureRaw');try{s.textContent='capturing...';const r=await fetch('/api/capture',{method:'POST'});const j=await r.json();raw.value=j.mode?(j.raw||''):'';s.textContent=j.mode?'capture received':'no capture payload';}catch(e){s.textContent='capture failed';}});}"
        "let wizardInventory=null;"
        "function plainText(html){return String(html||'').replace(/<script[\\s\\S]*?<\\/script>/gi,'').replace(/<style[\\s\\S]*?<\\/style>/gi,'').replace(/<[^>]+>/g,' ').replace(/\\s+/g,' ').trim();}"
        "function escHtml(s){return String(s||'').replace(/[&<>\"']/g,c=>c==='&'?'&amp;':c==='<'?'&lt;':c==='>'?'&gt;':c==='\"'?'&quot;':'&#39;');}"
        "function wizStatus(id,t){const el=$(id);if(el)el.textContent=t||'';}"
        "function showWizardPanel(name){document.querySelectorAll('.wizard-panel').forEach(p=>p.classList.toggle('active',p.dataset.panel===name));document.querySelectorAll('.step').forEach(b=>b.classList.toggle('active',b.dataset.stepTarget===name));if(name==='library')syncProfileToSearch(false);}"
        "document.querySelectorAll('[data-step-target]').forEach(b=>b.addEventListener('click',()=>showWizardPanel(b.dataset.stepTarget)));"
        "function framePost(path,data){return new Promise((resolve,reject)=>{const frame=document.createElement('iframe'),form=document.createElement('form'),name='wizFrame'+Date.now();let done=false,submitted=false;frame.name=name;frame.style.display='none';form.method='post';form.action=path;form.target=name;form.style.display='none';Object.keys(data||{}).forEach(k=>{const i=document.createElement('input');i.type='hidden';i.name=k;i.value=data[k]||'';form.append(i);});function finish(ok,text){if(done)return;done=true;clearTimeout(timer);setTimeout(()=>{frame.remove();form.remove();},200);resolve({ok:ok,text:text||''});}const timer=setTimeout(()=>finish(false,'timeout'),30000);frame.onload=()=>{let text='',href='';try{href=frame.contentWindow.location.href||'';if(!submitted||href==='about:blank')return;const d=frame.contentDocument;text=(d.body&&(d.body.innerText||d.body.textContent))||d.documentElement.textContent||'';}catch(e){text='';}finish(true,text);};document.body.append(frame,form);submitted=true;form.submit();});}"
        "async function postForm(path,data){return await framePost(path,data);}"
        "function keyProtocol(k){return /MemorexO1/i.test(k||'')?'679':'2';}"
        "function extractKeycode(t){const m=String(t||'').match(/G:[^\\r\\n\"'<>]+?:\\d+/);return m?m[0].replace(/,$/,'').trim():'';}"
        "function extractNecHex(t){t=String(t||'').trim();let m=t.match(/^0x([0-9a-f]{1,8})$/i)||t.match(/^([0-9a-f]{1,8})$/i);if(m)return m[1].toUpperCase();m=t.match(/0x([0-9a-f]{8})(?![0-9a-f])/i);if(m)return m[1].toUpperCase();if(/nec|samsung|toshiba|memorex|protocol|keycode/i.test(t)){m=t.match(/(^|[^0-9a-f])([0-9a-f]{8})(?![0-9a-f])/i);if(m)return m[2].toUpperCase();}return '';}"
        "function captureLooksEmpty(t){t=String(t||'').trim();if(!t||/no payload|returned no|timeout/i.test(t))return true;if(/\"cmd\"\\s*:\\s*\"ir\\.cap\"/i.test(t)&&!/^F[0-9A-F]+(?:[PS][0-9A-F]+)+$/i.test(t)&&t.indexOf('G:')<0)return true;try{const j=JSON.parse(t);if(j&&typeof j==='object'&&'data' in j){const d=j.data;return d==null||(typeof d==='object'&&Object.keys(d).length===0);}}catch(e){}return false;}"
        "function applyCaptureAnalysis(j,text){text=String(text||j?.raw||'').trim();if(captureLooksEmpty(text))return false;const mode=$('wizardMode'),proto=$('wizardProtocol'),raw=$('wizardRaw'),key=$('wizardKeycode'),nec=$('wizardNec');if(raw)raw.value=text;let bestMode=j?.mode||'',bestKey=j?.keycode||'',bestNec=j?.nec||'',note=j?.analysis||'';if(!bestKey)bestKey=extractKeycode(text);if(!bestNec)bestNec=extractNecHex(text);if(bestKey){if(key)key.value=bestKey;if(proto)proto.value=String(j?.protocolId||keyProtocol(bestKey));if(mode)mode.value='keycode';wizStatus('wizardLearnStatus',note||'decoded a compact Harmony code');return true;}if(bestNec){if(nec)nec.value=bestNec;if(key)key.value='';if(proto)proto.value=String(j?.protocolId||keyProtocol(text));if(mode)mode.value='nec';wizStatus('wizardLearnStatus',note||'decoded an NEC-style code');return true;}if(mode)mode.value='raw';wizStatus('wizardLearnStatus',note||'captured timing data; storing as raw replay');return true;}"
        "async function loadWizardInventory(){try{const r=await fetch('/api/inventory');wizardInventory=await r.json();}catch(e){wizardInventory=null;}populateVerifyCommands();}"
        "function selectedDeviceId(id){const el=$(id);return el?el.value:'';}"
        "function currentCommandsFor(id){const dev=(wizardInventory&&wizardInventory.devices||[]).find(d=>d.id===id);return dev&&dev.commands?dev.commands:[];}"
        "async function loadDeviceCommands(id){if(!id)return[];try{const j=await(await fetch('/api/device-commands?deviceId='+encodeURIComponent(id))).json();if(j.ok&&Array.isArray(j.commands))return j.commands;}catch(e){}return currentCommandsFor(id);}"
        "function populateVerifyCommands(){const dev=selectedDeviceId('verifyDevice')||selectedDeviceId('wizardDevice'),sel=$('verifyCommand');if(!sel)return;sel.replaceChildren();currentCommandsFor(dev).forEach(c=>{const o=document.createElement('option');o.value=c.name;o.textContent=c.name;sel.append(o);});const typed=($('wizardCommandName')?.value||'').trim();if(typed&&!Array.from(sel.options).some(o=>o.value===typed)){const o=document.createElement('option');o.value=typed;o.textContent=typed;sel.prepend(o);sel.value=typed;}}"
        "function syncWizardDevice(from,to){const a=$(from),b=$(to);if(a&&b)b.value=a.value;populateVerifyCommands();}"
        "function profileData(){return{name:($('newDeviceName')?.value||'').trim(),type:($('newDeviceType')?.value||'').trim(),manufacturer:($('newDeviceManufacturer')?.value||'').trim(),model:($('newDeviceModel')?.value||'').trim()};}"
        "function profileQuery(){const d=profileData();return(d.manufacturer&&d.model)?d.manufacturer+' '+d.model:(d.name||d.model||d.manufacturer);}"
        "function syncProfileToSearch(force){const q=profileQuery(),s=$('irdbSearch'),pre=$('irdbPrefix');if(s&&q&&(force||!s.value.trim()))s.value=q;if(pre&&!pre.value.trim())pre.value='';}"
        "function findProfileDeviceId(d){const list=(wizardInventory&&wizardInventory.devices)||[],same=x=>String(x||'').trim().toLowerCase();let dev=list.find(x=>same(x.name)===same(d.name)&&same(x.manufacturer)===same(d.manufacturer)&&same(x.model)===same(d.model));if(!dev)dev=list.find(x=>same(x.manufacturer)===same(d.manufacturer)&&same(x.model)===same(d.model));return dev&&dev.id?dev.id:'';}"
        "function selectDeviceEverywhere(id,name){if(!id)return;['wizardDevice','verifyDevice','irdbDevice','labDevice'].forEach(selId=>{const s=$(selId);if(!s)return;if(!Array.from(s.options).some(o=>o.value===id)){const o=document.createElement('option');o.value=id;o.textContent=(name||'Device')+' ('+id+')';s.append(o);}s.value=id;});populateVerifyCommands();}"
        "function openIrSetup(panel,id){if(id)selectDeviceEverywhere(id);showView('ir-'+(panel||'device'));setTimeout(()=>{if(id)selectDeviceEverywhere(id);document.querySelector('.setup-shell')?.scrollIntoView({behavior:'smooth',block:'start'});},0);}"
        "document.querySelectorAll('[data-next-step]').forEach(b=>b.addEventListener('click',()=>{const p=b.closest('[data-ir-device]');openIrSetup(b.dataset.nextStep,p&&p.dataset.irDevice);}));"
        "const wizDevice=$('wizardDevice');if(wizDevice)wizDevice.addEventListener('change',()=>{syncWizardDevice('wizardDevice','verifyDevice');const imp=$('irdbDevice');if(imp)imp.value=wizDevice.value;});"
        "const verDevice=$('verifyDevice');if(verDevice)verDevice.addEventListener('change',populateVerifyCommands);"
        "const wizName=$('wizardCommandName');if(wizName)wizName.addEventListener('input',populateVerifyCommands);"
        "const wizNec=$('wizardNec');if(wizNec)wizNec.addEventListener('input',()=>{if(wizNec.value.trim()&&$('wizardMode'))$('wizardMode').value='nec';});"
        "const wizKey=$('wizardKeycode');if(wizKey)wizKey.addEventListener('input',()=>{if(wizKey.value.trim()&&$('wizardMode'))$('wizardMode').value='keycode';});"
        "const wizRaw=$('wizardRaw');if(wizRaw)wizRaw.addEventListener('input',()=>{const m=$('wizardMode');if(wizRaw.value.trim()&&m&&m.value!=='auto')m.value='raw';});"
        "const wizCap=$('wizardCapture');if(wizCap){wizCap.addEventListener('click',async()=>{try{wizStatus('wizardLearnStatus','listening...');const r=await postForm('/api/capture',{});let txt=(r.text||'').trim(),j={};try{j=JSON.parse(txt);}catch(e){j={raw:txt};}if(!applyCaptureAnalysis(j,j.raw||txt))wizStatus('wizardLearnStatus','no signal received');}catch(e){wizStatus('wizardLearnStatus','capture failed');}});}"
        "function learnFormData(){return{deviceId:selectedDeviceId('wizardDevice'),name:($('wizardCommandName')?.value||'').trim(),mode:$('wizardMode')?.value||'raw',protocol:$('wizardProtocol')?.value||'2',nec:$('wizardNec')?.value||'',keycode:$('wizardKeycode')?.value||'',raw:$('wizardRaw')?.value||''};}"
        "function learnHasSignal(d){return!!((d.keycode||'').trim()||(d.nec||'').trim()||(d.raw||'').trim());}"
        "const wizLearnTest=$('wizardLearnTest');if(wizLearnTest){wizLearnTest.addEventListener('click',async()=>{const data=learnFormData();if(!data.deviceId){wizStatus('wizardLearnStatus','choose a device before testing');return;}if(!learnHasSignal(data)){wizStatus('wizardLearnStatus','learn or enter a signal before testing');return;}try{wizStatus('wizardLearnStatus','testing learned signal...');const j=await postJson('/api/ir-test-learned',data);const tail=String(j.reply||'').trim();wizStatus('wizardLearnStatus','test sent'+(tail?': '+tail.slice(0,180):''));await loadWizardInventory();}catch(e){wizStatus('wizardLearnStatus','test failed: '+(e.message||e));}});}"
        "const wizForm=$('wizardLearnForm');if(wizForm){wizForm.addEventListener('submit',async e=>{e.preventDefault();const data=learnFormData();try{wizStatus('wizardLearnStatus','saving...');const res=await postForm('/ir/command',data);const msg=plainText(res.text);wizStatus('wizardLearnStatus',msg.includes('Saved command')?'command saved. You can learn another signal or open Verify.':(msg||'save request complete'));await loadWizardInventory();const vd=$('verifyDevice');if(vd)vd.value=data.deviceId;populateVerifyCommands();}catch(err){wizStatus('wizardLearnStatus','save failed');}});}"
        "const wizTest=$('wizardTest');if(wizTest){wizTest.addEventListener('click',async()=>{const data={deviceId:selectedDeviceId('verifyDevice')||selectedDeviceId('wizardDevice'),command:$('verifyCommand')?.value||($('wizardCommandName')?.value||'')};if(!data.deviceId||!data.command){wizStatus('wizardVerifyStatus','choose a command');return;}try{wizStatus('wizardVerifyStatus','sending...');const res=await postForm('/ir/send',data);const msg=plainText(res.text);wizStatus('wizardVerifyStatus',msg||'test sent');}catch(e){wizStatus('wizardVerifyStatus','test failed');}});}"
        "loadWizardInventory();"
        "function irStatus(deviceId,msg){document.querySelectorAll('[data-ir-status]').forEach(el=>{if(el.dataset.irStatus===deviceId)el.textContent=msg;});}"
        "function showIrStoredDevice(id){if(!id)return;document.querySelectorAll('[data-ir-device-pick]').forEach(b=>b.classList.toggle('active',b.dataset.irDevicePick===id));document.querySelectorAll('[data-ir-device]').forEach(p=>p.classList.toggle('active',p.dataset.irDevice===id));selectDeviceEverywhere(id);irStatus(id,'Ready.');}"
        "document.querySelectorAll('[data-ir-device-pick]').forEach(b=>b.addEventListener('click',()=>showIrStoredDevice(b.dataset.irDevicePick)));"
        "function irFormData(form){const data={};new FormData(form).forEach((v,k)=>data[k]=v);return data;}"
        "document.querySelectorAll('.ir-send-form').forEach(form=>form.addEventListener('submit',async e=>{e.preventDefault();const data=irFormData(form),btn=form.querySelector('button')||form;if(!data.deviceId||!data.command)return;try{btn.classList.add('sending');form.classList.add('sending');irStatus(data.deviceId,'Sending '+data.command+'...');const j=await postJson('/api/ir-send',data);irStatus(data.deviceId,'Sent '+data.command+(j.reply?': '+String(j.reply).slice(0,140):''));}catch(err){irStatus(data.deviceId,'Send failed: '+(err.message||err));}finally{setTimeout(()=>{btn.classList.remove('sending');form.classList.remove('sending');},220);}}));"
        "document.querySelectorAll('.ir-command-filter').forEach(input=>input.addEventListener('input',()=>{const id=input.dataset.commandFilter,q=normText(input.value||'');document.querySelectorAll('[data-command-list=\"'+id+'\"]').forEach(list=>Array.from(list.children).forEach(row=>{const t=normText(row.textContent||row.dataset.commandName||'');row.classList.toggle('hidden',!!q&&!t.includes(q));}));}));"
        "const IRDB_BASE='https://cdn.jsdelivr.net/gh/probonopd/irdb@master/codes/';"
        "const FLIPPER_BASE='https://cdn.jsdelivr.net/gh/Lucaslhm/Flipper-IRDB@main/';"
        "const FLIPPER_INDEX='https://api.github.com/repos/Lucaslhm/Flipper-IRDB/git/trees/main?recursive=1';"
        "const LIRC_BASE='https://raw.githubusercontent.com/probonopd/lirc-remotes/master/';const LIRC_INDEX='https://api.github.com/repos/probonopd/lirc-remotes/git/trees/master?recursive=1';"
        "const SMARTIR_BASE='https://raw.githubusercontent.com/smartHomeHub/SmartIR/master/';const SMARTIR_INDEX='https://api.github.com/repos/smartHomeHub/SmartIR/git/trees/master?recursive=1';let irdbIndex=[],irdbCache={irdb:null,flipper:null,lirc:null,smartir:null};"
        "function rev8(v){v=((v&240)>>4)|((v&15)<<4);v=((v&204)>>2)|((v&51)<<2);v=((v&170)>>1)|((v&85)<<1);return v&255;}"
        "function keyFromParts(proto,d,s,f){if(!/^(NEC|NEC1|NEC1-f16|NEC2|NECext)$/i.test(proto))return '';d=Number(d);const ss=String(s===undefined?'':s).trim();s=(ss===''||ss==='-1')?(d^255):Number(s);f=Number(f);if([d,s,f].some(x=>!Number.isFinite(x)||x<0||x>255))return '';const val=((rev8(d)<<24)|(rev8(s)<<16)|(rev8(f)<<8)|rev8((~f)&255))>>>0,hex='0x'+val.toString(16).toUpperCase().padStart(8,'0');return 'G:Toshiba 32 Bit:('+hex+')('+(/^NEC2$/i.test(proto)?hex:'Repeat')+')():3';}"
        "function csvCells(line){const out=[];let cur='',q=false;for(let i=0;i<line.length;i++){const ch=line[i];if(ch==='\"'){if(q&&line[i+1]==='\"'){cur+='\"';i++;}else q=!q;}else if(ch===','&&!q){out.push(cur);cur='';}else cur+=ch;}out.push(cur);return out.map(x=>x.trim());}"
        "function csvEntries(t){return t.replace(/\\r/g,'').split('\\n').map(x=>x.trim()).filter(Boolean).map(line=>{const p=csvCells(line),proto=p[1]||'',key=p[0]==='functionname'?'':keyFromParts(proto,p[2]||'',p[3]||'',p[4]||''),raw=p[0]==='functionname'?'':csvProtocolRaw(proto,p[2]||'',p[3]||'',p[4]||'',p[0]||'');return{name:p[0]||'',meta:proto+' '+(p[2]||'')+','+(p[3]||'')+','+(p[4]||''),protocol:proto,keycode:key,raw:raw};}).filter(r=>r.name&&r.name!=='functionname');}"
        "function hexBytes(v){return String(v||'').trim().split(/\\s+/).filter(Boolean).map(x=>parseInt(x,16)||0);}"
        "function hexValue(v){if(typeof v==='number'&&Number.isFinite(v))return v>>>0;return hexBytes(v).slice(0,4).reduce((a,b,i)=>a|((b&255)<<(8*i)),0)>>>0;}"
        "function harmonyRawFromTimings(freq,vals){freq=Math.max(10000,Math.min(60000,Math.round(Number(freq)||38000)));vals=(vals||[]).map(v=>Math.max(1,Math.min(0xfffff,Math.round(Math.abs(Number(v)||0))))).filter(Boolean);if(vals.length===3)vals.push(100000);if(vals.length<4)return'';let raw='F'+freq.toString(16).toUpperCase();vals.forEach((v,i)=>{raw+=(i%2?'S':'P')+v.toString(16).toUpperCase();});return raw.length<=4096?raw:'';}"
        "function pulse(seq,level,dur){dur=Math.round(dur);if(dur<=0)return;const last=seq[seq.length-1];if(last&&last.level===level)last.dur+=dur;else seq.push({level:level,dur:dur});}"
        "function seqRaw(freq,seq){if(!seq.length)return'';if(seq[0].level===0)seq.unshift({level:1,dur:1});return harmonyRawFromTimings(freq,seq.map(x=>x.dur));}"
        "function manchester(seq,bits,half,doubleIndex){bits.forEach((bit,i)=>{const h=i===doubleIndex?half*2:half;if(bit){pulse(seq,1,h);pulse(seq,0,h);}else{pulse(seq,0,h);pulse(seq,1,h);}});}"
        "function msbBits(v,n){const a=[];for(let i=n-1;i>=0;i--)a.push((v>>i)&1);return a;}"
        "function lsbBits(v,n){const a=[];for(let i=0;i<n;i++)a.push((v>>i)&1);return a;}"
        "function pop8(v){v&=255;let n=0;while(v){n+=v&1;v>>=1;}return n;}"
        "function rc5Raw(cur){const addr=hexValue(cur.address)&31,cmd=hexValue(cur.command)&127,tog=hexValue(cur.toggle)&1,seq=[];const bits=[1,cmd<64?1:0,tog].concat(msbBits(addr,5),msbBits(cmd&63,6));manchester(seq,bits,889,-1);return seqRaw(36000,seq);}"
        "function rc6Raw(cur){const addr=hexValue(cur.address)&255,cmd=hexValue(cur.command)&255,tog=hexValue(cur.toggle)&1,seq=[];pulse(seq,1,2666);pulse(seq,0,889);const bits=[1,0,0,0,tog].concat(msbBits(addr,8),msbBits(cmd,8));manchester(seq,bits,444,4);return seqRaw(36000,seq);}"
        "function mceRaw(d,s,f){d=Number(d);const ss=String(s===undefined?'':s).trim();s=(ss===''||ss==='-1')?15:Number(s);f=Number(f);if(!Number.isFinite(d)||!Number.isFinite(s)||!Number.isFinite(f)||d<0||d>127||s<0||s>255||f<0||f>255)return'';const seq=[],bits=[1,1,1,0,0].concat(msbBits(128,8),msbBits(s,8),[0],msbBits(d,7),msbBits(f,8));pulse(seq,1,2664);pulse(seq,0,888);manchester(seq,bits,444,4);pulse(seq,0,100000);return seqRaw(36000,seq);}"
        "function recs80Raw(d,s,f,name=''){d=Number(d);f=Number(f);const t=/\\bT1\\b/i.test(String(name||''))?1:0;if(!Number.isFinite(d)||!Number.isFinite(f)||d<0||d>7||f<0||f>63)return'';const seq=[];pulse(seq,1,158);pulse(seq,0,7432);[t].concat(msbBits(d,3),msbBits(f,6)).forEach(b=>{pulse(seq,1,158);pulse(seq,0,b?7432:4902);});pulse(seq,1,158);pulse(seq,0,45000);return seqRaw(38000,seq);}"
        "function akaiRaw(d,f){d=Number(d);f=Number(f);if(!Number.isFinite(d)||!Number.isFinite(f)||d<0||d>7||f<0||f>127)return'';const seq=[];lsbBits(d,3).concat(lsbBits(f,7),[1]).forEach(b=>{pulse(seq,1,289);pulse(seq,0,Math.round((b?6.3:2.6)*289));});pulse(seq,0,25300);return seqRaw(38000,seq);}"
        "function denonRaw(d,f){d=Number(d);f=Number(f);if(!Number.isFinite(d)||!Number.isFinite(f)||d<0||d>31||f<0||f>255)return'';const seq=[],u=264;function bit(b){pulse(seq,1,u);pulse(seq,0,b?u*7:u*3);}function half(func,suffix){lsbBits(d,5).concat(lsbBits(func,8),lsbBits(suffix,2)).forEach(bit);pulse(seq,1,u);pulse(seq,0,u*165);}half(f,0);half((~f)&255,3);return seqRaw(38000,seq);}"
        "function denonKRaw(d,s,f){d=Number(d);const ss=String(s===undefined?'':s).trim();s=(ss===''||ss==='-1')?0:Number(s);f=Number(f);if(!Number.isFinite(d)||!Number.isFinite(s)||!Number.isFinite(f)||d<0||d>15||s<0||s>15||f<0||f>4095)return'';const seq=[],u=432,c=((d<<4)^s^((f<<4)&255)^((f>>4)&255))&255;function bit(b){pulse(seq,1,u);pulse(seq,0,b?u*3:u);}pulse(seq,1,u*8);pulse(seq,0,u*4);lsbBits(84,8).concat(lsbBits(50,8),lsbBits(0,4),lsbBits(d,4),lsbBits(s,4),lsbBits(f,12),lsbBits(c,8)).forEach(bit);pulse(seq,1,u);pulse(seq,0,u*173);return seqRaw(37000,seq);}"
        "function mitsubishiRaw(d,f){d=Number(d);f=Number(f);if(!Number.isFinite(d)||!Number.isFinite(f)||d<0||d>255||f<0||f>255)return'';const seq=[],u=300;lsbBits(d,8).concat(lsbBits(f,8)).forEach(b=>{pulse(seq,1,u);pulse(seq,0,b?u*7:u*3);});pulse(seq,1,u);pulse(seq,0,u*80);return seqRaw(32600,seq);}"
        "function vellemanRaw(d,f){d=Number(d);f=Number(f);if(!Number.isFinite(d)||!Number.isFinite(f)||d<0||d>7||f<0||f>63)return'';const seq=[];[1,0].concat(msbBits(d,3),msbBits(f,6),[1]).forEach(b=>{pulse(seq,1,700);pulse(seq,0,b?7590:5060);});pulse(seq,0,55000);return seqRaw(38000,seq);}"
        "function fujitsuRaw(d,s,f){d=Number(d);const ss=String(s===undefined?'':s).trim();s=(ss===''||ss==='-1')?0:Number(s);f=Number(f);if(!Number.isFinite(d)||!Number.isFinite(s)||!Number.isFinite(f)||d<0||d>255||s<0||s>255||f<0||f>255)return'';const seq=[],u=432;function bit(b){pulse(seq,1,u);pulse(seq,0,b?u*3:u);}pulse(seq,1,u*8);pulse(seq,0,u*4);lsbBits(20,8).concat(lsbBits(99,8),lsbBits(0,4),lsbBits(0,4),lsbBits(d,8),lsbBits(s,8),lsbBits(f,8)).forEach(bit);pulse(seq,1,u);pulse(seq,0,u*110);return seqRaw(37000,seq);}"
        "function sharpRaw(d,f){d=Number(d);f=Number(f);if(!Number.isFinite(d)||!Number.isFinite(f)||d<0||d>31||f<0||f>255)return'';const seq=[],u=264;function bit(b){pulse(seq,1,u);pulse(seq,0,b?u*7:u*3);}function half(func,suffix){lsbBits(d,5).concat(lsbBits(func,8),lsbBits(suffix,2)).forEach(bit);pulse(seq,1,u);pulse(seq,0,u*165);}half(f,1);half((~f)&255,2);return seqRaw(38000,seq);}"
        "function directvRaw(d,f){d=Number(d);f=Number(f);if(!Number.isFinite(d)||!Number.isFinite(f)||d<0||d>15||f<0||f>255)return'';const c=(7*((f>>6)&3)+5*((f>>4)&3)+3*((f>>2)&3)+(f&3))&15,seq=[],u=600,bits=msbBits(d,4).concat(msbBits(f,8),msbBits(c,4));pulse(seq,1,u*10);pulse(seq,0,u*2);for(let i=0;i<bits.length;i+=2){const v=(bits[i]<<1)|bits[i+1];pulse(seq,1,(v&2)?u*2:u);pulse(seq,0,(v&1)?u*2:u);}pulse(seq,1,u);pulse(seq,0,u*50);return seqRaw(38000,seq);}"
        "function gxbRaw(d,s,f){d=Number(d);f=Number(f);const ss=String(s===undefined?'':s).trim();const p=(ss&&ss!=='-1')?(Number(ss)&1):0;if(!Number.isFinite(d)||!Number.isFinite(f)||d<0||d>15||f<0||f>255)return'';const seq=[],u=520;pulse(seq,1,u);pulse(seq,0,u);msbBits(d,4).concat(msbBits(f,8),[p]).forEach(b=>{pulse(seq,1,b?u*3:u);pulse(seq,0,b?u:u*3);});pulse(seq,1,u);pulse(seq,0,60000);return seqRaw(38300,seq);}"
        "function giCableRaw(d,f){d=Number(d);f=Number(f);if(!Number.isFinite(d)||!Number.isFinite(f)||d<0||d>15||f<0||f>255)return'';const seq=[],u=490,c=(-(d+(f&15)+((f>>4)&15)))&15;function bit(b){pulse(seq,1,u);pulse(seq,0,b?u*9:u*4.5);}pulse(seq,1,u*18);pulse(seq,0,u*9);lsbBits(f,8).concat(lsbBits(d,4),lsbBits(c,4)).forEach(bit);pulse(seq,1,u);pulse(seq,0,u*84);pulse(seq,1,u*18);pulse(seq,0,u*4.5);pulse(seq,1,u);pulse(seq,0,u*178);return seqRaw(38700,seq);}"
        "function protonRaw(d,f){d=Number(d);f=Number(f);if(!Number.isFinite(d)||!Number.isFinite(f)||d<0||d>255||f<0||f>255)return'';const seq=[],u=500;function bit(b){pulse(seq,1,u);pulse(seq,0,b?u*3:u);}pulse(seq,1,u*16);pulse(seq,0,u*8);lsbBits(d,8).forEach(bit);pulse(seq,1,u);pulse(seq,0,u*8);lsbBits(f,8).forEach(bit);pulse(seq,1,u);pulse(seq,0,63000);return seqRaw(38000,seq);}"
        "function f12Raw(d,s,f){d=Number(d);const ss=String(s===undefined?'':s).trim();s=(ss===''||ss==='-1')?0:Number(s);f=Number(f);if(!Number.isFinite(d)||!Number.isFinite(s)||!Number.isFinite(f)||d<0||d>7||s<0||s>1||f<0||f>255)return'';const seq=[],u=422,bits=lsbBits(d,3).concat([s&1],lsbBits(f,8));function bit(b){pulse(seq,1,b?u*3:u);pulse(seq,0,b?u:u*3);}function part(){bits.forEach(bit);pulse(seq,0,u*34);bits.forEach(bit);}part();if(s&1){pulse(seq,0,u*88);part();}return seqRaw(37900,seq);}"
        "function nokiaRaw(d,s,f){d=Number(d);const ss=String(s===undefined?'':s).trim();s=(ss===''||ss==='-1')?0:Number(s);f=Number(f);if(![d,s,f].every(x=>Number.isFinite(x)&&x>=0&&x<=255))return'';const seq=[],bits=msbBits(d,8).concat(msbBits(s,8),msbBits(f,8));pulse(seq,1,412);pulse(seq,0,276);for(let i=0;i<bits.length;i+=2){const v=(bits[i]<<1)|bits[i+1];pulse(seq,1,164);pulse(seq,0,[276,445,614,783][v]);}pulse(seq,1,164);pulse(seq,0,100000);return seqRaw(36000,seq);}"
        "function nokia12Raw(d,f){d=Number(d);f=Number(f);if(!Number.isFinite(d)||!Number.isFinite(f)||d<0||d>15||f<0||f>255)return'';const seq=[],bits=msbBits(d,4).concat(msbBits(f,8));pulse(seq,1,412);pulse(seq,0,276);for(let i=0;i<bits.length;i+=2){const v=(bits[i]<<1)|bits[i+1];pulse(seq,1,164);pulse(seq,0,[276,445,614,783][v]);}pulse(seq,1,164);pulse(seq,0,60000);return seqRaw(36000,seq);}"
        "function nrc17Raw(d,f){d=Number(d);f=Number(f);if(!Number.isFinite(d)||!Number.isFinite(f)||d<0||d>255||f<0||f>255)return'';const seq=[],u=500;function frame(cmd,addr,gap){pulse(seq,1,u);pulse(seq,0,u*5);manchester(seq,[1].concat(lsbBits(cmd,8),lsbBits(addr,8)),u,-1);pulse(seq,0,gap);}frame(254,255,u*28);frame(f,d,u*220);frame(254,255,u*200);return seqRaw(38000,seq);}"
        "function streamZapRaw(d,f){d=Number(d);f=Number(f);if(!Number.isFinite(d)||!Number.isFinite(f)||d<0||d>63||f<0||f>127)return'';const seq=[],bits=[1,((~f)>>6)&1,0].concat(msbBits(d,6),msbBits(f&63,6));manchester(seq,bits,889,-1);pulse(seq,0,114000);return seqRaw(36000,seq);}"
        "function logitechRaw(d,f){d=Number(d);f=Number(f);if(!Number.isFinite(d)||!Number.isFinite(f)||d<0||d>15||f<0||f>255)return'';const seq=[],u=127;function bit(b){pulse(seq,1,u*3);pulse(seq,0,b?u*8:u*4);}pulse(seq,1,u*31);pulse(seq,0,u*36);lsbBits(d,4).concat(lsbBits((~d)&15,4),lsbBits(f,8),lsbBits((~f)&255,8)).forEach(bit);pulse(seq,1,u*3);pulse(seq,0,50000);return seqRaw(38000,seq);}"
        "function sircRaw(cur,proto){const cmd=hexValue(cur.command)&127,addr=hexValue(cur.address),bits=/20/.test(proto)?20:(/15/.test(proto)?15:12),addrBits=bits-7,seq=[];pulse(seq,1,2400);pulse(seq,0,600);lsbBits(cmd,7).concat(lsbBits(addr,addrBits)).forEach(b=>{pulse(seq,1,b?1200:600);pulse(seq,0,600);});return seqRaw(40000,seq);}"
        "function jvcRaw(d,f){d=Number(d);f=Number(f);if(![d,f].every(x=>Number.isFinite(x)&&x>=0&&x<=255))return'';const seq=[];pulse(seq,1,8400);pulse(seq,0,4200);lsbBits(d,8).concat(lsbBits(f,8)).forEach(b=>{pulse(seq,1,525);pulse(seq,0,b?1575:525);});pulse(seq,1,525);pulse(seq,0,23625);return seqRaw(38000,seq);}"
        "function jvc48Raw(d,s,f){d=Number(d);const ss=String(s===undefined?'':s).trim();s=(ss===''||ss==='-1')?0:Number(s);f=Number(f);if(![d,s,f].every(x=>Number.isFinite(x)&&x>=0&&x<=255))return'';const seq=[],u=432;function bit(b){pulse(seq,1,u);pulse(seq,0,b?u*3:u);}pulse(seq,1,u*8);pulse(seq,0,u*4);lsbBits(3,8).concat(lsbBits(1,8),lsbBits(d,8),lsbBits(s,8),lsbBits(f,8),lsbBits((d^s^f)&255,8)).forEach(bit);pulse(seq,1,u);pulse(seq,0,u*173);return seqRaw(37000,seq);}"
        "function konkaRaw(d,f){d=Number(d);f=Number(f);if(!Number.isFinite(d)||!Number.isFinite(f)||d<0||d>255||f<0||f>255)return'';const seq=[],u=500;function bit(b){pulse(seq,1,u);pulse(seq,0,b?u*5:u*3);}pulse(seq,1,u*6);pulse(seq,0,u*6);msbBits(d,8).concat(msbBits(f,8)).forEach(bit);pulse(seq,1,u);pulse(seq,0,u*8);pulse(seq,1,u);pulse(seq,0,u*46);return seqRaw(38000,seq);}"
        "function tivoRaw(proto,d,s,f){f=Number(f);const m=String(proto||'').match(/unit\\s*=\\s*(\\d+)/i),u=m?Number(m[1]):0;if(!Number.isFinite(f)||!Number.isFinite(u)||f<0||f>255||u<0||u>15)return'';const seq=[],unit=564;function bit(b){pulse(seq,1,unit);pulse(seq,0,b?unit*3:unit);}pulse(seq,1,unit*16);pulse(seq,0,unit*8);lsbBits(133,8).concat(lsbBits(48,8),lsbBits(f,8),lsbBits(u,4),lsbBits(((~f)>>4)&15,4)).forEach(bit);pulse(seq,1,unit);pulse(seq,0,unit*78);pulse(seq,1,unit*16);pulse(seq,0,unit*4);pulse(seq,1,unit);pulse(seq,0,unit*173);return seqRaw(38400,seq);}"
        "function xmpRaw(proto,d,s,f){d=Number(d);const ss=String(s===undefined?'':s).trim();s=(ss===''||ss==='-1')?0:Number(s);f=Number(f);if(![d,s,f].every(x=>Number.isFinite(x))||d<0||d>255||s<0||s>255||f<0||f>65535)return'';const p=String(proto||''),oem=68,full=/XMP-1/i.test(p)?((f&255)<<8):(/XMP-2/i.test(p)?(f&255):(f&65535)),seq=[],u=136,sh=(s>>4)&15,sl=s&15,oh=(oem>>4)&15,ol=oem&15,dh=(d>>4)&15,dl=d&15,fn=[(full>>12)&15,(full>>8)&15,(full>>4)&15,full&15],c1=(-(sh+sl+15+oh+ol+dh+dl))&15;function nib(n){pulse(seq,1,210);pulse(seq,0,760+(n&15)*u);}function frame(t){const c2=(-(sh+t+sl+fn[0]+fn[1]+fn[2]+fn[3]))&15;[sh,c1,sl,15,oh,ol,dh,dl].forEach(nib);pulse(seq,1,210);pulse(seq,0,13800);[sh,c2,t,sl].concat(fn).forEach(nib);pulse(seq,1,210);pulse(seq,0,80400);}frame(0);frame(8);return seqRaw(38000,seq);}"
        "function sharpDvdRaw(d,s,f){d=Number(d);const ss=String(s===undefined?'':s).trim();s=(ss===''||ss==='-1')?0:Number(s);f=Number(f);if(!Number.isFinite(d)||!Number.isFinite(s)||!Number.isFinite(f)||d<0||d>15||s<0||s>255||f<0||f>255)return'';const e=1,c=(d^(s&15)^((s>>4)&15)^(f&15)^((f>>4)&15)^e)&15,seq=[],u=400;function bit(b){pulse(seq,1,u);pulse(seq,0,b?u*3:u);}pulse(seq,1,u*8);pulse(seq,0,u*4);lsbBits(170,8).concat(lsbBits(90,8),lsbBits(15,4),lsbBits(d,4),lsbBits(s,8),lsbBits(f,8),lsbBits(e,4),lsbBits(c,4)).forEach(bit);pulse(seq,1,u);pulse(seq,0,u*48);return seqRaw(38000,seq);}"
        "function rcaRaw(proto,d,f){d=Number(d);f=Number(f);if(!Number.isFinite(d)||!Number.isFinite(f)||d<0||d>15||f<0||f>255)return'';const old=/old/i.test(proto||''),freq=/38/.test(proto||'')?38700:58000,seq=[],u=460;if(old)pulse(seq,1,u*32);pulse(seq,1,u*8);pulse(seq,0,u*8);msbBits(d,4).concat(msbBits(f,8),msbBits((~d)&15,4),msbBits((~f)&255,8)).forEach(b=>{pulse(seq,1,u);pulse(seq,0,b?u*4:u*2);});pulse(seq,1,u*(old?2:1));pulse(seq,0,u*16);return seqRaw(freq,seq);}"
        "function panasonicRaw(d,s,f){d=Number(d);const ss=String(s===undefined?'':s).trim();s=(ss===''||ss==='-1')?0:Number(s);f=Number(f);if(![d,s,f].every(x=>Number.isFinite(x)&&x>=0&&x<=255))return'';const seq=[],bytes=[2,32,d&255,s&255,f&255,(d^s^f)&255];pulse(seq,1,3456);pulse(seq,0,1728);bytes.flatMap(b=>lsbBits(b,8)).forEach(b=>{pulse(seq,1,432);pulse(seq,0,b?1296:432);});pulse(seq,1,432);pulse(seq,0,74400);return seqRaw(37000,seq);}"
        "function panasonic2Raw(d,s,f,x=0){d=Number(d);const ss=String(s===undefined?'':s).trim();s=(ss===''||ss==='-1')?0:Number(s);f=Number(f);x=Number(x);if(![d,s,f,x].every(v=>Number.isFinite(v)&&v>=0&&v<=255))return'';const seq=[],bytes=[2,32,d&255,s&255,x&255,f&255,(d^s^x^f)&255];pulse(seq,1,3456);pulse(seq,0,1728);bytes.flatMap(b=>lsbBits(b,8)).forEach(b=>{pulse(seq,1,432);pulse(seq,0,b?1296:432);});pulse(seq,1,432);pulse(seq,0,74400);return seqRaw(37000,seq);}"
        "function aiwaRaw(d,s,f){d=Number(d);const ss=String(s===undefined?'':s).trim();s=(ss===''||ss==='-1')?0:Number(s);f=Number(f);if(!Number.isFinite(d)||!Number.isFinite(s)||!Number.isFinite(f)||d<0||d>255||s<0||s>31||f<0||f>255)return'';const seq=[];pulse(seq,1,8800);pulse(seq,0,4400);lsbBits(d,8).concat(lsbBits(s,5),lsbBits((~d)&255,8),lsbBits((~s)&31,5),lsbBits(f,8),lsbBits((~f)&255,8)).forEach(b=>{pulse(seq,1,550);pulse(seq,0,b?1650:550);});pulse(seq,1,550);pulse(seq,0,23100);pulse(seq,1,8800);pulse(seq,0,4400);pulse(seq,1,550);pulse(seq,0,90750);return seqRaw(38000,seq);}"
        "function panasonicOldRaw(d,s,f){d=Number(d);f=Number(f);if(!Number.isFinite(d)||!Number.isFinite(f)||d<0||d>31||f<0||f>63)return'';const seq=[];pulse(seq,1,3332);pulse(seq,0,3332);lsbBits(d,5).concat(lsbBits(f,6),lsbBits((~d)&31,5),lsbBits((~f)&63,6)).forEach(b=>{pulse(seq,1,833);pulse(seq,0,b?2499:833);});pulse(seq,1,833);pulse(seq,0,100000);return seqRaw(57600,seq);}"
        "function nec48Raw(d,s,f,e=0){d=Number(d);const ss=String(s===undefined?'':s).trim();s=(ss===''||ss==='-1')?(d^255):Number(s);f=Number(f);e=Number(e);if(![d,s,f,e].every(x=>Number.isFinite(x)&&x>=0&&x<=255))return'';const seq=[];pulse(seq,1,9024);pulse(seq,0,4512);lsbBits(d,8).concat(lsbBits(s,8),lsbBits(f,8),lsbBits((~f)&255,8),lsbBits(e,8),lsbBits((~e)&255,8)).forEach(b=>{pulse(seq,1,564);pulse(seq,0,b?1692:564);});pulse(seq,1,564);pulse(seq,0,108000);pulse(seq,1,9024);pulse(seq,0,2256);pulse(seq,1,564);pulse(seq,0,108000);return seqRaw(38000,seq);}"
        "function blaupunktRaw(d,s,f){d=Number(d);f=Number(f);if(!Number.isFinite(d)||!Number.isFinite(f)||d<0||d>7||f<0||f>63)return'';const seq=[];pulse(seq,1,528);pulse(seq,0,2640);manchester(seq,Array(10).fill(1),528,-1);pulse(seq,0,20592);pulse(seq,1,528);pulse(seq,0,2640);manchester(seq,[1].concat(lsbBits(f,6),lsbBits(d,3)),528,-1);pulse(seq,0,121440);return seqRaw(30300,seq);}"
        "function dishRaw(d,s,f){d=Number(d);const ss=String(s===undefined?'':s).trim();s=(ss===''||ss==='-1')?0:Number(s);f=Number(f);if(!Number.isFinite(d)||!Number.isFinite(s)||!Number.isFinite(f)||d<0||d>31||s<0||s>31||f<0||f>63)return'';const bits=msbBits(f,6).concat(msbBits(s,5),msbBits(d,5)),seq=[];pulse(seq,1,400);pulse(seq,0,6100);for(let r=0;r<4;r++){bits.forEach(b=>{pulse(seq,1,400);pulse(seq,0,b?1700:2800);});pulse(seq,1,400);pulse(seq,0,6100);}return seqRaw(57600,seq);}"
        "function barcoRaw(d,s,f){d=Number(d);const ss=String(s===undefined?'':s).trim();s=(ss===''||ss==='-1')?0:Number(s);f=Number(f);if(!Number.isFinite(d)||!Number.isFinite(s)||!Number.isFinite(f)||d<0||d>127||s<0||s>63||f<0||f>127)return'';const seq=[],u=250;function bit(b){if(b){pulse(seq,1,u);pulse(seq,0,u);}else{pulse(seq,0,u);pulse(seq,1,u);}}pulse(seq,1,u);pulse(seq,0,u);msbBits(d,7).concat(msbBits(s,6),[0,0],msbBits(f,7)).forEach(bit);pulse(seq,0,89000);return seqRaw(55500,seq);}"
        "function thomsonRaw(proto,d,f){d=Number(d);f=Number(f);const seven=/7$/i.test(proto);if(!Number.isFinite(d)||!Number.isFinite(f)||d<0||d>(seven?15:31)||f<0||f>(seven?127:63))return'';const seq=[],u=500;function bit(b){pulse(seq,1,u);pulse(seq,0,b?u*9:u*4);}const bits=seven?lsbBits(d,4).concat([0],lsbBits(f,7)):lsbBits(d,4).concat([0],lsbBits(d>>4,1),lsbBits(f,6));bits.concat([1]).forEach(bit);pulse(seq,0,80000);return seqRaw(33000,seq);}"
        "function emersonLikeRaw(proto,d,f){d=Number(d);f=Number(f);if(!Number.isFinite(d)||!Number.isFinite(f)||d<0||d>63||f<0||f>63)return'';const sc=/^ScAtl-6$/i.test(proto),u=sc?846:872,seq=[];function bit(b){pulse(seq,1,u);pulse(seq,0,b?u*3:u);}pulse(seq,1,u*4);pulse(seq,0,u*4);lsbBits(d,6).concat(lsbBits(f,6),lsbBits((~d)&63,6),lsbBits((~f)&63,6)).forEach(bit);pulse(seq,1,u);pulse(seq,0,u*(sc?40:39));return seqRaw(sc?57600:36700,seq);}"
        "function appleRaw(d,s,f){d=Number(d);const ss=String(s===undefined?'':s).trim();s=(ss===''||ss==='-1')?135:Number(s);f=Number(f);if(!Number.isFinite(d)||!Number.isFinite(s)||!Number.isFinite(f)||d<0||d>255||s<0||s>255||f<0||f>127)return'';const i=0,c=((pop8(f&127)+pop8(i))%2)===0?1:0,seq=[],u=564;function bit(b){pulse(seq,1,u);pulse(seq,0,b?u*3:u);}pulse(seq,1,u*16);pulse(seq,0,u*8);lsbBits(d,8).concat(lsbBits(s,8),[c],lsbBits(f,7),lsbBits(i,8)).forEach(bit);pulse(seq,1,u);pulse(seq,0,u*78);pulse(seq,1,u*16);pulse(seq,0,u*4);pulse(seq,1,u);pulse(seq,0,u*173);return seqRaw(38400,seq);}"
        "function nokia32Raw(d,s,f){d=Number(d);const ss=String(s===undefined?'':s).trim();s=(ss===''||ss==='-1')?0:Number(s);f=Number(f);if(![d,s,f].every(x=>Number.isFinite(x)&&x>=0&&x<=255))return'';const seq=[],bits=msbBits(d,8).concat(msbBits(s,8),msbBits(0,8),msbBits(f,8));pulse(seq,1,412);pulse(seq,0,276);for(let i=0;i<bits.length;i+=2){const v=(bits[i]<<1)|bits[i+1];pulse(seq,1,164);pulse(seq,0,[276,445,614,783][v]);}pulse(seq,1,164);pulse(seq,0,100000);return seqRaw(36000,seq);}"
        "function paceMssRaw(d,f){d=Number(d);f=Number(f);if(!Number.isFinite(d)||!Number.isFinite(f)||d<0||d>1||f<0||f>255)return'';const seq=[],u=630;function bit(b){pulse(seq,1,u);pulse(seq,0,b?u*11:u*7);}pulse(seq,1,u);pulse(seq,0,u*5);pulse(seq,1,u);pulse(seq,0,u*5);[0,d&1].concat(msbBits(f,8)).forEach(bit);pulse(seq,1,u);pulse(seq,0,120000);return seqRaw(38000,seq);}"
        "function sejinRaw(proto,d,s,f){d=Number(d);const ss=String(s===undefined?'':s).trim();s=(ss===''||ss==='-1')?0:Number(s);f=Number(f);if(!Number.isFinite(d)||!Number.isFinite(s)||!Number.isFinite(f)||d<0||d>255||s<0||s>255||f<0||f>255)return'';const freq=/-38$/i.test(proto)?38800:56300,u=310,dx=d||1,fx=s,fy=f,e=0,c=((dx&15)+((dx>>4)&15)+(fx&15)+((fx>>4)&15)+(fy&15)+((fy>>4)&15)+e)&15,seq=[],bits=msbBits(3,2).concat(msbBits(dx,8),msbBits(fx,8),msbBits(fy,8),msbBits(e,4),msbBits(c,4));function slot(b){pulse(seq,b?1:0,u);}function pair(v){msbBits([8,4,2,1][v&3],4).forEach(slot);}pulse(seq,1,u*3);for(let i=0;i<bits.length;i+=2)pair((bits[i]<<1)|bits[i+1]);pulse(seq,0,76000);return seqRaw(freq,seq);}"
        "function zenithRaw(d,s,f){d=Number(d);const ss=String(s===undefined?'':s).trim();s=(ss===''||ss==='-1')?0:Number(s);f=Number(f);if(!Number.isFinite(d)||!Number.isFinite(s)||!Number.isFinite(f)||d<1||d>12||s<0||s>1||f<0||f>=Math.pow(2,d))return'';const seq=[],u=520;function zbit(b){if(b){pulse(seq,1,u);pulse(seq,0,u);pulse(seq,1,u);pulse(seq,0,u*8);}else{pulse(seq,1,u);pulse(seq,0,u*10);}}zbit(s&1);for(let i=d-1;i>=0;i--){const b=(Math.floor(f/Math.pow(2,i))&1);if(b){zbit(1);zbit(0);}else{zbit(0);zbit(1);}}pulse(seq,0,90000);return seqRaw(40000,seq);}"
        "function csvProtocolRaw(proto,d,s,f,name=''){proto=String(proto||'');const D=Number(d),F=Number(f),S=String(s===undefined?'':s).trim();if(!Number.isFinite(D)||!Number.isFinite(F)||D<0||F<0)return'';if(/^RC5X?/i.test(proto))return rc5Raw({address:D.toString(16),command:F.toString(16),toggle:'0'});if(/^RC6/i.test(proto))return rc6Raw({address:D.toString(16),command:F.toString(16),toggle:'0'});if(/^MCE$/i.test(proto))return mceRaw(D,S,F);if(/^RECS80$/i.test(proto))return recs80Raw(D,S,F,name);if(/^Akai$/i.test(proto))return akaiRaw(D,F);if(/^Denon-K$/i.test(proto))return denonKRaw(D,S,F);if(/^Denon(?:\\{[12]\\})?$/i.test(proto))return denonRaw(D,F);if(/^Mitsubishi$/i.test(proto))return mitsubishiRaw(D,F);if(/^Velleman$/i.test(proto))return vellemanRaw(D,F);if(/^Fujitsu$/i.test(proto))return fujitsuRaw(D,S,F);if(/^SharpDVD$/i.test(proto))return sharpDvdRaw(D,S,F);if(/^Sharp(?:\\{[12]\\})?$/i.test(proto))return sharpRaw(D,F);if(/^DirecTV$/i.test(proto))return directvRaw(D,F);if(/^GXB$/i.test(proto))return gxbRaw(D,S,F);if(/^G\\.I\\.Cable(?:\\{[12]\\})?$/i.test(proto))return giCableRaw(D,F);if(/^Proton$/i.test(proto))return protonRaw(D,F);if(/^F12$/i.test(proto))return f12Raw(D,S,F);if(/^NRC17$/i.test(proto))return nrc17Raw(D,F);if(/^Nokia32$/i.test(proto))return nokia32Raw(D,S,F);if(/^Nokia$/i.test(proto))return nokiaRaw(D,S,F);if(/^Nokia12$/i.test(proto))return nokia12Raw(D,F);if(/^StreamZap$/i.test(proto))return streamZapRaw(D,F);if(/^Logitech$/i.test(proto))return logitechRaw(D,F);if(/^JVC-48$/i.test(proto))return jvc48Raw(D,S,F);if(/^JVC(?:\\{[12]\\})?$/i.test(proto))return jvcRaw(D,F);if(/^Konka$/i.test(proto))return konkaRaw(D,F);if(/^Tivo\\s+unit\\s*=\\s*\\d+$/i.test(proto))return tivoRaw(proto,D,S,F);if(/^XMP(?:-[12])?$/i.test(proto))return xmpRaw(proto,D,S,F);if(/^Apple$/i.test(proto))return appleRaw(D,S,F);if(/^(?:Emerson|ScAtl-6)$/i.test(proto))return emersonLikeRaw(proto,D,F);if(/^PaceMSS$/i.test(proto))return paceMssRaw(D,F);if(/^Sejin-1-(?:38|56)$/i.test(proto))return sejinRaw(proto,D,S,F);if(/^Zenith$/i.test(proto))return zenithRaw(D,S,F);if(/^Barco$/i.test(proto))return barcoRaw(D,S,F);if(/^Thomson7?$/i.test(proto))return thomsonRaw(proto,D,F);if(/^Panasonic2$/i.test(proto))return panasonic2Raw(D,S,F);if(/^Panasonic$/i.test(proto))return panasonicRaw(D,S,F);if(/^Aiwa$/i.test(proto))return aiwaRaw(D,S,F);if(/^Panasonic_Old$/i.test(proto))return panasonicOldRaw(D,S,F);if(/^Dish_Network$/i.test(proto))return dishRaw(D,S,F);if(/^48-NEC1$/i.test(proto))return nec48Raw(D,S,F,0);if(/^Blaupunkt$/i.test(proto))return blaupunktRaw(D,S,F);if(/^RCA(?:-38)?(?:\\(Old\\))?$/i.test(proto))return rcaRaw(proto,D,F);if(/^Sony(12|15|20)?/i.test(proto)){const bits=(proto.match(/Sony(\\d+)/i)||[])[1]||'12';let addr=D;if(bits==='20'&&S&&S!=='-1'){const sub=Number(S);if(Number.isFinite(sub)&&sub>=0)addr=(D&31)|((sub&255)<<5);}return sircRaw({address:addr,command:F},'SIRC'+bits);}return'';}"
        "function prontoToHarmonyRaw(hex){const words=String(hex||'').trim().split(/\\s+/).filter(Boolean).map(x=>parseInt(x,16));if(words.length<8||words.some(x=>!Number.isFinite(x)))return'';if(words[0]!==0)return'';const unit=(words[1]||1)*0.241246,freq=Math.round(1000000/unit),pairs=(words[2]||words[3]||0),vals=words.slice(4,4+pairs*2).map(w=>Math.round(w*unit));return harmonyRawFromTimings(freq,vals);}"
        "function kaseikyoRaw(cur){const a=hexBytes(cur.address),c=hexBytes(cur.command);if(a.length<4||c.length<1)return'';const bytes=[a[1],a[2],a[0],a[3],c[0],(a[0]^a[3]^c[0])&255],seq=[];pulse(seq,1,3456);pulse(seq,0,1728);bytes.flatMap(b=>lsbBits(b,8)).forEach(b=>{pulse(seq,1,432);pulse(seq,0,b?1296:432);});pulse(seq,1,432);pulse(seq,0,74736);return seqRaw(38000,seq);}"
        "function flipperEntries(t,path=''){const out=[],src=String(path||'');let cur={};function push(){if(!cur.name){cur={};return;}let key='',raw='',meta=(cur.protocol||cur.type||'raw');if(String(cur.type||'').toLowerCase()==='parsed'){const a=hexBytes(cur.address),c=hexBytes(cur.command),p=cur.protocol||'';if(/^Samsung32/i.test(p))key=keyFromParts(p,a[0],a[0],c[0]);else if(/^NECext/i.test(p)){key=keyFromParts(p,a[0],a[1],c[0]);if(!key&&/_Converted_\\/CSV\\/D\\/Denon\\//i.test(src)){raw=denonKRaw(a[0],a[1],c[0]);meta=raw?'Denon-K converted timing':'NECext unsupported';}}else if(/^NEC/i.test(p))key=keyFromParts(p,a[0],a[0]^255,c[0]);else if(/^Pioneer/i.test(p))key=keyFromParts(p,a[0],a[0]^255,c[0]);else if(/^RCA/i.test(p)){raw=rcaRaw(p,a[0],c[0]);meta=raw?p+' converted timing':p+' unsupported';}else if(/^RC5/i.test(p)){raw=rc5Raw(cur);meta=raw?'RC5 converted timing':'RC5 unsupported';}else if(/^RC6/i.test(p)){raw=rc6Raw(cur);meta=raw?'RC6 converted timing':'RC6 unsupported';}else if(/^SIRC/i.test(p)){raw=sircRaw(cur,p);meta=raw?p+' converted timing':p+' unsupported';}else if(/^Kaseikyo/i.test(p)){raw=kaseikyoRaw(cur);meta=raw?'Kaseikyo converted timing':'Kaseikyo unsupported';}}else if(String(cur.type||'').toLowerCase()==='raw'){const vals=String(cur.data||'').trim().split(/\\s+/).filter(Boolean).map(Number);raw=harmonyRawFromTimings(cur.frequency||38000,vals);meta='raw timings '+(cur.frequency||38000)+' Hz ('+vals.length+' durations)';}out.push({name:cur.name,meta:meta,keycode:key,raw:raw});cur={};}t.replace(/\\r/g,'').split('\\n').forEach(line=>{line=line.trim();if(!line)return;if(line[0]==='#'){push();return;}const i=line.indexOf(':');if(i<0)return;const k=line.slice(0,i).trim().toLowerCase(),v=line.slice(i+1).trim();if(k==='name'&&cur.name)push();cur[k]=cur[k]&&k==='data'?cur[k]+' '+v:v;});push();return out;}"
        "function base64Bytes(s){try{const bin=atob(String(s||'').replace(/\\s+/g,''));return Array.from(bin,c=>c.charCodeAt(0));}catch(e){return[];}}"
        "function broadlinkKind(s){const b=base64Bytes(s);if(b.length<8)return'';if(b[0]===0x26)return'ir';if(b[0]===0xb2||b[0]===0xd7)return'rf';return'';}"
        "function broadlinkRaw(s){const b=base64Bytes(s);if(b.length<8||b[0]!==0x26)return'';let len=b[2]|(b[3]<<8),end=Math.min(b.length,4+len),vals=[];for(let i=4;i<end;){let v=b[i++];if(v===0){if(i+1>=end)break;v=(b[i]<<8)|b[i+1];i+=2;}vals.push(Math.round(v*269000/8192));}return harmonyRawFromTimings(38000,vals);}"
        "function miioRaw(s){const b=base64Bytes(s);if(b.length<8)return'';let vals=[];if(b[0]===0x67&&b[1]===0xa5&&b.length>=72){const edge=b[2]|(b[3]<<8),pairs=Math.floor((edge+1)/2),times=[];for(let i=0;i<16;i++){const o=4+i*4;times.push((b[o]|(b[o+1]<<8)|(b[o+2]<<16)|(b[o+3]<<24))>>>0);}for(let i=68;i<Math.min(b.length,68+pairs);i++){const p=times[b[i]&15]||0,g=times[(b[i]>>4)&15]||0;vals.push(p,g);}}else if(b[0]===0xa5&&b[1]===0x67){const pairs=Math.floor(((b[2]<<8)+b[3]+1)/2),dataStart=Math.max(4,b.length-pairs),times=[];for(let i=4;i+1<dataStart;i+=2)times.push((b[i]<<8)+b[i+1]);for(let i=dataStart;i<b.length;i++)vals.push(times[b[i]&15]||0,times[(b[i]>>4)&15]||0);}vals=vals.filter(Boolean);return harmonyRawFromTimings(38000,vals);}"
        "function sendirRaw(s){const m=String(s||'').match(/sendir\\s*,\\s*[^,]+\\s*,\\s*\\d+\\s*,\\s*(\\d+)\\s*,\\s*\\d+\\s*,\\s*\\d+\\s*,\\s*([0-9,\\s]+)/i);if(!m)return'';const freq=Math.max(10000,Math.min(60000,parseInt(m[1],10)||38000)),vals=m[2].split(',').map(x=>Math.round((parseInt(x,10)||0)*1000000/freq)).filter(Boolean);return harmonyRawFromTimings(freq,vals);}"
        "function rawTimingRows(t,label){const rows=[];String(t||'').replace(/\\r/g,'').split('\\n').forEach((line,i)=>{let m=line.match(/^\\s*([^:=]+?)\\s*[:=]\\s*(\\[?\\s*(?:[-+]?\\d+[\\s,]+){3,}[-+]?\\d+\\s*\\]?)\\s*$/),body=m?m[2]:String(line||'').trim();if(!m){const bm=body.match(/^\\[?\\s*((?:[-+]?\\d+[\\s,]+){3,}[-+]?\\d+)\\s*\\]?\\s*$/);if(!bm)return;body=bm[1];}body=String(body).replace(/^\\s*\\[/,'').replace(/\\]\\s*$/,'');const vals=body.split(/[\\s,]+/).map(Number).filter(Number.isFinite),raw=harmonyRawFromTimings(38000,vals);if(raw)rows.push({name:m?safeImportName(m[1]):(label||'Raw command')+' '+(i+1),meta:'raw timings 38000 Hz ('+vals.length+' durations)',raw:raw});});return rows;}"
        "function prontoEntries(t){const rows=[],lines=String(t||'').replace(/\\r/g,'').split('\\n'),re=/((?:0000|0100|5000|6000|7000)(?:\\s+[0-9a-fA-F]{4}){6,})/g;lines.forEach((line,i)=>{let m;while((m=re.exec(line))){const hex=m[1].replace(/\\s+/g,' ').trim(),raw=prontoToHarmonyRaw(hex),name=safeImportName(line.slice(0,m.index).trim().replace(/[:=,]+$/,'').trim()||'Pronto '+(i+1));rows.push({name:name,meta:raw?'Pronto Hex converted timing':'Pronto Hex unsupported',raw:raw});}});return rows;}"
        "function codeStringRow(name,s,meta){s=String(s||'').trim();if(!s)return null;if(/^G:[^\\r\\n]+?:\\d+$/i.test(s))return{name:name,meta:meta||'Harmony compact code',keycode:s};if(/^F[0-9A-F]+(?:[PS][0-9A-F]+)+$/i.test(s))return{name:name,meta:meta||'Harmony raw timing',raw:s};let raw=sendirRaw(s);if(raw)return{name:name,meta:'Global Cache sendir converted timing',raw:raw};raw=prontoToHarmonyRaw((s.match(/(?:0000|0100|5000|6000|7000)(?:\\s+[0-9a-fA-F]{4}){6,}/)||[])[0]||'');if(raw)return{name:name,meta:'Pronto Hex converted timing',raw:raw};const bk=broadlinkKind(s);raw=broadlinkRaw(s);if(raw)return{name:name,meta:'BroadLink IR base64 converted timing',raw:raw};if(bk==='rf')return{name:name,meta:'BroadLink RF packet - not an IR command',raw:''};raw=miioRaw(s);if(raw)return{name:name,meta:'Xiaomi Miio raw converted timing',raw:raw};const rr=rawTimingRows(s,name);if(rr[0])rr[0].name=name;return rr[0]||null;}"
        "function lircProp(block,key){const m=String(block||'').match(new RegExp('^\\\\s*'+key+'\\\\s+([^\\\\n]+)','im'));return m?m[1].trim():'';}function lircNums(block,key){return lircProp(block,key).split(/\\s+/).map(Number).filter(Number.isFinite);}"
        "function lircCodeBits(hex,n,rev){hex=String(hex||'').replace(/^0x/i,'')||'0';if(typeof BigInt==='function'){try{const v=BigInt('0x'+hex),one=BigInt(1),a=[];if(rev){for(let i=0;i<n;i++)a.push(Number((v>>BigInt(i))&one));}else{for(let i=n-1;i>=0;i--)a.push(Number((v>>BigInt(i))&one));}return a;}catch(e){}}const v=parseInt(hex,16)||0;return rev?lsbBits(v,n):msbBits(v,n);}"
        "function lircCodeRaw(block,hex){const bits=parseInt(lircProp(block,'bits'),10)||32,preBits=parseInt(lircProp(block,'pre_data_bits'),10)||0,one=lircNums(block,'one'),zero=lircNums(block,'zero'),head=lircNums(block,'header'),ptrail=parseInt(lircProp(block,'ptrail'),10)||0,gap=parseInt(lircProp(block,'gap'),10)||45000,freq=parseInt(lircProp(block,'frequency'),10)||38000,flags=lircProp(block,'flags'),rev=/REVERSE/i.test(flags);if(one.length<2||zero.length<2)return'';let arr=[];if(preBits)arr=arr.concat(lircCodeBits(lircProp(block,'pre_data'),preBits,rev));arr=arr.concat(lircCodeBits(hex,bits,rev));const seq=[];if(head.length>=2){pulse(seq,1,head[0]);pulse(seq,0,head[1]);}if(/SHIFT_ENC/i.test(flags)){const half=Math.max(250,Math.round(((one[0]||889)+(one[1]||889))/2));manchester(seq,arr,half,-1);}else arr.forEach(b=>{pulse(seq,1,b?one[0]:zero[0]);pulse(seq,0,b?one[1]:zero[1]);});if(ptrail)pulse(seq,1,ptrail);pulse(seq,0,gap);return seqRaw(freq,seq);}"
        "function lircUnsupportedReason(block){const driver=lircProp(block,'driver'),one=lircNums(block,'one'),zero=lircNums(block,'zero');if(/irman/i.test(driver)||(one[0]===0&&one[1]===0&&zero[0]===0&&zero[1]===0))return'LIRC IRMan decoded code - no replayable timing data';if(driver&&one.length<2&&zero.length<2)return'LIRC driver decoded code - no replayable timing data';return'LIRC code unsupported';}"
        "function lircEntries(t){const out=[];String(t||'').replace(/\\r/g,'').split(/begin\\s+remote/i).slice(1).forEach((part,bi)=>{const block=(part.split(/end\\s+remote/i)[0]||''),remote=safeImportName(lircProp(block,'name')||'LIRC remote '+(bi+1)),freq=parseInt(lircProp(block,'frequency'),10)||38000,rawSec=(block.match(/begin\\s+raw_codes([\\s\\S]*?)end\\s+raw_codes/i)||[])[1];if(rawSec){let name='',vals=[];function push(){const raw=harmonyRawFromTimings(freq,vals);if(name&&raw)out.push({name:name,meta:'LIRC raw timings '+freq+' Hz ('+vals.length+' durations)',raw:raw});vals=[];}rawSec.split('\\n').forEach(line=>{line=line.trim();if(!line)return;const m=line.match(/^name\\s+(.+)/i);if(m){push();name=safeImportName(m[1]);}else vals=vals.concat(line.split(/\\s+/).map(Number).filter(Number.isFinite));});push();}const codes=(block.match(/begin\\s+codes([\\s\\S]*?)end\\s+codes/i)||[])[1];if(codes){codes.split('\\n').forEach(line=>{line=line.trim();const m=line.match(/^(.+?)\\s+(0x[0-9a-fA-F]+|[0-9a-fA-F]+)\\b/);if(!m)return;const raw=lircCodeRaw(block,m[2]);out.push({name:safeImportName(m[1]),meta:raw?'LIRC '+remote+' rendered timing':lircUnsupportedReason(block),raw:raw});});}});return out;}"
        "function girrRegexEntries(t){const out=[],cmdRe=/<(?:[^:>\\s]+:)?command\\b([^>]*)>([\\s\\S]*?)<\\/(?:[^:>\\s]+:)?command>/gi;let m,i=0;while((m=cmdRe.exec(String(t||'')))){const attrs=m[1]||'',body=m[2]||'',am=attrs.match(/\\b(?:name|id)=[\"']([^\"']+)[\"']/i),name=safeImportName((am&&am[1])||'GIRR '+(++i));['raw','pronto','ccf','sendir'].forEach(tag=>{const re=new RegExp('<(?:[^:>\\\\s]+:)?'+tag+'\\\\b[^>]*>([\\\\s\\\\S]*?)<\\\\/(?:[^:>\\\\s]+:)?'+tag+'>','gi');let tm;while((tm=re.exec(body))){const txt=decodeHtml((tm[1]||'').replace(/<[^>]+>/g,' ')).trim();let row=null;if(tag==='raw'){row=rawTimingRows(txt,name)[0];if(row)row.name=name;}else row=codeStringRow(name,txt,tag==='sendir'?'Global Cache sendir converted timing':'GIRR '+tag+' converted timing');if(row)out.push(row);}});}return out;}"
        "function girrEntries(t){const out=[];try{const doc=new DOMParser().parseFromString(String(t||''),'application/xml');if(doc.querySelector('parsererror'))return girrRegexEntries(t);doc.querySelectorAll('command').forEach((cmd,i)=>{const name=safeImportName(cmd.getAttribute('name')||cmd.getAttribute('id')||'GIRR '+(i+1));['raw','pronto','ccf','sendir'].forEach(tag=>{cmd.querySelectorAll(tag).forEach(el=>{const txt=(el.textContent||'').trim();let row=null;if(tag==='raw'){row=rawTimingRows(txt,name)[0];if(row)row.name=name;}else row=codeStringRow(name,txt,tag==='sendir'?'Global Cache sendir converted timing':'GIRR '+tag+' converted timing');if(row)out.push(row);});});});}catch(e){}return out.length?out:girrRegexEntries(t);}"
        "function jsonEntries(t){let obj;try{obj=JSON.parse(String(t||''));}catch(e){return[];}const out=[];function walk(v,path){const name=safeImportName(path.filter(Boolean).slice(-4).join(' ')||'JSON command');if(typeof v==='string'){const row=codeStringRow(name,v,'JSON code');if(row)out.push(row);return;}if(Array.isArray(v)){if(v.length>=4&&v.every(x=>Number.isFinite(Number(x)))){const raw=harmonyRawFromTimings(38000,v.map(Number));if(raw)out.push({name:name,meta:'JSON raw timing array',raw:raw});}else v.forEach((x,i)=>walk(x,path.concat(String(i+1))));return;}if(v&&typeof v==='object'){const label=v.name||v.command||v.button||v.key||v.label;['code','data','raw','pronto','prontoHex','sendir','broadlink','base64','command'].forEach(k=>{if(typeof v[k]==='string'){const row=codeStringRow(safeImportName(label||name),v[k],'JSON '+k);if(row)out.push(row);}});Object.keys(v).forEach(k=>walk(v[k],path.concat(k)));}}walk(obj,[]);return out;}"
        "function irdbProtocolToken(proto){return/^(RC5X?|RC6|MCE|RECS80|Akai|Denon-K|Denon(?:\\{[12]\\})?|Mitsubishi|Velleman|Fujitsu|SharpDVD|Sharp(?:\\{[12]\\})?|DirecTV|GXB|G\\.I\\.Cable(?:\\{[12]\\})?|Proton|F12|NRC17|Nokia32|Nokia|Nokia12|StreamZap|Logitech|JVC-48|JVC(?:\\{[12]\\})?|Konka|Tivo\\s+unit\\s*=\\s*\\d+|XMP(?:-[12])?|Apple|Emerson|ScAtl-6|PaceMSS|Sejin-1-(?:38|56)|Zenith|Barco|Thomson7?|Panasonic2|Panasonic|Aiwa|Panasonic_Old|Dish_Network|48-NEC1|Blaupunkt|RCA(?:-38)?(?:\\(Old\\))?|Sony(?:12|15|20)?|NEC|Samsung32|Pioneer)/i.test(String(proto||''));}"
        "function looksLikeIrdbCsv(t){const lines=String(t||'').replace(/\\r/g,'').split('\\n').map(x=>x.trim()).filter(Boolean);if(!lines.length)return false;const head=csvCells(lines[0]).map(x=>x.toLowerCase());if(head.length>=5&&head[0]==='functionname'&&head[1]==='protocol'&&head[2]==='device'&&head[3]==='subdevice'&&head[4]==='function')return true;for(const line of lines){const c=csvCells(line);if(c.length<5)continue;const name=c[0],proto=c[1],dev=c[2],sub=c[3],fn=c[4];if(!name||!irdbProtocolToken(proto))continue;const d=Number(dev),f=Number(fn),ss=String(sub===undefined?'':sub).trim();const subOk=ss===''||ss==='-1'||(Number.isFinite(Number(ss))&&Number(ss)>=0);if(!Number.isFinite(d)||d<0||!Number.isFinite(f)||f<0||!subOk)continue;return true;}return false;}"
        "function genericCsvEntries(t){const lines=String(t||'').replace(/\\r/g,'').split('\\n').filter(x=>x.trim());if(!lines.length)return[];const head=csvCells(lines[0]).map(x=>x.toLowerCase());if(head[0]==='functionname')return csvEntries(t);const nameIdx=head.findIndex(x=>/^(name|button|command|function|key)$/.test(x)),codeIdx=head.findIndex(x=>/(code|raw|pronto|sendir|broadlink|base64|data)/.test(x));if(nameIdx<0||codeIdx<0)return csvEntries(t);return lines.slice(1).map((line,i)=>{const c=csvCells(line);return codeStringRow(safeImportName(c[nameIdx]||'CSV '+(i+1)),c[codeIdx],'CSV code');}).filter(Boolean);}"
        "function ircEntries(t){const rows=[];String(t||'').replace(/\\r/g,'').split('\\n').forEach((line,i)=>{const m=line.match(/^\\s*([^:=,]+?)\\s*[:=,]\\s*(.+)$/);const row=codeStringRow(safeImportName(m?m[1]:'IRC '+(i+1)),m?m[2]:line,'IRC code');if(row)rows.push(row);});return rows;}"
        "function dedupeCommandRows(rows){const seen=new Set(),names=new Set(),out=[];(rows||[]).forEach(r=>{if(!(r&&r.name))return;const supported=!!(r.raw||r.keycode),fp=(supported?(r.raw?'raw:'+r.raw:'key:'+r.keycode):'unsupported:'+(r.meta||'')+':'+r.name).replace(/\\s+/g,'').toLowerCase();if(seen.has(fp))return;seen.add(fp);let base=safeImportName(r.name),name=base,n=2;while(names.has(name.toLowerCase()))name=(base+' '+(n++)).slice(0,96);names.add(name.toLowerCase());out.push({...r,name:name});});return out;}"
        "function parseIrText(t,source,path){t=String(t||'');let rows=[];const low=String(path||'').toLowerCase(),hint=String(source||'').toLowerCase(),irdbCsv=looksLikeIrdbCsv(t);if(hint==='flipper'||/\\.ir$/.test(low)||/^Filetype:\\s*IR/i.test(t))rows=rows.concat(flipperEntries(t,path));if(hint==='irdb'||/\\.csv$/.test(low)||irdbCsv)rows=rows.concat(genericCsvEntries(t));if(hint==='lirc'||/begin\\s+remote/i.test(t)||/\\.lirc|\\.lircd|\\.conf/.test(low))rows=rows.concat(lircEntries(t));if(hint==='smartir'||/\\.json$/.test(low)||/^\\s*[\\[{]/.test(t))rows=rows.concat(jsonEntries(t));if(hint==='remotecentral'||/<html|Copy to Clipboard|Infrared Hex/i.test(t))rows=rows.concat(remoteCentralCommandEntries(t));if(/<\\?xml|<girr|<command/i.test(t))rows=rows.concat(girrEntries(t));const structured=/^(flipper|irdb|lirc|smartir|remotecentral)$/.test(hint)||/^Filetype:\\s*IR/i.test(t)||/begin\\s+remote/i.test(t)||/^\\s*[\\[{]/.test(t)||irdbCsv;if((hint==='custom'||!structured||!rows.length)&&!(irdbCsv&&rows.length))rows=rows.concat(prontoEntries(t),ircEntries(t),rawTimingRows(t,'Raw command'));return dedupeCommandRows(rows);}"
        "function irdbStatus(t){const s=$('irdbStatus');if(s)s.textContent=t;}"
        "function irdbLog(t){const l=$('irdbLog');if(!l)return;let p=l.textContent||'';if(/^Ready\\./.test(p))p='';l.textContent=(t?new Date().toLocaleTimeString()+'  '+t+'\\n':'')+p.slice(0,6000);}"
        "function clearIrdPreview(){const p=$('irdbPayload'),box=$('irdbPreview');if(p)p.value='';if(box){box.replaceChildren();box.classList.add('hidden');}}"
        "function safeImportName(s){s=String(s||'Command').replace(/[|\"\\\\\\r\\n]/g,' ').replace(/\\s+/g,' ').trim().slice(0,96);return s||'Command';}"
        "function sourceLabel(s){return({irdb:'probonopd/irdb',flipper:'Flipper-IRDB',lirc:'LIRC remotes',smartir:'SmartIR JSON',remotecentral:'RemoteCentral',custom:'Pasted file or URL',stored:'Saved device'}[s]||s||'Unknown source');}"
        "function harmonyQueryParts(q){q=String(q||'').trim();let m=q.match(/^([^,]+),\\s*(.+)$/);if(m)return{man:m[1].trim(),model:m[2].trim()};const p=q.split(/\\s+/);return{man:p.shift()||'',model:p.join(' ')||''};}"
        "function decodeHtml(s){const e=document.createElement('textarea');e.innerHTML=String(s||'');return e.value;}"
        "function rcSlug(s){return normText(String(s||'').replace(/&/g,' ')).replace(/\\s+/g,'_').replace(/^_+|_+$/g,'');}"
        "function rcNormalizePath(href,base){href=String(href||'').trim();try{if(/^https?:/i.test(href)){const u=new URL(href);href=u.pathname;}}catch(e){}if(!href||href[0]==='#'||href[0]==='?')return'';if(href[0]==='/')return href;return String(base||'/cgi-bin/codes/').replace(/\\/?$/,'/')+href.replace(/^\\.\\//,'');}"
        "let rcProxyBlockedUntil=0;async function rcFetch(path){path=rcNormalizePath(path,'/cgi-bin/codes/');try{const r=await fetch('/api/remotecentral-fetch?path='+encodeURIComponent(path));const j=await r.json();if(j.ok)return j.html||'';if(!/http 30[1278]/i.test(j.error||''))throw new Error(j.error||'RemoteCentral fetch failed');}catch(e){if(/invalid RemoteCentral/i.test(e.message||''))throw e;}if(Date.now()<rcProxyBlockedUntil)throw new Error('RemoteCentral reader temporarily unavailable; try again shortly');const proxy='https://r.jina.ai/http://www.remotecentral.com'+path,ctl=new AbortController(),timer=setTimeout(()=>ctl.abort(),9000);let pr;try{pr=await fetch(proxy,{headers:{Accept:'text/plain'},signal:ctl.signal});}catch(e){throw new Error(e&&e.name==='AbortError'?'RemoteCentral reader timed out':'RemoteCentral reader request failed');}finally{clearTimeout(timer);}if(!pr.ok){if(pr.status===429)rcProxyBlockedUntil=Date.now()+120000;throw new Error('RemoteCentral reader http '+pr.status);}return await pr.text();}"
        "function rcPageLinks(html,brand){const base='/cgi-bin/codes/'+brand+'/',seen=new Set(),out=[],re=/<a\\s+[^>]*href=[\"']([^\"']+)[\"'][^>]*>([\\s\\S]*?)<\\/a>/gi;let m;while((m=re.exec(html))){const path=rcNormalizePath(m[1],base);if(path.startsWith(base)&&/\\/page-\\d+\\/?$/i.test(path)&&!seen.has(path)){seen.add(path);out.push(path);}}return out.slice(0,5);}"
        "function scoreRcMatch(label,q){const toks=queryTokens(q),n=normText(label);if(!toks.length)return 0;let score=0;for(const t of toks){if(!n.includes(t))return -1;score+=n.split(/\\s+/).includes(t)?45:18;}if(n.includes(normText(q)))score+=80;return score-Math.min(n.length/24,20);}"
        "function rcPushModelLink(out,seen,path,title,base,q,weak){path=rcNormalizePath(path,base);title=plainText(title);if(!path.startsWith(base)||path===base||/\\/page-\\d+\\/?$/i.test(path)||!title||seen.has(path))return;let score=scoreRcMatch(title+' '+path,q),browse=false;if(score<0){if(!weak)return;score=8;browse=true;}seen.add(path);out.push({source:'remotecentral',path:path,title:title,meta:browse?'RemoteCentral category page':'RemoteCentral model page',score:score,browseFallback:browse});}"
        "function rcModelLinks(html,brand,q,weak){const base='/cgi-bin/codes/'+brand+'/',seen=new Set(),out=[];let m,re=/<a\\s+[^>]*href=[\"']([^\"']+)[\"'][^>]*>([\\s\\S]*?)<\\/a>/gi;while((m=re.exec(html)))rcPushModelLink(out,seen,m[1],m[2],base,q,weak);re=/\\[([^\\]\\n]{1,180})\\]\\(((?:https?:\\/\\/(?:www\\.)?remotecentral\\.com)?[^)\\s]+)\\)/gi;while((m=re.exec(html)))rcPushModelLink(out,seen,m[2],m[1],base,q,weak);return out;}"
        "async function remoteCentralEntries(q){const parts=harmonyQueryParts(q),brand=rcSlug(parts.man),model=(parts.model||q).trim();if(!brand||!model||normText(model).length<3)return[];let first;try{first=await rcFetch('/cgi-bin/codes/'+brand+'/');}catch(e){return[];}const pages=[first],links=rcPageLinks(first,brand);for(const p of links){try{pages.push(await rcFetch(p));}catch(e){}}let rows=pages.flatMap(h=>rcModelLinks(h,brand,model,false));if(!rows.length)rows=pages.flatMap(h=>rcModelLinks(h,brand,model,true)).slice(0,24);return rows.sort((a,b)=>b.score-a.score||a.title.length-b.title.length).slice(0,80);}"
        "function rcCleanCommandName(s){s=decodeHtml(String(s||'')).replace(/\\(\\s*Copy\\s+to\\s+Clipboard\\s*\\)/ig,'').replace(/[|\"\\\\]/g,'').replace(/\\s+/g,' ').trim();if(!s||/^(Image|Return|Remote Model|Infrared Hex|This model|Features|Hex Codes|Page:|Copyright|Home|News|Reviews|Files|Forums)$/i.test(s))return'';return s.slice(0,96);}"
        "function rcCommandName(lines,i,prefix){let n=rcCleanCommandName(prefix);if(n)return n;for(let j=i-1;j>=0&&j>=i-8;j--){n=rcCleanCommandName(lines[j]);if(n&&!/^[0-9a-f]{4}\\s/i.test(n))return n;}return 'Command '+(i+1);}"
        "function remoteCentralCommandEntries(html){let text=String(html||'').replace(/<script[\\s\\S]*?<\\/script>/gi,'').replace(/<style[\\s\\S]*?<\\/style>/gi,'').replace(/<br\\s*\\/?\\s*>/gi,'\\n').replace(/<\\/(td|tr|p|div|li)>/gi,'\\n').replace(/<[^>]+>/g,' ');text=decodeHtml(text).replace(/\\(Copy to Clipboard\\)/ig,'\\n(Copy to Clipboard)\\n');const lines=text.replace(/\\r/g,'').split('\\n').map(x=>x.replace(/\\s+/g,' ').trim()).filter(Boolean),rows=[];const pronto=/((?:0000|0100|5000|6000|7000)(?:\\s+[0-9a-fA-F]{4}){10,})/g;lines.forEach((line,i)=>{let m;while((m=pronto.exec(line))){const hex=m[1].replace(/\\s+/g,' ').trim(),raw=prontoToHarmonyRaw(hex);rows.push({name:rcCommandName(lines,i,line.slice(0,m.index)),meta:raw?'Pronto converted raw ('+hex.split(' ').length+' words)':'Pronto unsupported format',raw:raw});}});return rows;}"
        "function normText(s){return String(s||'').toLowerCase().replace(/[^a-z0-9]+/g,' ').trim();}"
        "function queryTokens(s){return normText(s).split(/\\s+/).filter(Boolean);}"
        "function scoreIrdPath(entry,q){if(entry.source==='remotecentral'&&entry.browseFallback)return entry.score||1;const label=(entry.title||'')+' '+entry.path+' '+(entry.meta||''),toks=queryTokens(q),n=normText(label),parts=n.split(/\\s+/).filter(Boolean);if(!toks.length)return 0;let score=0;for(const t of toks){if(!n.includes(t))return -1;if(parts.includes(t))score+=40;else if(parts.some(p=>p.startsWith(t)))score+=22;else score+=10;}const nq=normText(q);if(n.includes(nq))score+=80;if(label.toLowerCase().includes(q.toLowerCase()))score+=30;if(entry.source==='flipper')score+=4;if(entry.source==='irdb')score+=2;score-=Math.min(label.length/16,25);return score;}"
        "function categoryHints(q){const n=normText(q),p=harmonyQueryParts(q),man=normText(p.man),model=normText(p.model),h=[];function add(){[...arguments].forEach(x=>{if(!h.includes(x))h.push(x);});}if(/\\b(tv|television|hdtv|plasma|oled|qled|qned|webos|roku|bravia|viera|4k|8k)\\b/.test(n)||(man==='lg'&&/^(?:[a-z]?\\d{1,2}|[cbgmz]\\d)\\b/.test(model)))add('tv','tvs','television','plasma','oled');if(/\\b(ac|air|conditioner|climate|heat|cool)\\b/.test(n))add('ac','acs','air','conditioner');if(/\\b(sound ?bar|speaker|receiver|avr|amplifier|audio)\\b/.test(n))add('sound','soundbar','soundbars','receiver','audio','speaker');if(/\\b(blu ?ray|dvd|player|disc)\\b/.test(n))add('blu','ray','dvd','player');if(/\\b(projector|beamer)\\b/.test(n))add('projector','projectors');return h;}"
        "function scoreIrdFallback(entry,q){const label=(entry.title||'')+' '+entry.path+' '+(entry.meta||''),n=normText(label),parts=n.split(/\\s+/).filter(Boolean),qp=harmonyQueryParts(q),man=normText(qp.man);if(!man||!n.includes(man))return-1;let score=18;if(parts.includes(man))score+=38;else if(parts.some(p=>p.startsWith(man)))score+=20;const hints=categoryHints(q);let hintHits=0;hints.forEach(h=>{if(n.includes(h)){score+=24;hintHits++;}});queryTokens(qp.model).filter(t=>t.length>=3).forEach(t=>{if(n.includes(t))score+=45;});if(hints.length&&!hintHits)score-=12;if(entry.source==='flipper')score+=4;if(entry.source==='irdb')score+=2;score-=Math.min(label.length/22,18);return score;}"
        "function rankIrdEntries(entries,q){let rows=dedupeIrdEntries((entries||[]).map(r=>({...r,score:scoreIrdPath(r,q)})).filter(r=>r.score>=0)).sort((a,b)=>b.score-a.score||String(a.path).length-String(b.path).length);rows.fallback=false;if(q&&rows.length===0){rows=dedupeIrdEntries((entries||[]).map(r=>({...r,score:scoreIrdFallback(r,q)})).filter(r=>r.score>=0)).sort((a,b)=>b.score-a.score||String(a.path).length-String(b.path).length);rows.fallback=rows.length>0;}return rows;}"
        "function dedupeIrdEntries(rows){const seen=new Set(),out=[],dupes=[];(rows||[]).forEach(r=>{const key=(r.source||'')+'|'+String(r.path||'').toLowerCase();if(!r.path)return;if(seen.has(key)){dupes.push(r);return;}seen.add(key);out.push(r);});out.dupes=dupes.length;return out;}"
        "function sourceBreakdown(rows){const c={};(rows||[]).forEach(r=>{const k=sourceLabel(r.source||'irdb');c[k]=(c[k]||0)+1;});return Object.entries(c).sort((a,b)=>b[1]-a[1]||a[0].localeCompare(b[0])).map(x=>x[0]+' '+x[1]).join(', ');}"
        "async function jsonOk(url){const r=await fetch(url);if(!r.ok)throw new Error('http '+r.status);return r.json();}"
        "async function loadIrdSource(src){if(irdbCache[src])return irdbCache[src];if(src==='flipper'){const j=await jsonOk(FLIPPER_INDEX),files=j.tree||j.files||[];irdbCache[src]=files.filter(x=>!x.type||x.type==='blob').map(x=>(x.path||x.name||x).replace(/^\\//,'')).filter(x=>x.endsWith('.ir')).map(path=>({source:src,path:path}));}else if(src==='lirc'){let paths;try{const j=await jsonOk(LIRC_INDEX);paths=(j.tree||[]).filter(x=>x.type==='blob').map(x=>(x.path||'').replace(/^\\//,''));}catch(e){const j=await jsonOk('https://data.jsdelivr.com/v1/package/gh/probonopd/lirc-remotes@master/flat');paths=(j.files||[]).map(x=>(x.name||'').replace(/^\\//,''));}irdbCache[src]=paths.filter(x=>x&&x!=='README.md'&&!/\\.(png|jpg|jpeg|gif|md|html)$/i.test(x)).map(path=>({source:src,path:path}));}else if(src==='smartir'){let paths;try{const j=await jsonOk(SMARTIR_INDEX);paths=(j.tree||[]).filter(x=>x.type==='blob').map(x=>(x.path||'').replace(/^\\//,''));}catch(e){const j=await jsonOk('https://data.jsdelivr.com/v1/package/gh/smartHomeHub/SmartIR@master/flat');paths=(j.files||[]).map(x=>(x.name||'').replace(/^\\//,''));}irdbCache[src]=paths.filter(x=>/^codes\\/.+\\.json$/i.test(x)).map(path=>({source:src,path:path}));}else{const r=await fetch(IRDB_BASE+'index');if(!r.ok)throw new Error('http '+r.status);const t=await r.text();irdbCache[src]=t.replace(/\\r/g,'').split('\\n').map(x=>x.trim()).filter(x=>x.endsWith('.csv')).map(path=>({source:src,path:path}));}return irdbCache[src];}"
        "async function loadIrdSources(names,logFn){const settled=await Promise.all(names.map(s=>loadIrdSource(s).then(rows=>({s:s,rows:rows})).catch(e=>({s:s,error:e}))));const missed=settled.filter(x=>x.error).map(x=>x.s+' '+(x.error.message||x.error));if(missed.length&&logFn)logFn('source index skipped: '+missed.join('; '));return settled.filter(x=>!x.error).flatMap(x=>x.rows);}"
        "async function loadIrdIndexes(){const src=$('irdbSource')?.value||'all',want=src==='all'?['irdb','flipper','lirc','smartir']:(src==='remotecentral'||src==='custom'?[]:[src]);irdbIndex=await loadIrdSources(want,irdbLog);if(want.length&&!irdbIndex.length)throw new Error('no database indexes loaded');return irdbIndex;}"
        "function updateIrdPayload(){const p=$('irdbPayload'),pre=$('irdbPrefix');if(!p)return;const prefix=pre?pre.value:'';p.value=Array.from(document.querySelectorAll('#irdbPreview input[type=checkbox]:checked')).map(cb=>{const name=prefix+cb.dataset.name;if(cb.dataset.mode==='raw')return name+'|raw|'+(cb.dataset.raw||'');return name+'|'+cb.dataset.keycode;}).join('\\n');}"
        "function renderIrdRows(rows){const box=$('irdbPreview');if(!box)return;box.replaceChildren();let ok=0,raw=0,key=0,unsupported={};if(!rows.length){const d=document.createElement('div');d.className='muted mini';d.textContent='No importable commands found on this page. Try another model page or learn the command manually.';box.append(d);box.classList.remove('hidden');updateIrdPayload();irdbStatus('no importable commands found');irdbLog('parsed 0 importable commands');return;}rows.forEach(r=>{const name=safeImportName(r.name),label=document.createElement('label'),cb=document.createElement('input'),span=document.createElement('span'),supported=!!(r.keycode||r.raw);cb.type='checkbox';cb.checked=supported;cb.disabled=!supported;cb.dataset.name=name;cb.dataset.keycode=r.keycode||'';cb.dataset.raw=r.raw||'';cb.dataset.mode=r.raw?'raw':'keycode';span.textContent=name+' / '+(r.meta||'unknown')+(supported?'':' / unsupported');label.append(cb,span);box.append(label);if(supported){ok++;if(r.raw)raw++;else key++;}else{const m=r.meta||'unknown';unsupported[m]=(unsupported[m]||0)+1;}});box.classList.remove('hidden');box.querySelectorAll('input').forEach(x=>x.addEventListener('change',updateIrdPayload));updateIrdPayload();const bad=rows.length-ok;irdbStatus(ok+' importable commands from '+rows.length+' rows ('+key+' compact, '+raw+' timing, '+bad+' unsupported)');irdbLog('parsed '+rows.length+' rows: '+ok+' importable ('+key+' compact, '+raw+' timing), '+bad+' unsupported');const top=Object.entries(unsupported).sort((a,b)=>b[1]-a[1]).slice(0,4).map(x=>x[0]+' x'+x[1]).join(', ');if(top)irdbLog('unsupported protocols: '+top);}"
        "function irdbImportBlockReason(parsed,supported,selected,payload){payload=String(payload||'');if(parsed<=0)return'0 rows parsed';if(supported<=0)return'rows parsed but all unsupported';if(selected<=0)return'supported rows exist but none selected';if(!payload.trim())return'payload unexpectedly empty';return '';}"
        "function irdbImportBlockReasonFromDom(){const cbs=Array.from(document.querySelectorAll('#irdbPreview input[type=checkbox]'));const parsed=cbs.length,supported=cbs.filter(cb=>!cb.disabled).length,selected=cbs.filter(cb=>cb.checked&&!cb.disabled).length,payload=$('irdbPayload')?.value||'';return irdbImportBlockReason(parsed,supported,selected,payload);}"
        "function renderIrdResults(rows){const box=$('irdbResults'),dl=$('irdbMatches');if(dl)dl.replaceChildren();if(!box)return;box.replaceChildren();if(!rows.length){box.classList.add('hidden');return;}rows.slice(0,100).forEach(r=>{const label=r.title? r.title+' - '+r.path:r.path;if(dl){const o=document.createElement('option');o.value=r.path;o.label=sourceLabel(r.source);dl.append(o);}const b=document.createElement('button');b.type='button';b.className='match';b.innerHTML='<strong>'+escHtml(sourceLabel(r.source))+'</strong> '+escHtml(label)+'<div class=\"queue-meta\">score '+Math.round(r.score||0)+' - '+escHtml(r.path)+'</div>';b.addEventListener('click',()=>pickIrdResult(r,true));box.append(b);});box.classList.remove('hidden');}"
        "function updateIrdMatches(){const q=$('irdbSearch')?.value||'',path=$('irdbPath'),rows=rankIrdEntries(irdbIndex,q);renderIrdResults(rows);if(path&&irdbIndex.some(r=>r.path===q)){const r=irdbIndex.find(r=>r.path===q);pickIrdResult(r,false);}else if(q&&rows.length){if(path&&!path.value){path.value=rows[0].path;path.dataset.source=rows[0].source;}if(rows.fallback)irdbLog('no exact match for '+JSON.stringify(q)+'; showing broader manufacturer/category matches');irdbStatus((rows.fallback?'no exact model match; showing ':'found ')+rows.length+' candidate files'+(rows.dupes?' after '+rows.dupes+' duplicate paths skipped':'')+' ('+sourceBreakdown(rows)+')');}else if(q){irdbStatus('no matching files');}}"
        "function pickSourceForPath(path){const p=$('irdbPath'),forced=p?.dataset.source,src=$('irdbSource')?.value||'all',low=String(path||'').toLowerCase();if(src!=='all')return src;if(forced&&p&&String(p.value||'').toLowerCase()===low&&low)return forced;if(low.includes('remotecentral.com/cgi-bin/codes/')||low.startsWith('/cgi-bin/codes/'))return'remotecentral';if(low.includes('lirc-remotes')||/\\.(conf|lircd|lirc)$/.test(low))return'lirc';if(low.includes('smarthomehub/smartir')||/codes\\/.+\\.json$/.test(low))return'smartir';return low.endsWith('.ir')?'flipper':(low.endsWith('.csv')?'irdb':'custom');}"
        "function pickIrdResult(r,fetchNow){const p=$('irdbPath');if(p){p.value=r.path;p.dataset.source=r.source;}irdbStatus('selected '+sourceLabel(r.source)+' '+r.path);if(fetchNow)fetchIrdPath();}"
        "async function runIrdSearch(){try{const src=$('irdbSource')?.value||'all',q=$('irdbSearch')?.value||'';clearIrdPreview();irdbStatus('searching libraries...');irdbLog('search '+(q.trim()?JSON.stringify(q.trim()):'all files')+' in '+src);await loadIrdIndexes();irdbLog('loaded '+irdbIndex.length+' local database file entries ('+sourceBreakdown(irdbIndex)+')');if((src==='all'||src==='remotecentral')&&q.trim()){try{const rr=await remoteCentralEntries(q);irdbIndex=irdbIndex.concat(rr);irdbLog('RemoteCentral candidates: '+rr.length);}catch(e){irdbStatus('RemoteCentral search skipped: '+(e.message||e));irdbLog('RemoteCentral skipped: '+(e.message||e));}}irdbIndex=dedupeIrdEntries(irdbIndex);if(irdbIndex.dupes)irdbLog('skipped '+irdbIndex.dupes+' duplicate candidate paths');updateIrdMatches();if(!q.trim())irdbStatus('loaded '+irdbIndex.length+' library files ('+sourceBreakdown(irdbIndex)+')');}catch(e){irdbStatus('library search failed: '+(e.message||e));irdbLog('search failed: '+(e.message||e));}}"
        "const loadIndex=$('irdbLoadIndex');if(loadIndex){loadIndex.addEventListener('click',()=>{syncProfileToSearch(false);runIrdSearch();});}"
        "async function searchFromProfile(saveFirst){const d=profileData(),q=profileQuery();if(!q){irdbStatus('enter manufacturer and model first');return;}try{if(saveFirst){wizStatus('profileStatus','saving device...');await loadWizardInventory();let id=findProfileDeviceId(d);if(!id){await postForm('/ir/new-device',d);await loadWizardInventory();id=findProfileDeviceId(d);}selectDeviceEverywhere(id,d.name);wizStatus('profileStatus',id?'device saved and selected':'device saved; choose it from the device list');}const src=$('irdbSource'),s=$('irdbSearch');if(src)src.value='all';if(s)s.value=q;const p=$('irdbPath'),r=$('irdbResults');if(p){p.value='';delete p.dataset.source;}if(r){r.replaceChildren();r.classList.add('hidden');}clearIrdPreview();showWizardPanel('library');await runIrdSearch();}catch(e){wizStatus('profileStatus','device save failed: '+(e.message||e));}}"
        "const profileSearch=$('profileSearch');if(profileSearch){profileSearch.addEventListener('click',()=>searchFromProfile(false));}"
        "const profileForm=$('profileDeviceForm');if(profileForm){profileForm.addEventListener('submit',e=>{e.preventDefault();searchFromProfile(true);});}"
        "const search=$('irdbSearch');if(search){search.addEventListener('input',()=>{if(irdbIndex.length)updateIrdMatches();});search.addEventListener('change',()=>{if(irdbIndex.length)updateIrdMatches();});}"
        "const source=$('irdbSource');if(source)source.addEventListener('change',()=>{irdbIndex=[];syncProfileToSearch(false);const p=$('irdbPath'),s=$('irdbSearch'),r=$('irdbResults');if(p){p.value='';delete p.dataset.source;}if(r){r.replaceChildren();r.classList.add('hidden');}clearIrdPreview();if(s&&s.value.trim())runIrdSearch();else irdbStatus('choose what to search for');});"
        "const prefix=$('irdbPrefix');if(prefix)prefix.addEventListener('input',updateIrdPayload);"
        "async function fetchIrdPath(){const pathBox=$('irdbPath');let path=(pathBox?.value||'').trim(),source=pickSourceForPath(path);if(!path){irdbStatus('choose a file, page, URL, or paste codes below');return;}try{clearIrdPreview();irdbLog('fetch '+sourceLabel(source)+' '+path);if(source==='remotecentral'){irdbStatus('fetching RemoteCentral Pronto hex...');const html=await rcFetch(path);const rows=parseIrText(html,source,path);irdbLog('downloaded RemoteCentral page, '+html.length+' bytes');renderIrdRows(rows);return;}irdbStatus('fetching commands...');let url=path;if(!/^https?:/i.test(url)){url=url.replace(/^\\//,'');if(source==='flipper')url=FLIPPER_BASE+url;else if(source==='lirc')url=LIRC_BASE+url;else if(source==='smartir')url=SMARTIR_BASE+url;else url=IRDB_BASE+url.replace(/^codes\\//,'');}const r=await fetch(url);if(!r.ok)throw new Error('http '+r.status);const text=await r.text();irdbLog('downloaded '+text.length+' bytes from '+sourceLabel(source));renderIrdRows(parseIrText(text,source,path));}catch(e){irdbStatus('command fetch failed: '+(e.message||e));irdbLog('fetch failed: '+(e.message||e));}}"
        "const pathBox=$('irdbPath');if(pathBox)pathBox.addEventListener('input',()=>{delete pathBox.dataset.source;});"
        "const fetchBtn=$('irdbFetch');if(fetchBtn){fetchBtn.addEventListener('click',fetchIrdPath);}"
        "const irdbFile=$('irdbFile');if(irdbFile){irdbFile.addEventListener('change',()=>{const file=irdbFile.files&&irdbFile.files[0];if(!file)return;const reader=new FileReader();reader.onload=()=>{const p=$('irdbPaste');if(p)p.value=reader.result||'';irdbStatus('loaded file '+file.name+'; click Parse Pasted Codes');};reader.readAsText(file);});}"
        "const parsePaste=$('irdbParsePaste');if(parsePaste){parsePaste.addEventListener('click',()=>{const text=$('irdbPaste')?.value||'',file=$('irdbFile')?.files?.[0],pathBox=$('irdbPath');let path=file?file.name:(pathBox?.value||'').trim();let source;if(file){source=pickSourceForPath(path);}else{path=path||'pasted codes';if(pathBox){delete pathBox.dataset.source;pathBox.value='';}source=pickSourceForPath(path);}clearIrdPreview();if(!text.trim()){irdbStatus('paste a code file or choose a file first');return;}const rows=parseIrText(text,source,path);irdbLog('parsed pasted/file input as '+sourceLabel(source)+': '+rows.length+' commands');renderIrdRows(rows);});}"
        "async function postJson(path,data){const r=await fetch(path,{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:new URLSearchParams(data||{})});const t=await r.text();let j;try{j=JSON.parse(t);}catch(e){throw new Error(t||('http '+r.status));}if(!r.ok||j.ok===false)throw new Error(j.message||j.error||('http '+r.status));return j;}"
        "function btFields(){return{type:$('btType')?.value||'btkeyboard',name:($('btName')?.value||'Harmony Keyboard').trim(),bdaddr:($('btAddr')?.value||'').trim(),pin:($('btPin')?.value||'').trim(),code:($('btCode')?.value||'').trim(),timeout:$('btTimeout')?.value||'8'};}"
        "function btLog(t){const el=$('btLog');if(el)el.textContent=t||'';}"
        "function btAppend(t){const el=$('btLog');if(!el)return;let p=el.textContent||'';if(/^Ready\\./.test(p))p='';if(p.length>6000)p=p.slice(-5000);el.textContent=(p?p+'\\n':'')+String(t||'');el.scrollTop=el.scrollHeight;}"
        "function btPairStatus(t){const el=$('btPairStatus');if(el)el.textContent=t||'';}"
        "function btMaybeFillAddr(raw){raw=String(raw||'');let m=raw.match(/ACL\\s+([0-9A-F]{2}(?::[0-9A-F]{2}){5})/i)||raw.match(/dev_([0-9A-F]{2}(?:_[0-9A-F]{2}){5})/i);if(m){const addr=m[1].replace(/_/g,':').toUpperCase(),el=$('btAddr');if(el&&!el.value.trim()){el.value=addr;btAppend('target address detected: '+addr);}}}"
        "function btSummarizeAdapter(raw){raw=String(raw||'');const addr=(raw.match(/BD Address:\\s*([0-9A-F:]{17})/i)||[])[1]||'',name=(raw.match(/Name:\\s*'([^']+)'/i)||[])[1]||'',mode=(raw.match(/UP RUNNING[^\\n]*/)||[])[0]||'',acl=(raw.match(/ACL\\s+([0-9A-F:]{17})/i)||[])[1]||'',disc=/\"Discoverable\"[\\s\\S]{0,80}boolean true/.test(raw),pair=/\"Pairable\"[\\s\\S]{0,80}boolean true/.test(raw);return [name?('Name: '+name):'',addr?('Address: '+addr):'',mode?('Mode: '+mode.trim()):'',('Connected target: '+(acl||'none')),('Discoverable: '+(disc?'yes':'no')),('Pairable: '+(pair?'yes':'no'))].filter(Boolean).join('\\n')+'\\n\\n'+raw;}"
        "let btLiveConnected=false;function btSetConnected(v,address){btLiveConnected=!!v;const s=$('btPairStatus');if(s)s.dataset.connected=btLiveConnected?'true':'false';const b=$('btConnectionBadge');if(b){b.classList.remove('ok','bad','warn');b.classList.add(btLiveConnected?'ok':'bad');b.textContent=btLiveConnected?('Connected'+(address?' · '+address:'')):'Not connected';}}"
        "async function btRuntimeStatus(){try{const j=await (await fetch('/api/bt-text-status',{cache:'no-store'})).json(),s=$('btRuntimeStatus'),stamp=Number(j.updated||0),now=Math.round(Date.now()/1000),age=stamp>946684800&&stamp<=now+300?Math.max(0,now-stamp):null,live=j.runtime&&j.state==='listening'&&!!j.target;btSetConnected(live,j.target||'');const lines=['Runtime: '+(j.runtime?'running':'missing'),'State: '+(j.state||'unknown'),j.pid?('PID: '+j.pid):'',j.target?('Target: '+j.target):'Target: none',age!==null?('Updated: '+age+'s ago'):(stamp?'Updated: current hub session':''),'Sent: '+(j.sent||0)+'  Skipped: '+(j.skipped||0),j.error?('Note: '+j.error):''];if(s)s.textContent=lines.filter(Boolean).join('\\n');btAppend('FIFO runtime '+(j.runtime?j.state:(j.state||'missing')));return j;}catch(e){btSetConnected(false,'');const s=$('btRuntimeStatus');if(s)s.textContent='Runtime status failed: '+(e.message||e);btAppend('runtime status failed: '+(e.message||e));}}"
        "async function btPost(action,extra,quiet){const data=Object.assign(btFields(),extra||{},{action:action});if(!quiet)btLog(action+'...');try{const j=await postJson('/api/bt-call',data),target=j.detectedAddress||data.bdaddr||'';if(typeof j.connected==='boolean')btSetConnected(j.connected,j.connected?target:'');if(j.detectedAddress){const el=$('btAddr');if(el&&!el.value.trim())el.value=j.detectedAddress;btAppend('target address detected: '+j.detectedAddress);}if(['pairing_on','pairing_off','adapter_status'].includes(action)){btPairStatus(btSummarizeAdapter(j.responseRaw||''));btMaybeFillAddr(j.responseRaw||'');}else if(action==='status'){btPairStatus((j.connected?('Connected target: '+(target||'detected')):'Connected target: none')+'\\n\\n'+(j.responseRaw||''));}if(j.connectionRaw)btMaybeFillAddr(j.connectionRaw);if(!quiet)btLog(JSON.stringify(j,null,2));return j;}catch(e){btSetConnected(false,'');if(quiet)throw e;btLog(action+' failed: '+(e.message||e));}}"
        "async function btRefreshStatus(){await btRuntimeStatus();try{return await btPost('status',{},true);}catch(e){btAppend('connection status failed: '+(e.message||e));return null;}}"
        "function btSavedTargetData(){const d=btFields();return{name:d.name||'Bluetooth keyboard target',type:d.type||'btkeyboard',bdaddr:String(d.bdaddr||'').toUpperCase()};}"
        "const btSaveTargetForm=$('btSaveTargetForm');if(btSaveTargetForm){btSaveTargetForm.addEventListener('submit',e=>{const d=btSavedTargetData();if(!btLiveConnected){e.preventDefault();btAppend('save target blocked: paired is not enough; establish a live connected target first.');return;}if(!/^[0-9A-F]{2}(:[0-9A-F]{2}){5}$/.test(d.bdaddr)){e.preventDefault();btAppend('save target needs the connected target address. Refresh status after pairing.');return;}const n=$('btSaveTargetName'),t=$('btSaveTargetType'),a=$('btSaveTargetAddr');if(n)n.value=d.name;if(t)t.value=d.type;if(a)a.value=d.bdaddr;});}"
        "const btSaveScript=$('btSaveScriptCommand');if(btSaveScript){btSaveScript.addEventListener('click',async()=>{const deviceId=$('btScriptDevice')?.value||'',name=($('btScriptCommandName')?.value||'').trim(),script=$('btScript')?.value||'',delay=String(btDelay());if(!deviceId){btAppend('choose a saved Bluetooth device first');return;}if(!name){btAppend('enter a command name before saving the script');return;}if(!script.trim()){btAppend('paste a keyboard script before saving');return;}try{btAppend('saving Bluetooth command '+name+'...');const res=await postForm('/bt/command',{deviceId:deviceId,name:name,delayMs:delay,script:script});btAppend(plainText(res.text)||'Bluetooth command saved');setTimeout(()=>location.reload(),600);}catch(e){btAppend('save command failed: '+(e.message||e));}});}"
        "function btSleep(ms){return new Promise(r=>setTimeout(r,ms));}"
        "function btDelay(){let v=parseInt($('btScriptDelay')?.value||'35',10);if(!Number.isFinite(v))v=35;v=Math.max(15,Math.min(5000,v));const e=$('btScriptDelay');if(e)e.value=String(v);return v;}"
        "function btCleanKey(s){s=String(s||'').trim().toLowerCase();const a={'return':'enter','esc':'escape','del':'delete','up':'directionup','down':'directiondown','left':'directionleft','right':'directionright','pgup':'pageup','pgdn':'pagedown','vol+':'volumeup','vol-':'volumedown','mute':'volumemute'};s=a[s]||s;if(/^f([1-9]|1[0-2])$/.test(s))return s;if(/^[0-9]$/.test(s))return'number'+s;return s.replace(/[^a-z0-9_-]/g,'');}"
        "function btComboCode(s){const parts=String(s||'').toLowerCase().split(/[+\\s]+/).map(btCleanKey).filter(Boolean);if(!parts.length)return'';let key=parts.pop();const mods=parts.map(m=>m==='control'?'ctrl':((m==='cmd'||m==='meta'||m==='win')?'windows':m)).filter(m=>['ctrl','alt','shift','windows'].includes(m));return mods.join('')+key;}"
        "const btTextMap={' ':'space','\\t':'tab','\\n':'enter','.':'period',',':'comma','-':'minus','_':'shiftminus','/':'slash','?':'shiftslash','=':'equal','+':'shiftequal',';':'semicolon',':':'shiftsemicolon','`':'grave','~':'shiftgrave','[':'leftbracket',']':'rightbracket','\\\\':'backslash','|':'shiftbackslash','!':'shift1','@':'shift2','#':'shift3','$':'shift4','%':'shift5','^':'shift6','&':'shift7','*':'shift8','(':'shift9',')':'shift0'};"
        "function btCharCode(ch){if(/[A-Z]/.test(ch))return'shift'+ch.toLowerCase();if(/[a-z]/.test(ch))return ch;if(/[0-9]/.test(ch))return'number'+ch;return btTextMap[ch]||'';}"
        "function btAddText(text,steps,notes,lineNo){text=String(text||'');if(text)steps.push({kind:'text',text:text,line:lineNo});else notes.push('line '+lineNo+': empty text');}"
        "function btParseScript(){const steps=[],notes=[],raw=$('btScript')?.value||'';raw.replace(/\\r/g,'').split('\\n').forEach((line,i)=>{const n=i+1,clean=line.trim();if(!clean||clean.startsWith('#')||clean.startsWith('//'))return;const m=clean.match(/^([^\\s]+)\\s*(.*)$/),op=(m?m[1]:clean).toUpperCase(),arg=m?(m[2]||''):'';if(op==='WAIT'||op==='SLEEP'){let ms=/s$/i.test(arg.trim())?parseFloat(arg)*1000:parseInt(arg,10);if(!Number.isFinite(ms)||ms<0)notes.push('line '+n+': invalid wait');else steps.push({kind:'wait',ms:Math.min(10000,Math.max(0,ms)),line:n});}else if(op==='TEXT'||op==='TYPE'){btAddText(arg,steps,notes,n);}else if(op==='KEY'||op==='SEND'||op==='PRESS'){const c=btCleanKey(arg);if(c)steps.push({kind:'key',code:c,line:n});else notes.push('line '+n+': missing key name');}else if(op==='COMBO'||op==='HOTKEY'){const c=btComboCode(arg);if(c)steps.push({kind:'key',code:c,line:n});else notes.push('line '+n+': missing combo');}else{const c=btCleanKey(clean);if(c)steps.push({kind:'key',code:c,line:n});else notes.push('line '+n+': unsupported line');}});return{steps:steps,notes:notes};}"
        "function btPreviewScript(){const p=$('btScriptPreview'),r=btParseScript(),shown=r.steps.slice(0,160).map((s,i)=>String(i+1).padStart(3,' ')+'. '+(s.kind==='wait'?'WAIT '+s.ms+' ms':(s.kind==='text'?'TEXT '+JSON.stringify(s.text):'KEY '+s.code)));const more=r.steps.length>shown.length?'\\n... '+(r.steps.length-shown.length)+' more steps':'';if(p)p.textContent=(r.steps.length?shown.join('\\n')+more:'No script steps found.')+(r.notes.length?'\\n\\nNotes:\\n'+r.notes.join('\\n'):'');return r;}"
        "let btScriptStop=false,btScriptRunning=false;function btScriptButtons(on){btScriptRunning=on;['btScriptRun','btScriptPreviewBtn'].forEach(id=>{const e=$(id);if(e)e.disabled=on;});}"
        "async function btRunScript(){if(btScriptRunning)return;const r=btPreviewScript(),gap=btDelay(),chunkSize=24,releaseAll='hex:A1010000000000000000';if(!r.steps.length){btAppend('script has no steps');return;}btScriptStop=false;btScriptButtons(true);let sent=0,buf=[];await btRuntimeStatus();async function sendKeyChunk(keys,label){if(!keys.length)return;const input=$('btCode');if(input)input.value=keys.join('\\n');btAppend(label+': '+keys.length+' keys, '+gap+' ms after release');const j=await btPost('reportseq',{code:keys.join('\\n'),gapMs:String(gap)},true);sent+=keys.length;const tail=String(j.responseRaw||'').trim();btAppend('key chunk ok: '+tail.slice(0,180));await btSleep(25);}async function flush(){if(!buf.length)return;const keys=buf.slice();buf=[];await sendKeyChunk(keys,'send key chunk');}async function sendTextFallback(text){let keys=[],skipped=0;for(const ch of Array.from(text)){const c=btCharCode(ch);if(c)keys.push(c);else skipped++;if(keys.length>=chunkSize){await sendKeyChunk(keys,'fallback text chunk');keys=[];}}if(keys.length)await sendKeyChunk(keys,'fallback text chunk');if(skipped)btAppend('fallback skipped '+skipped+' unsupported text chars');}async function sendText(text){await flush();btAppend('send text: '+text.length+' chars through keyboard FIFO');try{const j=await postJson('/api/bt-text',{text:text});sent+=text.length;btAppend('text ok: '+(j.bytes||text.length)+' bytes');await btSleep(gap);}catch(e){btAppend('FIFO text unavailable, using paired HID reports: '+(e.message||e));await sendTextFallback(text);}}btAppend('script start: '+r.steps.length+' steps, '+gap+' ms post-step gap');try{await btPost('report',{code:releaseAll,gapMs:String(gap)},true);for(const step of r.steps){if(btScriptStop){await flush();btAppend('script stopped after '+sent+' units');break;}if(step.kind==='wait'){await flush();btAppend('wait '+step.ms+' ms');await btSleep(step.ms);continue;}if(step.kind==='text'){await sendText(step.text);continue;}buf.push(step.code);if(buf.length>=chunkSize)await flush();}if(!btScriptStop){await flush();btAppend('script complete: '+sent+' units');}}catch(e){btAppend('script failed: '+(e.message||e));}finally{try{await btPost('report',{code:releaseAll,gapMs:String(gap)},true);btAppend('release all sent');}catch(e){}btScriptButtons(false);btRuntimeStatus();}}"
        "async function btSendTextBlock(){const el=$('btTextBlock'),text=el?el.value:'';if(!text){btAppend('text box is empty');return;}const send=$('btTextSend');if(send)send.disabled=true;try{btAppend('sending text block: '+text.length+' chars');const j=await postJson('/api/bt-text',{text:text});btAppend('text block sent: '+(j.bytes||text.length)+' bytes');await btRuntimeStatus();}catch(e){btAppend('text block failed: '+(e.message||e));}finally{if(send)send.disabled=false;}}"
        "const btPairOn=$('btPairingOn');if(btPairOn)btPairOn.addEventListener('click',()=>btPost('pairing_on'));const btPairOff=$('btPairingOff');if(btPairOff)btPairOff.addEventListener('click',()=>btPost('pairing_off'));const btAdapter=$('btAdapterStatus');if(btAdapter)btAdapter.addEventListener('click',async()=>{await btPost('adapter_status');await btRuntimeStatus();});const btRuntime=$('btRuntimeRefresh');if(btRuntime)btRuntime.addEventListener('click',btRefreshStatus);const btClassic=$('btClassicScan');if(btClassic)btClassic.addEventListener('click',()=>btPost('classic_scan'));const btScan=$('btScan');if(btScan)btScan.addEventListener('click',()=>btPost('scan'));const btStatus=$('btStatus');if(btStatus)btStatus.addEventListener('click',btRefreshStatus);const btConnect=$('btConnect');if(btConnect)btConnect.addEventListener('click',()=>btPost('connect'));const btDisconnect=$('btDisconnect');if(btDisconnect)btDisconnect.addEventListener('click',()=>btPost('disconnect'));const btRelease=$('btReleaseAll');if(btRelease)btRelease.addEventListener('click',()=>btPost('report',{code:'hex:A1010000000000000000',gapMs:String(btDelay())}));const btEnter=$('btEnterTest');if(btEnter)btEnter.addEventListener('click',()=>sendBtKey('enter'));const btPrev=$('btScriptPreviewBtn');if(btPrev)btPrev.addEventListener('click',btPreviewScript);const btRun=$('btScriptRun');if(btRun)btRun.addEventListener('click',btRunScript);const btStop=$('btScriptStop');if(btStop)btStop.addEventListener('click',()=>{btScriptStop=true;btAppend('stop requested');});"
        "const btTextSend=$('btTextSend');if(btTextSend)btTextSend.addEventListener('click',btSendTextBlock);const btTextClear=$('btTextClear');if(btTextClear)btTextClear.addEventListener('click',()=>{const el=$('btTextBlock');if(el)el.value='';});"
        "const KB_MODS={lctrl:'ctrl',rctrl:'ctrl',lshift:'shift',rshift:'shift',lalt:'alt',ralt:'alt',lwin:'win',rwin:'win'};"
        "const kbMods={ctrl:false,shift:false,alt:false,win:false};"
        "function kbModFlash(m,on){['l'+m,'r'+m].forEach(id=>document.querySelectorAll('[data-kb=\"'+id+'\"]').forEach(b=>b.classList.toggle('kb-on',on)));}"
        "function kbToggleMod(code){const m=KB_MODS[code];kbMods[m]=!kbMods[m];kbModFlash(m,kbMods[m]);}"
        "function kbClearMods(){Object.keys(kbMods).forEach(m=>{if(kbMods[m]){kbMods[m]=false;kbModFlash(m,false);}});}"
        "function kbBuildCode(base){let p='';if(kbMods.ctrl)p+='ctrl';if(kbMods.shift)p+='shift';if(kbMods.alt)p+='alt';if(kbMods.win)p+='win';return p+base;}"
        "const RELEASE_ALL='hex:A1010000000000000000';"
        "function kbTextChar(base,mods){if(mods.ctrl||mods.alt||mods.win)return '';const sh=!!mods.shift;if(/^[a-z]$/.test(base))return sh?base.toUpperCase():base;if(base==='space')return ' ';const nums={number1:['1','!'],number2:['2','@'],number3:['3','#'],number4:['4','$'],number5:['5','%'],number6:['6','^'],number7:['7','&'],number8:['8','*'],number9:['9','('],number0:['0',')']};if(nums[base])return nums[base][sh?1:0];const p={minus:['-','_'],equal:['=','+'],leftbracket:['[','{'],rightbracket:[']','}'],backslash:['\\\\','|'],semicolon:[';',':'],apostrophe:[\"'\",'\\\"'],grave:['`','~'],comma:[',','<'],period:['.','>'],slash:['/','?']};return p[base]?p[base][sh?1:0]:'';}"
        "function sendBtKey(code){if(!code)return;if(KB_MODS[code]){kbToggleMod(code);return;}const mods={ctrl:kbMods.ctrl,shift:kbMods.shift,alt:kbMods.alt,win:kbMods.win},full=kbBuildCode(code),text=kbTextChar(code,mods);kbClearMods();const btn=document.querySelector('[data-kb=\"'+code+'\"]');if(btn){btn.classList.add('kb-on');setTimeout(()=>btn.classList.remove('kb-on'),120);}if(text){postJson('/api/bt-text',{text:text}).catch(e=>btPost('report',{code:full,gapMs:'80'},true).catch(()=>btAppend('key: '+(e.message||e))));return;}btPost('report',{code:full,gapMs:'80'},true).catch(e=>btAppend('key: '+(e.message||e)));}"
        "let kbLastSend=0;document.querySelectorAll('[data-kb]').forEach(btn=>{btn.addEventListener('touchstart',e=>{e.preventDefault();const now=Date.now();if(now-kbLastSend<200)return;kbLastSend=now;sendBtKey(btn.dataset.kb);},{passive:false});btn.addEventListener('mousedown',e=>{e.preventDefault();const now=Date.now();if(now-kbLastSend<200)return;kbLastSend=now;sendBtKey(btn.dataset.kb);});});"
        "const shiftSym={'!':'number1','@':'number2','#':'number3','$':'number4','%':'number5','^':'number6','&':'number7','*':'number8','(':'number9',')':'number0','_':'minus','+':'equal','{':'leftbracket','}':'rightbracket','|':'backslash',':':'semicolon','~':'grave','<':'comma','>':'period','?':'slash'};"
        "const keyNameMap={'ArrowUp':'up','ArrowDown':'down','ArrowLeft':'left','ArrowRight':'right','Enter':'enter','Backspace':'backspace','Tab':'tab','Escape':'escape','Delete':'delete','Home':'home','End':'end','PageUp':'pageup','PageDown':'pagedown','CapsLock':'capslock','-':'minus','=':'equal','[':'leftbracket',']':'rightbracket',';':'semicolon','`':'grave',',':'comma','.':'period','/':'slash',' ':'space'};"
        "function domKeyToCode(e){const k=e.key;if(['Control','Shift','Alt','Meta','OS','Dead'].includes(k))return '';let base='';if(k.length===1&&/^[a-z]$/i.test(k))base=k.toLowerCase();else if(k.length===1&&/^[0-9]$/.test(k))base='number'+k;else if(k.charCodeAt(0)===39)base='apostrophe';else if(k.charCodeAt(0)===92)base='backslash';else if(k.charCodeAt(0)===34)base='apostrophe';else if(keyNameMap[k])base=keyNameMap[k];else if(shiftSym[k])base=shiftSym[k];else if(/^F([1-9]|1[0-2])$/.test(k))base=k.toLowerCase();if(!base)return '';let mods='';if(e.ctrlKey)mods+='ctrl';if(e.shiftKey&&!shiftSym[k]&&!/^[A-Z]$/.test(k))mods+='shift';if(e.altKey)mods+='alt';if(e.metaKey)mods+='win';if(/^[A-Z]$/.test(k))mods+='shift';return mods+base;}"
        "let btFwdActive=false;const btFwdToggle=$('btFwdToggle');if(btFwdToggle){btFwdToggle.addEventListener('click',()=>{btFwdActive=!btFwdActive;btFwdToggle.textContent=btFwdActive?'⌨ Stop forwarding':'⌨ Forward my keyboard';btFwdToggle.classList.toggle('danger',btFwdActive);btFwdToggle.classList.toggle('secondary',!btFwdActive);btAppend(btFwdActive?'keyboard forwarding on':'keyboard forwarding off');});}"
        "document.addEventListener('keydown',e=>{if(!btFwdActive)return;if(e.repeat)return;const code=domKeyToCode(e);if(!code)return;e.preventDefault();const btn=document.querySelector('[data-kb=\"'+code.replace(/^(ctrl|shift|alt|win)+/,'')+'\"]');if(btn){btn.classList.add('kb-on');setTimeout(()=>btn.classList.remove('kb-on'),120);}if(!e.ctrlKey&&!e.altKey&&!e.metaKey&&e.key&&e.key.length===1){postJson('/api/bt-text',{text:e.key}).catch(err=>btPost('report',{code:code,gapMs:'60'},true).catch(()=>btAppend('fwd: '+(err.message||err))));return;}btPost('report',{code:code,gapMs:'60'},true).catch(e=>btAppend('fwd: '+(e.message||e)));});"
        "btRefreshStatus();"
        "const LAB_AUTO_DEVICE='__auto_lab__';const lab={queue:[],index:[],cursor:0,key:'',running:false,stop:false,imported:false,runId:'',streaming:false,seenCodes:new Set(),dupes:0};"
        "function labStatus(t){const s=$('labStatus');if(s)s.textContent=t||'';}function labSleep(ms){return new Promise(r=>setTimeout(r,ms));}"
        "function labNum(id,def,min,max){let v=parseInt($(id)?.value||def,10);if(!Number.isFinite(v))v=def;v=Math.max(min,Math.min(max,v));const e=$(id);if(e)e.value=String(v);return v;}"
        "function labLog(t){const l=$('labLog');if(!l)return;l.textContent=(t?new Date().toLocaleTimeString()+'  '+t+'\\n':'')+l.textContent.slice(0,5000);}"
        "function labMeter(done,total){const m=$('labMeter');if(m)m.style.width=(total?Math.round(done*100/total):0)+'%';}"
        "function labSelectDevice(id,name){['labDevice','irdbDevice','wizardDevice','verifyDevice'].forEach(selId=>{const s=$(selId);if(!s)return;if(!Array.from(s.options).some(o=>o.value===id)){const o=document.createElement('option');o.value=id;o.textContent=(name||'Temporary IR Test')+' ('+id+')';s.append(o);}s.value=id;});populateVerifyCommands();}"
        "async function labResolveDevice(){const sel=$('labDevice');let id=sel?sel.value:'';if(id&&id!==LAB_AUTO_DEVICE)return id;labStatus('preparing temporary test device...');const j=await postJson('/api/ir-lab-target',{});labSelectDevice(j.deviceId,j.name);await loadWizardInventory();labLog((j.created?'created ':'using ')+(j.name||'Temporary IR Test')+' '+j.deviceId);return j.deviceId;}"
        "function labTerms(id){return String($(id)?.value||'').split(',').map(x=>normText(x)).filter(Boolean);}function labMatchName(name){const toks=labTerms('labCommandFilter');if(!toks.length)return true;const n=normText(name);return toks.some(t=>n.includes(t));}"
        "function labSummaryText(){const s=$('labSummary');if(!s)return;const checked=document.querySelectorAll('#labQueue input.labPick:checked').length,total=lab.queue.length,stored=lab.queue.filter(x=>x.stored).length,raw=lab.queue.filter(x=>x.raw).length,dupes=lab.dupes||0;s.textContent=checked+' selected / '+total+' queued / '+stored+' saved / '+raw+' timing'+(dupes?' / '+dupes+' duplicate codes skipped':'');}"
        "function labKey(){return [$('labSource')?.value||'all',$('labPathFilter')?.value||'',$('labCommandFilter')?.value||'',$('labRcPath')?.value||''].join('|');}"
        "function labSourceList(){const s=$('labSource')?.value||'all';if(s==='all')return['irdb','flipper','lirc','smartir'];return(['irdb','flipper','lirc','smartir'].includes(s))?[s]:[];}"
        "function labPathTitle(path){const p=String(path||'').replace(/\\.(csv|ir|json|conf|lircd|lirc|girr|xml|irc)$/i,'').split('/').filter(Boolean);return p.slice(-3).join(' / ')||path;}"
        "function labRenderCandidates(rows){const box=$('labCandidates');if(!box)return;box.replaceChildren();if(!rows.length){box.classList.add('hidden');return;}rows.slice(0,300).forEach(r=>{const b=document.createElement('button');b.type='button';b.className='match';b.innerHTML='<strong>'+escHtml(sourceLabel(r.source))+'</strong> '+escHtml(labPathTitle(r.path))+'<div class=\"queue-meta\">score '+Math.round(r.score||0)+' - '+escHtml(r.path)+'</div>';b.addEventListener('click',()=>{const src=$('labSource'),q=$('labPathFilter');if(src)src.value=r.source;if(q)q.value=r.path;lab.key=labKey();lab.index=[{source:r.source,path:r.path,score:r.score||1,man:r.man||'',model:r.model||''}];lab.cursor=0;labLog('selected '+sourceLabel(r.source)+' '+r.path);labStatus('selected file; click Load commands');});box.append(b);});box.classList.remove('hidden');}"
        "async function labFindCandidates(){try{const src=$('labSource')?.value||'all',q=($('labPathFilter')?.value||'').trim();labStatus('searching device files...');labLog('device search '+(q?JSON.stringify(q):'all files')+' in '+src);let rows=[];const sourceNames=labSourceList();if(sourceNames.length){const files=(await loadIrdSources(sourceNames,labLog)).map(r=>({...r,title:labPathTitle(r.path)})),ranked=q?rankIrdEntries(files,q):files.map(r=>({...r,score:1}));rows=rows.concat(ranked);labLog((q&&ranked.fallback?'no exact local match; broadened to manufacturer/category. ':'')+'loaded local indexes: '+sourceBreakdown(ranked));}if(q&&(src==='all'||src==='remotecentral')){try{const rr=await remoteCentralEntries(q);rows=rows.concat(rr);labLog('RemoteCentral candidates: '+rr.length);}catch(e){labLog('RemoteCentral search skipped: '+(e.message||e));}}rows=dedupeIrdEntries(rows).sort((a,b)=>(b.score||0)-(a.score||0)||String(a.path).length-String(b.path).length);labRenderCandidates(rows);if(rows.length){labStatus((q&&rows.some(r=>r.score&&r.score<60)?'showing likely ':'found ')+rows.length+' possible device files'+(rows.dupes?' after '+rows.dupes+' duplicate paths skipped':'')+' ('+sourceBreakdown(rows)+')');labLog('showing first '+Math.min(rows.length,300)+' candidates');}else labStatus(q?'no matching device files found':'no database files loaded');}catch(e){labStatus('device search failed: '+(e.message||e));labLog('device search failed: '+(e.message||e));}}"
        "function labUniqueName(base){base=safeImportName(base);let name=base,n=2,seen=new Set(lab.queue.map(x=>x.name));while(seen.has(name)){name=(base+' '+n++).slice(0,96);}return name;}function labCodeFingerprint(r){const raw=String(r&&r.raw||'').replace(/\\s+/g,'').toLowerCase(),key=String(r&&r.keycode||'').replace(/\\s+/g,'').toLowerCase();return raw?'raw:'+raw:(key?'key:'+key:'');}function labResetSeen(){lab.seenCodes=new Set();lab.dupes=0;}function labPrimeSeen(){if(!lab.seenCodes)lab.seenCodes=new Set();lab.queue.forEach(x=>{const fp=labCodeFingerprint(x);if(fp)lab.seenCodes.add(fp);});}"
        "function labSelected(){return Array.from(document.querySelectorAll('#labQueue input.labPick:checked')).map(cb=>lab.queue[Number(cb.dataset.i)]).filter(Boolean);}"
        "function labPayloadLines(rows){return (rows||labSelected()).filter(r=>!r.stored&&(r.keycode||r.raw)).map(r=>r.raw?r.name+'|raw|'+r.raw:r.name+'|'+r.keycode);}function labPayload(rows){return labPayloadLines(rows).join('\\n');}"
        "function labRender(){const box=$('labQueue');if(!box)return;box.replaceChildren();if(!lab.queue.length){const d=document.createElement('div');d.className='muted mini';d.textContent='No commands queued.';box.append(d);labMeter(0,1);labSummaryText();return;}lab.queue.forEach((r,i)=>{const row=document.createElement('label'),cb=document.createElement('input'),main=document.createElement('div'),tag=document.createElement('span');row.className='queue-row';cb.className='labPick';cb.type='checkbox';cb.checked=r.checked!==false;cb.dataset.i=i;cb.addEventListener('change',()=>{r.checked=cb.checked;labSummaryText();});const strong=document.createElement('strong'),meta=document.createElement('div');strong.textContent=r.name;meta.className='queue-meta';meta.textContent=(r.stored?'Saved':'Queued')+' / '+sourceLabel(r.source||'irdb')+' / '+(r.meta||r.path||'');tag.className='badge';tag.textContent=r.raw?'timing':(r.stored?'saved':'code');main.append(strong,meta);row.append(cb,main,tag);box.append(row);});labMeter(lab.queue.length,labNum('labMaxCommands',900,1,2048));labSummaryText();}"
        "function labAddRows(rows,source,path){const max=labNum('labMaxCommands',900,1,2048);let added=0;labPrimeSeen();for(const r of rows){if(lab.queue.length>=max)break;if(!(r.keycode||r.raw)||!labMatchName(r.name))continue;const codeFp=labCodeFingerprint(r);if(!codeFp)continue;if(lab.seenCodes.has(codeFp)){lab.dupes=(lab.dupes||0)+1;continue;}const src=r.source||source,pth=r.path||path;lab.seenCodes.add(codeFp);lab.queue.push({source:src,path:pth,name:labUniqueName(r.name),meta:r.meta||'',keycode:r.keycode||'',raw:r.raw||'',stored:false,checked:true});added++;}lab.imported=false;labRender();return added;}"
        "async function labFetchEntry(e){if(e.source==='remotecentral'){const html=await rcFetch(e.path);return parseIrText(html,'remotecentral',e.path).map(r=>({...r,source:'remotecentral',path:e.path}));}let url=e.path.replace(/^\\//,'');if(e.source==='flipper')url=FLIPPER_BASE+url;else if(e.source==='lirc')url=LIRC_BASE+url;else if(e.source==='smartir')url=SMARTIR_BASE+url;else url=IRDB_BASE+url.replace(/^codes\\//,'');const r=await fetch(url);if(!r.ok)throw new Error('http '+r.status);const text=await r.text();return parseIrText(text,e.source,e.path).map(r=>({...r,source:e.source,path:e.path}));}"
        "async function labEnsureIndex(){const key=labKey();if(key===lab.key&&lab.index.length)return;lab.key=key;lab.cursor=0;lab.index=[];const src=$('labSource')?.value||'all',q=($('labPathFilter')?.value||'').trim(),rc=($('labRcPath')?.value||'').trim();let rows=[];if(src==='remotecentral'&&rc){lab.index=[{source:'remotecentral',path:rc,score:1}];labLog('using direct RemoteCentral path '+rc);return;}const sourceNames=labSourceList();if(sourceNames.length){const files=(await loadIrdSources(sourceNames,labLog)).map(r=>({...r,title:labPathTitle(r.path)})),ranked=q?rankIrdEntries(files,q):files.map(r=>({...r,score:1}));rows=rows.concat(ranked);labLog((q&&ranked.fallback?'no exact local match; broadened to manufacturer/category. ':'')+'matched local indexes: '+sourceBreakdown(ranked));}if(q&&(src==='all'||src==='remotecentral')){try{const rr=await remoteCentralEntries(q);rows=rows.concat(rr);labLog('RemoteCentral candidates: '+rr.length);}catch(e){labLog('RemoteCentral search skipped: '+(e.message||e));}}rows=dedupeIrdEntries(rows).sort((a,b)=>(b.score||0)-(a.score||0)||String(a.path).length-String(b.path).length);lab.index=rows;if(rows.dupes)labLog('skipped '+rows.dupes+' duplicate candidate paths');labLog('search index ready: '+rows.length+' files ('+sourceBreakdown(rows)+')');}"
        "async function labScanBatch(){try{const maxFiles=labNum('labMaxFiles',600,1,5000),pause=labNum('labFetchDelay',0,0,3000),maxCmd=labNum('labMaxCommands',900,1,2048),workers=labNum('labWorkers',14,1,24),before=lab.queue.length,beforeDupes=lab.dupes||0;labStatus('loading search index...');await labEnsureIndex();if(lab.cursor>=lab.index.length){labStatus('end of matching library files');return;}const state={files:0,rows:0,supported:0,added:0};async function worker(){while(lab.cursor<lab.index.length&&state.files<maxFiles&&lab.queue.length<maxCmd){const e=lab.index[lab.cursor++],n=++state.files;labStatus('fetching '+n+' / '+maxFiles+' with '+workers+' workers - '+e.path);try{const rows=await labFetchEntry(e);state.rows+=rows.length;state.supported+=rows.filter(x=>x.keycode||x.raw).length;state.added+=labAddRows(rows,e.source,e.path);}catch(err){labLog('skip '+e.path+': '+(err.message||err));}labMeter(lab.cursor,lab.index.length);if(pause)await labSleep(pause);}}await Promise.all(Array.from({length:workers},worker));const dupes=(lab.dupes||0)-beforeDupes,unsupported=Math.max(0,state.rows-state.supported);labStatus('queued '+(lab.queue.length-before)+' new commands'+(dupes?'; skipped '+dupes+' duplicate codes':'')+' from '+state.files+' files; cursor '+lab.cursor+' / '+lab.index.length);labLog('loaded '+state.files+' files, parsed '+state.rows+' commands, '+state.supported+' supported, '+unsupported+' unsupported, '+state.added+' queued');}catch(e){labStatus(e.message||String(e));labLog('load failed: '+(e.message||e));}}"
        "async function labUseStored(){if(!wizardInventory)await loadWizardInventory();const devId=await labResolveDevice(),dev=(wizardInventory&&wizardInventory.devices||[]).find(d=>d.id===devId),cmds=await loadDeviceCommands(devId);lab.queue=[];labResetSeen();cmds.forEach(c=>{if(!labMatchName(c.name))return;const row={source:'stored',stored:true,name:c.name,meta:'saved on '+((dev&&dev.name)||devId),keycode:c.keycode||'',raw:''},fp=labCodeFingerprint(row);if(fp&&lab.seenCodes.has(fp)){lab.dupes++;return;}if(fp)lab.seenCodes.add(fp);lab.queue.push(row);});lab.imported=true;labRender();labStatus('loaded '+lab.queue.length+' saved matching commands'+(lab.dupes?' and skipped '+lab.dupes+' duplicate codes':''));}"
        "async function labImportQueue(rowsArg){const rows=rowsArg||labSelected(),lines=labPayloadLines(rows),dev=await labResolveDevice();if(!lines.length){lab.imported=true;labStatus('selected commands are already saved');return true;}labStatus('saving '+lines.length+' commands...');const limit=420000;let part=[],size=0,done=0,last='';async function flush(){if(!part.length)return;let j;try{j=await postJson('/api/irdb-import',{deviceId:dev,payload:part.join('\\n')});}catch(e){if(!/No supported new|All submitted names already exist/i.test(e.message||''))throw e;j={message:'No new commands were saved; using existing saved names.'};}done+=part.length;last=j.message||last;labLog((j.message||'saved')+' ('+done+' / '+lines.length+')');part=[];size=0;}for(const line of lines){const n=line.length+1;if(part.length&&size+n>limit)await flush();part.push(line);size+=n;}await flush();lab.imported=true;labStatus(last||'save complete');await labSleep(1000);await loadWizardInventory();const saved=await loadDeviceCommands(dev),names=new Set(saved.map(c=>c.name));rows.forEach(r=>{if(names.has(r.name))r.stored=true;});labLog('verified '+names.size+' saved commands on '+dev);labRender();return true;}"
        "async function labClearLabTarget(dev){try{const j=await postJson('/api/ir-lab-clear',{deviceId:dev});labLog(j.message||'temporary device cleared');await labSleep(700);await loadWizardInventory();lab.queue.forEach(r=>{r.stored=false;});lab.imported=false;labRender();return true;}catch(e){labLog('temporary device clear failed: '+(e.message||e));return false;}}"
        "async function labCancelRun(){const id=lab.runId;if(!id)return;try{await postJson('/api/ir-cancel',{runId:id});labLog('cancel sent for '+id);}catch(e){labLog('cancel failed: '+(e.message||e));}}"
        "function labServerChunk(requested,delay){const maxHold=4000,byTime=Math.max(1,Math.floor(maxHold/Math.max(40,delay)));return Math.max(1,Math.min(requested,byTime,1024));}"
        "async function labRunRows(rows,dev,dry,delay,requestedChunk,offset,total){const chunk=labServerChunk(requestedChunk,delay);let done=0;labLog('run '+lab.runId+' using hub chunk '+chunk+' (requested '+requestedChunk+')');for(let i=0;i<rows.length;i+=chunk){if(lab.stop){labStatus('stopped after '+(offset+done)+' commands');break;}const slice=rows.slice(i,i+chunk),label=(dry?'dry-running ':'sending ')+(i+1)+'-'+(i+slice.length)+' / '+rows.length;labStatus((total&&total>rows.length?('stream '+(offset+done)+' sent, '+label):label));const j=await postJson('/api/ir-batch-send',{deviceId:dev,commands:slice.map(r=>r.name).join('\\n'),delayMs:delay,dryRun:dry?'1':'0',runId:lab.runId});done+=j.sent||0;labMeter(total?Math.min(offset+done,total):done,total||rows.length);const failText=j.failed?(', '+j.failed+' failed'):'';labLog((dry?'dry run ':'batch sent ')+(j.sent||0)+' commands'+failText+' in '+(j.elapsedMs||0)+' ms; last '+String(j.lastReply||'').slice(0,120));if(j.canceled){lab.stop=true;labStatus('stopped after '+(offset+done)+' commands');break;}}return done;}"
        "async function labRunQueue(){if(lab.running)return;const rows=labSelected(),dry=$('labDryRun')?.checked,delay=labNum('labSendDelay',80,40,10000),requestedChunk=labNum('labBatchSize',100,1,1024);if(!rows.length){labStatus('select at least one command');return;}try{const dev=await labResolveDevice();if(!dry&&rows.some(r=>!r.stored))await labImportQueue(rows);lab.running=true;lab.stop=false;lab.runId='run_'+Date.now().toString(36)+'_'+Math.random().toString(36).slice(2,8);const ready=dry?rows:rows.filter(r=>r.stored);const done=await labRunRows(ready,dev,dry,delay,requestedChunk,0,ready.length);if(!lab.stop)labStatus((dry?'dry run complete: ':'send complete: ')+done+' commands');labMeter(done,ready.length);}catch(e){labStatus('send failed: '+(e.message||e));}finally{lab.running=false;lab.runId='';}}"
        "function labSetFilter(text,msg){const e=$('labCommandFilter');if(e)e.value=text;lab.index=[];lab.cursor=0;lab.key='';labStatus(msg||'filter updated');}"
        "const labOff=$('labOffFilter');if(labOff)labOff.addEventListener('click',()=>labSetFilter('off, power off, poweroff, standby, shutdown','off-oriented filter loaded'));const labPower=$('labPowerFilter');if(labPower)labPower.addEventListener('click',()=>labSetFilter('power, toggle, on, off, standby','power filter loaded'));const labVol=$('labVolumeFilter');if(labVol)labVol.addEventListener('click',()=>labSetFilter('volume, mute, vol up, vol down','volume filter loaded'));const labInput=$('labInputFilter');if(labInput)labInput.addEventListener('click',()=>labSetFilter('input, hdmi, source, aux, optical, bluetooth','input filter loaded'));const labClearFilter=$('labClearFilter');if(labClearFilter)labClearFilter.addEventListener('click',()=>labSetFilter('','filter cleared'));"
        "const labCandidatesBtn=$('labCandidatesBtn');if(labCandidatesBtn)labCandidatesBtn.addEventListener('click',labFindCandidates);const labScan=$('labScan');if(labScan)labScan.addEventListener('click',labScanBatch);const labStored=$('labStored');if(labStored)labStored.addEventListener('click',labUseStored);const labClear=$('labClear');if(labClear)labClear.addEventListener('click',()=>{lab.queue=[];lab.index=[];lab.cursor=0;lab.key='';labResetSeen();lab.imported=false;labRender();labStatus('queue cleared');});const labImport=$('labImport');if(labImport)labImport.addEventListener('click',()=>labImportQueue().catch(e=>labStatus('import failed: '+(e.message||e))));const labRun=$('labRun');if(labRun)labRun.addEventListener('click',labRunQueue);const labStop=$('labStop');if(labStop)labStop.addEventListener('click',()=>{lab.stop=true;labStatus('stop requested');labCancelRun();});const labSelectAll=$('labSelectAll');if(labSelectAll)labSelectAll.addEventListener('click',()=>{lab.queue.forEach(r=>r.checked=true);labRender();});const labSelectNone=$('labSelectNone');if(labSelectNone)labSelectNone.addEventListener('click',()=>{lab.queue.forEach(r=>r.checked=false);labRender();});const labDropUnchecked=$('labDropUnchecked');if(labDropUnchecked)labDropUnchecked.addEventListener('click',()=>{lab.queue=lab.queue.filter(r=>r.checked!==false);labRender();});['labSource','labPathFilter','labCommandFilter','labRcPath'].forEach(id=>{const e=$(id);if(e)e.addEventListener('change',()=>{lab.index=[];lab.cursor=0;lab.key='';});});labRender();"
        "const irdbForm=$('irdbImportForm');if(irdbForm){irdbForm.addEventListener('submit',e=>{updateIrdPayload();const payload=$('irdbPayload')?.value||'';const reason=irdbImportBlockReasonFromDom();if(reason){e.preventDefault();irdbStatus(reason);irdbLog('import blocked: '+reason);return;}irdbLog('submitting '+payload.split('\\n').filter(Boolean).length+' selected commands');});}"
        "</script>",
        f);
    fputs("<script src='/assets/activity-ui.js'></script></div></main></body></html>", f);
}

static void status_panel(FILE *f, const struct mqtt_config *mqtt) {
    char uptime[128], version[128], ifconfig[2048], activity[1024];
    char uptime_label[80], inventory_label[80];
    char hub_id[64];
    int hub_id_ok;
    int mqtt_up = tcp_established(mqtt->host, mqtt->port);
    int device_count = -1, command_count = 0;
    int cloud_blocked = load_cloud_blocker();
    read_text("/proc/uptime", uptime, sizeof(uptime));
    read_text("/etc/version", version, sizeof(version));
    chomp(uptime);
    chomp(version);
    {
        long seconds = atol(uptime);
        long days = seconds / 86400;
        long hours = (seconds % 86400) / 3600;
        long minutes = (seconds % 3600) / 60;
        if (days > 0) snprintf(uptime_label, sizeof(uptime_label), "%ldd %ldh %ldm", days, hours, minutes);
        else snprintf(uptime_label, sizeof(uptime_label), "%ldh %ldm", hours, minutes);
    }
    hub_id_ok = load_hub_id(hub_id, sizeof(hub_id));
    run_cmd("ifconfig ath0 2>/dev/null", ifconfig, sizeof(ifconfig));
    if (scan_ir_resource_stats(&device_count, &command_count, NULL, NULL) != 0) {
        device_count = -1;
        command_count = 0;
    }
    if (device_count < 0) snprintf(inventory_label, sizeof(inventory_label), "unknown");
    else snprintf(inventory_label, sizeof(inventory_label), "%d devices", device_count);
    {
        char esc_id[128], cmd[384];
        if (hub_id_ok) {
            shell_escape_single(hub_id, esc_id, sizeof(esc_id));
            snprintf(cmd, sizeof(cmd), "/data/codex/bin/codex_hbus '%s' harmony.engine?getCurrentActivity '{}' 2>/dev/null", esc_id);
            run_cmd(cmd, activity, sizeof(activity));
        } else {
            activity[0] = '\0';
        }
    }
    fprintf(f, "<section id='view-overview' data-view='overview' class='section active'><div class='section-head'><div><h2>Dashboard</h2><div class='section-lead'>Check hub health, saved devices, and service status before changing settings.</div></div></div>");
    fprintf(f, "<div class='cards dashboard-cards'>");
    fprintf(f, "<div class='stat'><div class='label'>Firmware</div><div class='value'>"); html(f, version[0] ? version : "unknown"); fprintf(f, "</div></div>");
    fprintf(f, "<div class='stat'><div class='label'>Uptime</div><div class='value'>"); html(f, uptime_label); fprintf(f, "</div></div>");
    fprintf(f, "<div class='stat'><div class='label'>MQTT</div><div class='value'><span class='badge %s'>%s</span></div><div class='muted mini'>%s</div></div>",
        mqtt_up ? "ok" : "bad", mqtt_up ? "connected" : "not connected", mqtt->enabled ? "bridge enabled" : "bridge disabled");
    fprintf(f, "<div class='stat'><div class='label'>IR Inventory</div><div class='value'>");
    html(f, inventory_label);
    fprintf(f, "</div><div class='muted mini'>%d commands</div></div>", command_count);
    fprintf(f, "<div class='stat'><div class='label'>Logitech cloud</div><div class='value'><span class='badge %s'>%s</span></div><div class='muted mini'>%s</div></div>",
        cloud_blocked ? "ok" : "warn",
        cloud_blocked ? "blocked" : "allowed",
        cloud_blocked ? "LAN-only egress enforced" : "cloud egress allowed");
    fprintf(f, "<div class='stat'><div class='label'>Activity API</div><div class='value'><span class='badge %s'>%s</span></div></div>",
        activity[0] ? "ok" : "warn", activity[0] ? "responding" : "quiet");
    fprintf(f, "<div class='stat'><div class='label'>Melodious</div><div class='value'><span class='badge ok'>" MELODIOUS_VERSION "</span></div><div class='muted mini'>Update with the installer from the release page.</div></div>");
    fprintf(f, "</div><div class='quick-actions'><button type='button' data-view-target='activities'><strong>Manage activities</strong><div class='muted mini'>Create scenes, route device roles and inputs, map remote buttons, then refresh the paired remote locally.</div></button><button type='button' data-view-target='control'><strong>Use a remote</strong><div class='muted mini'>Send saved buttons from the remote skin or command list.</div></button><button type='button' data-view-target='ir'><strong>Add or edit remotes</strong><div class='muted mini'>Create devices, search databases, learn buttons, and edit commands.</div></button><button type='button' data-view-target='lab'><strong>Bulk test IR codes</strong><div class='muted mini'>Search many code files, skip duplicates, then send a queue.</div></button><button type='button' data-view-target='mqtt'><strong>Set up Home Assistant</strong><div class='muted mini'>Configure MQTT topics, discovery, and state publishing.</div></button><button type='button' data-view-target='backup'><strong>Back up settings</strong><div class='muted mini'>Download a restore point before larger changes.</div></button></div><div class='grid' style='margin-top:12px'>");
    fprintf(f, "<details><summary>Network details</summary><pre>");
    html(f, ifconfig[0] ? ifconfig : "ath0 not available");
    fprintf(f, "</pre></details>");
    fprintf(f, "<details><summary>Current activity payload</summary><pre>");
    html(f, activity[0] ? activity : "no response");
    fprintf(f, "</pre></details></div>");
    fprintf(f, "</section>");
}

static void activity_panel(FILE *f) {
    fputs(
        "<section id='view-activities' data-view='activities' class='section'>"
        "<div class='section-head'><div><h2>Activities</h2>"
        "<div class='section-lead'>Build the scenes your Harmony remote runs: choose devices and inputs, assign remote buttons, start activities, and refresh paired remotes entirely on the local Hub.</div>"
        "</div><button id='activityRefresh' type='button' class='secondary'>Reload from Hub</button></div>"
        "<div class='activity-command'>"
        "<div class='activity-hero'><div><div class='activity-eyebrow'>Now running</div>"
        "<h3 id='activityCurrentName'>Waiting for Hub</h3>"
        "<div id='activityCurrentMeta' class='activity-current-meta'><span class='activity-live-dot'></span>Current state has not been read yet</div></div>"
        "<div class='activity-hero-actions'><button id='activityRefreshState' type='button'>Refresh state</button>"
        "<button id='activityPowerOff' type='button'>Power everything off</button></div></div>"
        "<div id='activityNotice' class='activity-notice' role='status' aria-live='polite'></div>"
        "<div class='activity-layout'>"
        "<aside class='panel activity-roster'><div class='activity-roster-head'><h3>Remote activity order</h3>"
        "<div class='help'>This order is written back to ActivityList and shown on compatible Harmony remotes.</div>"
        "<div class='activity-roster-actions'><button id='activityNew' type='button'>New blank</button>"
        "<button id='activitySync' type='button' class='secondary'>Refresh remote locally</button></div></div>"
        "<div id='activityList' class='activity-list'><div class='activity-list-empty'>Open Activities to load the Hub.</div></div></aside>"
        "<div class='activity-workspace'>"
        "<div id='activityEmpty' class='panel activity-empty'><div><div class='activity-empty-mark'>▶</div>"
        "<h3>Select an activity</h3><div class='muted'>Choose an activity from the ordered list, or create a blank one from the paired remote’s surface template.</div></div></div>"
        "<div id='activityEditor' class='panel activity-editor hidden'>"
        "<div class='activity-editor-head'><div><div class='activity-eyebrow' style='color:var(--accent)'>Activity editor</div>"
        "<h3 id='activityEditorTitle'>Activity</h3><div id='activityEditorMeta' class='muted mini'></div></div>"
        "<span id='activityDirty' class='activity-dirty'>Unsaved</span></div>"
        "<div class='activity-tabs' role='tablist'>"
        "<button type='button' class='activity-tab active' data-activity-tab='setup'>Devices &amp; inputs</button>"
        "<button type='button' class='activity-tab' data-activity-tab='buttons'>Remote buttons</button>"
        "<button type='button' class='activity-tab' data-activity-tab='advanced'>Advanced JSON</button></div>"
        "<div class='activity-tab-panel active' data-activity-tab-panel='setup'>"
        "<div class='activity-form-grid'><div><label for='activityName'>Activity name</label><input id='activityName' maxlength='96'></div>"
        "<div><label for='activityType'>Activity kind</label><select id='activityType'></select></div>"
        "<div><label for='activityDefaultChannel'>Default channel</label><input id='activityDefaultChannel' placeholder='Optional'></div>"
        "<div><label for='activityDefaultStation'>Default station name</label><input id='activityDefaultStation' placeholder='Optional'></div></div>"
        "<div id='activityIconField' class='activity-icon-field'></div>"
        "<div class='activity-section-title'><div><h4>Device roles and input routing</h4>"
        "<div class='help'>Roles tell Harmony which device supplies picture, volume, channels, playback, or keyboard input.</div></div>"
        "<button id='activityAddRole' type='button' class='secondary'>Add device role</button></div>"
        "<div id='activityRoleList' class='activity-role-list'></div></div>"
        "<div class='activity-tab-panel' data-activity-tab-panel='buttons'>"
        "<div class='callout'><strong>Map the paired remote per surface.</strong>Press, long-press, and double-press assignments are saved in MapList together with the activity.</div>"
        "<div class='activity-map-toolbar'><div><label for='activityMapSelect'>Remote surface</label><select id='activityMapSelect'></select></div>"
        "<div class='actions'><button id='activityClearMap' type='button' class='danger'>Clear this surface</button></div></div>"
        "<div id='activityMapSummary' class='activity-map-summary'>No map selected.</div>"
        "<datalist id='activityCommandCatalog'></datalist>"
        "<div id='activityButtonList' class='activity-button-list'></div></div>"
        "<div class='activity-tab-panel' data-activity-tab-panel='advanced'>"
        "<div class='callout'><strong>Full-fidelity editor.</strong>These objects preserve fields the guided editor does not expose, including entry/leave actions, control groups, sequence metadata, and firmware-specific values. Invalid JSON is never sent.</div>"
        "<div class='activity-raw-grid'><div><label for='activityRawActivity'>Selected Activity object</label><textarea id='activityRawActivity' spellcheck='false'></textarea></div>"
        "<div><label for='activityRawMaps'>Button maps for this Activity</label><textarea id='activityRawMaps' spellcheck='false'></textarea></div>"
        "<div class='activity-raw-functions'><label for='activityRawFunctions'>Control-group FunctionMap for this Activity</label><textarea id='activityRawFunctions' spellcheck='false'></textarea></div></div>"
        "<div class='actions'><button id='activityApplyRaw' type='button' class='secondary'>Apply JSON to working copy</button>"
        "<a class='button secondary' href='/export/activities'>Download ActivityList</a><a class='button secondary' href='/export/maps'>Download MapList</a>"
        "<a class='button secondary' href='/export/functions'>Download FunctionList</a></div></div>"
        "<div class='activity-savebar'><div id='activitySaveState' class='activity-save-state'>Hub resources match this editor</div>"
        "<div class='actions'><button id='activityRunSelected' type='button' class='secondary'>Run</button>"
        "<button id='activityDuplicate' type='button' class='secondary'>Duplicate</button>"
        "<button id='activityDelete' type='button' class='danger'>Delete</button>"
        "<button id='activitySave' type='button'>Save to Hub</button>"
        "<button id='activitySaveSync' type='button'>Save &amp; refresh remote</button></div></div>"
        "</div></div></div></div></section>",
        f);
}

static void mqtt_form(FILE *f, const struct mqtt_config *cfg) {
    fprintf(f, "<div class='panel'><h3>Broker connection</h3><div class='help'>Connect the hub to your MQTT broker. Leave the password blank when you only want to change topics or timing.</div><form method='post' action='/mqtt#mqtt'>");
    fprintf(f, "<label><input type='checkbox' name='enabled' value='1' %s> Enabled</label>", cfg->enabled ? "checked" : "");
    fprintf(f, "<div class='row'><div><label>MQTT broker address</label><input name='host' value='"); html(f, cfg->host); fprintf(f, "'><div class='help'>IP address or DNS name of the MQTT broker.</div></div>");
    fprintf(f, "<div><label>MQTT broker port</label><input name='port' inputmode='numeric' value='%d'><div class='help'>Usually 1883 unless your broker is configured differently.</div></div></div>", cfg->port);
    fprintf(f, "<div class='row'><div><label>Username</label><input name='username' autocomplete='username' value='"); html(f, cfg->username); fprintf(f, "'></div>");
    fprintf(f, "<div><label>Password</label><input name='password' type='password' autocomplete='current-password' placeholder='Leave blank to keep current'><label><input type='checkbox' name='keep_password' value='1' checked> Keep current password when blank</label></div></div>");
    fprintf(f, "<div class='row'><div><label>MQTT base topic</label><input name='baseTopic' value='"); html(f, cfg->base_topic); fprintf(f, "'></div>");
    fprintf(f, "<div><label>Home Assistant discovery prefix</label><input name='discoveryPrefix' value='"); html(f, cfg->discovery_prefix); fprintf(f, "'><div class='help'>Home Assistant commonly uses homeassistant.</div></div></div>");
    fprintf(f, "<div class='row'><div><label>MQTT client ID</label><input name='clientId' value='"); html(f, cfg->client_id); fprintf(f, "'></div>");
    fprintf(f, "<div><label>Display name</label><input name='name' value='"); html(f, cfg->name); fprintf(f, "'></div></div>");
    fprintf(f, "<div class='row'><div><label>State update interval (seconds)</label><input name='pollSeconds' inputmode='numeric' value='%d'></div>", cfg->poll_seconds);
    fprintf(f, "<div><label>MQTT keepalive (seconds)</label><input name='keepAlive' inputmode='numeric' value='%d'></div></div>", cfg->keep_alive);
    fprintf(f, "<label><input type='checkbox' name='haDiscovery' value='1' %s> Create Home Assistant entities automatically</label>", cfg->ha_discovery ? "checked" : "");
    fprintf(f, "<div class='actions'><button type='submit'>Save MQTT settings</button></div></form></div>");
}

static void wifi_form(FILE *f, const struct wifi_config *cfg) {
    /* Default for a newly entered network on an SAE-capable hub is the
     * WPA2/WPA3 transition mode; an existing config keeps its own mode.
     * Without feature detection the WPA3 options are disabled outright. */
    int sae = wifi_sae_supported();
    int selected = cfg->open ? WIFI_SEC_WPA2 :
        (cfg->ssid[0] ? cfg->security : (sae ? WIFI_SEC_TRANSITION : WIFI_SEC_WPA2));
    const char *dis = sae ? "" : " disabled";
    fprintf(f, "<div class='panel'><h3>Network connection</h3><div class='help'>Save stores the new network. Save and reboot applies it now, so make a backup first if you are changing the network you are currently using.</div><form method='post' action='/wifi#wifi'>");
    fprintf(f, "<label>Wi-Fi network name (SSID)</label><input name='ssid' autocomplete='off' required value='"); html(f, cfg->ssid); fprintf(f, "'><div class='help'>The hub will join this network after reboot.</div>");
    fprintf(f, "<label>Security</label><select name='security'>");
    fprintf(f, "<option value='wpa2'%s>WPA2</option>", selected == WIFI_SEC_WPA2 ? " selected" : "");
    fprintf(f, "<option value='transition'%s%s>WPA2/WPA3 transition (recommended)</option>",
            selected == WIFI_SEC_TRANSITION ? " selected" : "", dis);
    fprintf(f, "<option value='wpa3'%s%s>WPA3-only</option>",
            selected == WIFI_SEC_WPA3 ? " selected" : "", dis);
    fprintf(f, "</select>");
    if (!sae) {
        fprintf(f, "<div class='help'>WPA3 needs the newer hub kernel; this hub uses WPA2.</div>");
    } else {
        fprintf(f, "<div class='help'>Transition works with WPA2 and WPA3 routers and prefers WPA3 where available. With WPA3-only, the hub's built-in WPA2 emergency-recovery Wi-Fi cannot join this network; if it fails, use the button-started recovery hotspot.</div>");
    }
    fprintf(f, "<label>Password</label><input name='password' type='password' autocomplete='current-password' placeholder='Leave blank to keep current'>");
    fprintf(f, "<label><input type='checkbox' name='keep_password' value='1' checked> Keep current password when blank</label>");
    fprintf(f, "<label><input type='checkbox' name='hidden' value='1' %s> Hidden network</label>", cfg->hidden ? "checked" : "");
    fprintf(f, "<label><input type='checkbox' name='open' value='1' %s> No password / open network</label>", cfg->open ? "checked" : "");
    fprintf(f, "<div class='actions'><button name='apply' value='save' type='submit'>Save Wi-Fi</button><button name='apply' value='reboot' type='submit' class='secondary'>Save and reboot</button></div>");
    fprintf(f, "</form></div>");
}

static void backup_panel(FILE *f) {
    fprintf(f, "<section id='view-backup' data-view='backup' class='section'><div class='section-head'><div><h2>Backup and restore</h2><div class='section-lead'>Download a restore point before large edits, database imports, or network changes. Imports create an automatic timestamped backup first.</div></div></div>");
    fprintf(f, "<div class='grid'><div class='panel'><h3>Download backup</h3><div class='help'>Use Full backup for normal restore points. Use the smaller downloads only when you want one part of the configuration.</div><div class='export-list'>");
    fprintf(f, "<a class='button' href='/export/bundle'>Full backup</a>");
    if (!webui_auth_is_enabled()) fprintf(f, "<div class='help'>Turn on web sign-in to include your Logitech account files.</div>");
    fprintf(f, "<a class='button' href='/export/devices'>Devices</a>");
    fprintf(f, "<a class='button' href='/export/functions'>Functions</a>");
    fprintf(f, "<a class='button' href='/export/protocols'>Protocols</a>");
    fprintf(f, "<a class='button' href='/export/activities'>Activities</a>");
    fprintf(f, "<a class='button' href='/export/maps'>Remote maps</a>");
    fprintf(f, "<a class='button' href='/export/automation'>Automation</a>");
    fprintf(f, "<a class='button' href='/export/mqtt'>MQTT</a>");
    fprintf(f, "<a class='button' href='/export/wifi'>Wi-Fi</a>");
    fprintf(f, "<a class='button' href='/export/cloud'>Cloud blocker</a>");
    fprintf(f, "<a class='button' href='/export/bluetooth'>Bluetooth devices</a>");
    fprintf(f, "</div></div>");
    fprintf(f, "<div class='panel'><h3>Restore from backup</h3><div class='help'>Choose what the pasted backup contains. Wi-Fi restores are saved immediately but do not take effect until reboot.</div><form method='post' action='/import#backup'>");
    fprintf(f, "<label for='backupTarget'>Backup type</label><select id='backupTarget' name='target'>");
    fprintf(f, "<option value='bundle'>Full backup bundle</option>");
    fprintf(f, "<option value='devices'>DeviceList.json</option>");
    fprintf(f, "<option value='functions'>FunctionList.json</option>");
    fprintf(f, "<option value='protocols'>ProtocolList.json</option>");
    fprintf(f, "<option value='activities'>ActivityList.json</option>");
    fprintf(f, "<option value='maps'>MapList.json</option>");
    fprintf(f, "<option value='automation'>AutomationConfig.json</option>");
    fprintf(f, "<option value='mqtt'>MQTT config</option>");
    fprintf(f, "<option value='wifi'>Wi-Fi config</option>");
    fprintf(f, "<option value='cloud'>Cloud blocker setting</option>");
    fprintf(f, "<option value='bluetooth'>Bluetooth devices</option>");
    fprintf(f, "</select>");
    fprintf(f, "<label for='importFile'>Backup file</label><input id='importFile' type='file'>");
    fprintf(f, "<label for='backupPayload'>Backup contents</label><textarea id='backupPayload' class='textarea-tall' name='payload' spellcheck='false' required></textarea>");
    fprintf(f, "<div class='actions'><button type='submit'>Restore backup</button></div>");
    fprintf(f, "</form></div></div></section>");
}

static void ir_device_options(FILE *f, const struct ir_inventory *inv, const char *selected) {
    int i;
    for (i = 0; i < inv->device_count; i++) {
        const struct ir_device *dev = &inv->devices[i];
        fprintf(f, "<option value='");
        html(f, dev->id);
        fprintf(f, "'%s>", selected && strcmp(selected, dev->id) == 0 ? " selected" : "");
        html(f, dev->name[0] ? dev->name : dev->id);
        fprintf(f, " (");
        html(f, dev->id);
        fprintf(f, ")</option>");
    }
}

static void ir_command_editor(FILE *f, const char *device_id, const struct ir_command *cmd, int edit) {
    char protocol[24];
    const char *mode = "keycode";
    const char *name = "";
    const char *keycode = "";
    const char *raw = "";
    snprintf(protocol, sizeof(protocol), "%d", cmd ? (cmd->protocol_id > 0 ? cmd->protocol_id : 2) : 2);
    if (cmd) {
        name = cmd->name;
        keycode = cmd->keycode;
        raw = cmd->raw;
        mode = cmd->has_raw ? "raw" : "keycode";
    }
    fprintf(f, "<details class='command-editor'><summary>%s</summary><form method='post' action='%s#ir'>",
        edit ? "Edit command" : "Add command manually",
        edit ? "/ir/update-command" : "/ir/command");
    fprintf(f, "<input type='hidden' name='deviceId' value='");
    html(f, device_id);
    fprintf(f, "'>");
    if (edit) {
        fprintf(f, "<input type='hidden' name='oldName' value='");
        html(f, name);
        fprintf(f, "'>");
    }
    fprintf(f, "<div class='row'><div><label>Command name</label><input name='name' value='");
    html(f, name);
    fprintf(f, "' required placeholder='Power, Input HDMI 1, Volume Up'></div><div><label>Save format</label><select name='mode'>");
    fprintf(f, "<option value='keycode'%s>Harmony compact code</option>", strcmp(mode, "keycode") == 0 ? " selected" : "");
    fprintf(f, "<option value='nec'>NEC 32-bit code</option>");
    fprintf(f, "<option value='raw'%s>Raw timing replay</option>", strcmp(mode, "raw") == 0 ? " selected" : "");
    fprintf(f, "</select></div></div>");
    fprintf(f, "<div class='row'><div><label>Protocol id</label><input name='protocol' value='");
    html(f, protocol);
    fprintf(f, "' placeholder='2'></div><div><label>NEC hex code</label><input name='nec' placeholder='E0E040BF'></div></div>");
    fprintf(f, "<label>Harmony compact code</label><input name='keycode' value='");
    html(f, keycode);
    fprintf(f, "' placeholder='G:Toshiba 32 Bit:(0xE0E040BF)(Repeat)():3'>");
    fprintf(f, "<label>Raw timing data</label><textarea name='raw' class='textarea-tall' spellcheck='false' placeholder='F38000P...'>");
    html(f, raw);
    fprintf(f, "</textarea><div class='actions'><button type='submit'>%s</button></div></form></details>",
        edit ? "Save command changes" : "Add command");
}

struct ir_remote_button {
    const char *label;
    const char *aliases;
    double x, y, w, h;
};

static const struct ir_remote_button IR_REMOTE_BUTTONS[] = {
    {"Power off", "poweroff|power off|standby|shutdown|off|powertoggle|power toggle|power", 13.55, 0.45, 18.60, 3.35},
    {"Music", "music|audio", 8.80, 6.85, 26.75, 5.10},
    {"TV", "tv|television|watchtv|display", 35.50, 6.85, 27.10, 5.10},
    {"Movie", "movie|video|media", 62.60, 6.85, 27.10, 5.10},
    {"Rewind", "rewind|rev|skipback|previous track", 8.80, 14.90, 27.95, 5.25},
    {"Play", "play", 41.45, 15.00, 16.25, 5.40},
    {"Forward", "fastforward|forward|ffwd|next track|skipforward", 62.45, 14.85, 27.95, 5.30},
    {"Record", "record|rec", 8.95, 21.80, 27.90, 5.35},
    {"Pause", "pause", 41.45, 21.80, 16.25, 5.35},
    {"Stop", "stop", 62.45, 21.80, 27.95, 5.35},
    {"Red", "red", 9.30, 30.00, 18.60, 3.75},
    {"Green", "green", 30.10, 30.00, 18.95, 3.75},
    {"Yellow", "yellow", 51.80, 30.00, 18.15, 3.75},
    {"Blue", "blue", 73.25, 30.00, 17.45, 3.75},
    {"DVR", "dvr|recordings", 9.00, 36.95, 27.40, 5.05},
    {"Guide", "guide|epg", 36.40, 36.95, 26.40, 5.05},
    {"Info", "info|information|displayinfo|settings|setting|setup|option|options", 62.80, 36.95, 26.75, 5.05},
    {"Exit", "exit|clear|cancel", 9.10, 45.45, 36.05, 4.95},
    {"Menu", "menu|home", 53.95, 45.45, 35.70, 4.95},
    {"Up", "up|directionup|arrowup|cursorup", 36.40, 49.85, 27.60, 6.30},
    {"Left", "left|directionleft|arrowleft|cursorleft", 28.80, 54.70, 14.90, 12.10},
    {"Right", "right|directionright|arrowright|cursorright", 56.30, 54.70, 14.90, 12.10},
    {"Down", "down|directiondown|arrowdown|cursordown", 36.40, 64.55, 27.60, 6.20},
    {"OK", "ok|select|enter", 40.10, 56.10, 19.80, 9.10},
    {"Volume up", "volumeup|volup|vol up|vol_up|volume up", 9.30, 52.20, 19.30, 8.85},
    {"Volume down", "volumedown|voldown|voldn|vol down|vol_down|vol_dn|volume down", 9.30, 61.05, 19.30, 9.05},
    {"Channel up", "channelup|chup|chnext|ch_next|ch up|channel next|channelnext|pageup|pgup", 70.20, 52.20, 19.15, 8.85},
    {"Channel down", "channeldown|chdown|chdn|chprev|ch_prev|ch down|ch_dn|channel prev|channel previous|channel down|channelprev|channeldn|pagedown|pgdown", 70.20, 61.05, 19.15, 9.05},
    {"Mute", "mute", 9.30, 71.70, 36.20, 5.30},
    {"Back", "back|return|previous", 54.15, 71.70, 35.55, 5.30},
    {"1", "1|digit1|number1|num1", 9.30, 80.45, 27.10, 3.45},
    {"2", "2|digit2|number2|num2", 36.40, 80.45, 26.25, 3.45},
    {"3", "3|digit3|number3|num3", 62.60, 80.45, 27.05, 3.45},
    {"4", "4|digit4|number4|num4", 9.30, 85.55, 27.10, 3.40},
    {"5", "5|digit5|number5|num5", 36.40, 85.55, 26.25, 3.40},
    {"6", "6|digit6|number6|num6", 62.60, 85.55, 27.05, 3.40},
    {"7", "7|digit7|number7|num7", 9.30, 90.60, 27.10, 3.35},
    {"8", "8|digit8|number8|num8", 36.40, 90.60, 26.25, 3.35},
    {"9", "9|digit9|number9|num9", 62.60, 90.60, 27.05, 3.35},
    {"Dash", "dash|hyphen|separator|dot|period|minus", 9.30, 95.70, 27.10, 3.35},
    {"0", "0|digit0|number0|num0", 36.40, 95.70, 26.25, 3.35},
    {"Enter", "enter|e", 62.60, 95.70, 27.05, 3.35}
};

/* Lowercase alphanumerics only. A trailing + or - after a letter reads as
   up or down, so IRDB's "VOLUME +" / "CH -" become volumeup / chdown
   instead of both collapsing to "volume" / "ch" (remote-layout.js). */
static void ir_command_key(const char *s, char *out, size_t outlen) {
    size_t w = 0, end, i;
    const char *suffix = NULL;
    if (!outlen) return;
    if (!s) s = "";
    end = strlen(s);
    while (end > 0 && isspace((unsigned char)s[end - 1])) end--;
    if (end > 0 && (s[end - 1] == '+' || s[end - 1] == '-')) {
        size_t j = end - 1;
        while (j > 0 && isspace((unsigned char)s[j - 1])) j--;
        if (j > 0 && isalpha((unsigned char)s[j - 1])) {
            suffix = s[end - 1] == '+' ? "up" : "down";
            end = j;
        }
    }
    for (i = 0; i < end && w + 1 < outlen; i++) {
        unsigned char c = (unsigned char)s[i];
        if (isalnum(c)) out[w++] = (char)tolower(c);
    }
    while (suffix && *suffix && w + 1 < outlen) out[w++] = *suffix++;
    out[w] = 0;
}

static int ir_alias_match(const char *cmd_key, const char *aliases) {
    char alias[96], alias_key[96];
    const char *p = aliases, *start;
    size_t n;
    if (!cmd_key[0]) return 0;
    while (p && *p) {
        while (*p == '|') p++;
        start = p;
        while (*p && *p != '|') p++;
        n = (size_t)(p - start);
        if (n >= sizeof(alias)) n = sizeof(alias) - 1;
        memcpy(alias, start, n);
        alias[n] = 0;
        ir_command_key(alias, alias_key, sizeof(alias_key));
        if (alias_key[0] && strcmp(cmd_key, alias_key) == 0) return 1;
        if (strlen(alias_key) > 4 && strstr(cmd_key, alias_key) != NULL) return 1;
    }
    return 0;
}

static const struct ir_command *ir_find_remote_command(const struct ir_device *dev, const char *aliases) {
    int i;
    char key[160];
    for (i = 0; i < dev->command_count; i++) {
        ir_command_key(dev->commands[i].name, key, sizeof(key));
        if (ir_alias_match(key, aliases)) return &dev->commands[i];
    }
    return NULL;
}

static int ir_command_has_remote_button(const struct ir_command *cmd) {
    size_t i;
    char key[160];
    ir_command_key(cmd->name, key, sizeof(key));
    for (i = 0; i < sizeof(IR_REMOTE_BUTTONS) / sizeof(IR_REMOTE_BUTTONS[0]); i++) {
        if (ir_alias_match(key, IR_REMOTE_BUTTONS[i].aliases)) return 1;
    }
    return 0;
}

static void ir_send_hidden_inputs(FILE *f, const char *device_id, const char *command) {
    fprintf(f, "<input type='hidden' name='deviceId' value='");
    html(f, device_id);
    fprintf(f, "'><input type='hidden' name='command' value='");
    html(f, command);
    fprintf(f, "'>");
}

static void ir_quick_send_button(FILE *f, const struct ir_device *dev, const struct ir_command *cmd) {
    fprintf(f, "<form class='ir-send-form' method='post' action='/ir/send#ir'>");
    ir_send_hidden_inputs(f, dev->id, cmd->name);
    fprintf(f, "<button type='submit'>");
    html(f, cmd->name);
    fprintf(f, "</button></form>");
}

static void ir_remote_hotspot(FILE *f, const struct ir_device *dev, const struct ir_remote_button *button) {
    const struct ir_command *cmd = ir_find_remote_command(dev, button->aliases);
    if (cmd) {
        fprintf(f, "<form class='ir-send-form remote-hotspot' method='post' action='/ir/send#ir' data-label='");
        html(f, button->label);
        fprintf(f, "' title='Send ");
        html(f, cmd->name);
        fprintf(f, "' style='left:%.2f%%;top:%.2f%%;width:%.2f%%;height:%.2f%%'>",
            button->x, button->y, button->w, button->h);
        ir_send_hidden_inputs(f, dev->id, cmd->name);
        fprintf(f, "<button type='submit'><span class='sr-only'>Send ");
        html(f, cmd->name);
        fprintf(f, "</span></button></form>");
    } else {
        fprintf(f, "<span class='remote-hotspot disabled' title='No saved command for ");
        html(f, button->label);
        fprintf(f, "' style='left:%.2f%%;top:%.2f%%;width:%.2f%%;height:%.2f%%'></span>",
            button->x, button->y, button->w, button->h);
    }
}

static void ir_render_unmapped_commands(FILE *f, const struct ir_device *dev) {
    int i, mapped = 0, unmapped = 0;
    for (i = 0; i < dev->command_count; i++) {
        if (ir_command_has_remote_button(&dev->commands[i])) mapped++;
        else unmapped++;
    }
    fprintf(f, "<div class='ir-unmapped'><div class='muted mini'>Remote photo maps %d of %d saved commands.</div>", mapped, dev->command_count);
    if (unmapped > 0) {
        fprintf(f, "<h3>Other saved buttons</h3><div class='help'>Send buttons not shown on the photo.</div><div class='ir-quick-grid'>");
        for (i = 0; i < dev->command_count; i++) {
            if (!ir_command_has_remote_button(&dev->commands[i])) {
                ir_quick_send_button(f, dev, &dev->commands[i]);
            }
        }
        fprintf(f, "</div>");
    } else if (dev->command_count > 0) {
        fprintf(f, "<div class='help'>Every saved command has a matching button on this remote skin.</div>");
    }
    fprintf(f, "</div>");
}

static void ir_render_remote_skin(FILE *f, const struct ir_device *dev) {
    size_t i;
    fprintf(f, "<div class='ir-remote-card'><h3>Remote control</h3><div class='ir-remote-shell'><div class='ir-remote-skin'><img data-remote-skin alt='Harmony remote control layout'>");
    for (i = 0; i < sizeof(IR_REMOTE_BUTTONS) / sizeof(IR_REMOTE_BUTTONS[0]); i++) {
        ir_remote_hotspot(f, dev, &IR_REMOTE_BUTTONS[i]);
    }
    fprintf(f, "</div></div><div class='help'>Tap highlights to send buttons.</div>");
    ir_render_unmapped_commands(f, dev);
    fprintf(f, "</div>");
}

static void ir_render_device_workspace(FILE *f, const struct ir_device *dev, int active) {
    int j, quick_count = dev->command_count <= 80 ? dev->command_count : 80;
    fprintf(f, "<div class='ir-device-workspace%s' data-ir-device='", active ? " active" : "");
    html(f, dev->id);
    fprintf(f, "'><div class='ir-work-head'><div><h3>");
    html(f, dev->name[0] ? dev->name : "Unnamed device");
    fprintf(f, "</h3><div class='muted mini'>");
    html(f, dev->manufacturer);
    fprintf(f, " ");
    html(f, dev->model);
    fprintf(f, " / ");
    html(f, dev->type);
    fprintf(f, " / %d saved commands</div></div><div class='actions'><button type='button' class='secondary' data-next-step='library'>Add from database</button><button type='button' class='ghost' data-next-step='learn'>Learn button</button></div></div>", dev->command_count);
    fprintf(f, "<div class='ir-status muted mini' data-ir-status='");
    html(f, dev->id);
    fprintf(f, "'>Ready.</div>");
    fprintf(f, "<div class='ir-control-layout'>");
    ir_render_remote_skin(f, dev);
    fprintf(f, "<div class='ir-command-tools'><div><label>Find saved command</label><input class='ir-command-filter' data-command-filter='");
    html(f, dev->id);
    fprintf(f, "' placeholder='power, hdmi, volume, menu'></div>");
    fprintf(f, "<div><h3>All saved buttons</h3><div class='ir-quick-grid' data-command-list='");
    html(f, dev->id);
    fprintf(f, "'>");
    for (j = 0; j < quick_count; j++) ir_quick_send_button(f, dev, &dev->commands[j]);
    if (quick_count == 0) fprintf(f, "<div class='muted mini'>No commands saved yet. Search a database or learn buttons below.</div>");
    fprintf(f, "</div>");
    if (dev->command_count > quick_count) {
        fprintf(f, "<div class='help'>Showing the first %d commands. Use the full command list below to send or edit the rest.</div>", quick_count);
    }
    fprintf(f, "</div></div></div></div>");
}

static void ir_render_device_editor(FILE *f, const struct ir_device *dev, int active) {
    int j;
    fprintf(f, "<div class='ir-device-workspace%s' data-ir-device='", active ? " active" : "");
    html(f, dev->id);
    fprintf(f, "'><div class='ir-work-head'><div><h3>");
    html(f, dev->name[0] ? dev->name : "Unnamed device");
    fprintf(f, "</h3><div class='muted mini'>");
    html(f, dev->manufacturer);
    fprintf(f, " ");
    html(f, dev->model);
    fprintf(f, " / ");
    html(f, dev->type);
    fprintf(f, " / %d saved commands</div></div><div class='actions'><button type='button' class='secondary' data-next-step='library'>Add commands from database</button><button type='button' class='ghost' data-next-step='learn'>Learn button</button><button type='button' class='ghost' data-view-target='control'>Open remote control</button></div></div>", dev->command_count);
    fprintf(f, "<h3>Device details</h3><form method='post' action='/ir/device#ir'><input type='hidden' name='deviceId' value='");
    html(f, dev->id);
    fprintf(f, "'><div class='row'><div><label>Name</label><input name='name' value='");
    html(f, dev->name);
    fprintf(f, "'></div><div><label>Type</label><input name='type' value='");
    html(f, dev->type);
    fprintf(f, "'></div></div><div class='row'><div><label>Manufacturer</label><input name='manufacturer' value='");
    html(f, dev->manufacturer);
    fprintf(f, "'></div><div><label>Model</label><input name='model' value='");
    html(f, dev->model);
    fprintf(f, "'></div></div><div class='actions'><button type='submit'>Save device details</button></div></form>");
    fprintf(f, "<form method='post' action='/ir/delete-device#ir'><input type='hidden' name='deviceId' value='");
    html(f, dev->id);
    fprintf(f, "'><div class='actions'><button class='danger' type='submit'>Delete device</button></div></form>");
    fprintf(f, "<h3 style='margin-top:16px'>Commands</h3><div class='help'>Add, edit, or delete saved commands.</div>");
    ir_command_editor(f, dev->id, NULL, 0);
    fprintf(f, "<details open><summary>Saved commands</summary><div class='command-list mini' data-command-list='");
    html(f, dev->id);
    fprintf(f, "'>");
    for (j = 0; j < dev->command_count; j++) {
        const struct ir_command *cmd = &dev->commands[j];
        fprintf(f, "<div class='ir-command-row' data-command-name='");
        html(f, cmd->name);
        fprintf(f, "'><div><strong>");
        html(f, cmd->name);
        fprintf(f, "</strong><div class='muted'>Protocol %d / learned from remote: %s</div><div class='muted'>",
            cmd->protocol_id, cmd->learned ? "yes" : "no");
        if (cmd->has_raw) fprintf(f, "raw timing recording");
        else html(f, cmd->keycode);
        fprintf(f, "</div></div><div class='actions'>");
        ir_quick_send_button(f, dev, cmd);
        fprintf(f, "<form method='post' action='/ir/delete-command#ir'><input type='hidden' name='deviceId' value='");
        html(f, dev->id);
        fprintf(f, "'><input type='hidden' name='command' value='");
        html(f, cmd->name);
        fprintf(f, "'><button class='danger' type='submit'>Delete</button></form></div>");
        ir_command_editor(f, dev->id, cmd, 1);
        fprintf(f, "</div>");
    }
    if (dev->command_count == 0) fprintf(f, "<div class='muted'>No commands saved yet.</div>");
    fprintf(f, "</div></details></div>");
}

static void ir_setup_flow(FILE *f, const struct ir_inventory *inv) {
    fprintf(f, "<div class='setup-shell'><div class='wizard-top'><div><h3>Add or find remote commands</h3><div class='subtle'>Save the device, find codes, learn missing buttons, then test.</div></div><span class='pill'>%d devices</span></div>", inv->device_count);
    fprintf(f, "<div class='wizard-grid'><div class='stepper'>");
    fprintf(f, "<button type='button' class='step active' data-step-target='device'><span>1</span><div>Device<div class='subtle'>What it is</div></div></button>");
    fprintf(f, "<button type='button' class='step' data-step-target='library'><span>2</span><div>Search<div class='subtle'>Find codes</div></div></button>");
    fprintf(f, "<button type='button' class='step' data-step-target='learn'><span>3</span><div>Learn<div class='subtle'>Record remote</div></div></button>");
    fprintf(f, "<button type='button' class='step' data-step-target='verify'><span>4</span><div>Test<div class='subtle'>Try buttons</div></div></button>");
    fprintf(f, "</div><div class='wizard-body'>");

    fprintf(f, "<div class='wizard-panel active' data-panel='device'><div class='callout'><strong>Start with the device profile.</strong>Enter brand and model. Search uses this.</div><form id='profileDeviceForm' method='post' action='/ir/new-device#ir'>");
    fprintf(f, "<div class='row'><div><label>Device name</label><input id='newDeviceName' name='name' required placeholder='Living Room TV'></div><div><label>Device type</label><select id='newDeviceType' name='type'><option value='HomeAppliance'>Home appliance</option><option value='Amplifier'>Receiver / amplifier</option><option value='Television'>Television</option><option value='Media Player'>Media player</option><option value='Game Console'>Game console</option></select></div></div>");
    fprintf(f, "<div class='row'><div><label>Manufacturer</label><input id='newDeviceManufacturer' name='manufacturer' required placeholder='Pioneer'></div><div><label>Model</label><input id='newDeviceModel' name='model' required placeholder='VSX-D1'></div></div>");
    fprintf(f, "<div id='profileStatus' class='wizard-status mini'></div>");
    fprintf(f, "<div class='actions'><button type='submit'>Save device and search</button><button id='profileSearch' type='button' class='secondary'>Search without saving</button><button type='button' class='ghost' data-next-step='learn'>Learn from remote</button></div></form></div>");

    fprintf(f, "<div class='wizard-panel' data-panel='learn'><div class='callout'><strong>Learn only when search does not find the button.</strong>Point the original remote at the hub, capture the button, test it here, then save it when it works.</div><form id='wizardLearnForm' method='post' action='/ir/command#ir'>");
    fprintf(f, "<label>Device</label><select id='wizardDevice' name='deviceId'>");
    ir_device_options(f, inv, NULL);
    fprintf(f, "</select><label>Command name</label><input id='wizardCommandName' name='name' required placeholder='Power Toggle'>");
    fprintf(f, "<div class='row'><div><label>Save format</label><select id='wizardMode' name='mode'><option value='auto' selected>Choose automatically</option><option value='keycode'>Harmony compact code</option><option value='nec'>NEC 32-bit code</option><option value='raw'>Raw timing recording</option></select></div>");
    fprintf(f, "<div><label>Protocol</label><select id='wizardProtocol' name='protocol'><option value='2'>NEC-compatible</option><option value='679'>MemorexO1 32 Bit</option></select></div></div>");
    fprintf(f, "<label>NEC hex code</label><input id='wizardNec' name='nec' placeholder='E0E040BF'>");
    fprintf(f, "<label>Harmony compact code</label><input id='wizardKeycode' name='keycode' placeholder='G:Toshiba 32 Bit:(0xE0E040BF)(Repeat)():3'>");
    fprintf(f, "<label>Captured signal data</label><textarea id='wizardRaw' name='raw' placeholder=''></textarea>");
    fprintf(f, "<div id='wizardLearnStatus' class='wizard-status mini'></div>");
    fprintf(f, "<div class='actions'><button id='wizardCapture' type='button'>Capture from remote</button><button id='wizardLearnTest' type='button' class='secondary'>Test captured button</button><button type='submit' class='secondary'>Save command</button><button type='button' class='ghost' data-next-step='library'>Search databases</button><button type='button' class='ghost' data-next-step='verify'>Test saved commands</button></div></form></div>");

    fprintf(f, "<div class='wizard-panel' data-panel='verify'><div class='callout'><strong>Test before adding lots of commands.</strong>Send one saved command and confirm the real device reacts the way you expect.</div>");
    fprintf(f, "<div class='device-sync'><div><label>Device</label><select id='verifyDevice'>");
    ir_device_options(f, inv, NULL);
    fprintf(f, "</select></div><button id='wizardTest' type='button'>Send test command</button></div>");
    fprintf(f, "<label>Command</label><select id='verifyCommand'></select>");
    fprintf(f, "<div id='wizardVerifyStatus' class='wizard-status mini'></div>");
    fprintf(f, "<div class='actions'><button type='button' class='secondary' data-next-step='learn'>Learn another button</button><button type='button' class='ghost' data-next-step='library'>Search more codes</button></div></div>");

    fprintf(f, "<div class='wizard-panel' data-panel='library'><div class='callout'><strong>Search code databases before learning.</strong>Try the manufacturer and model first. Choose a match, load its commands, then test one or two before saving a large set.</div><form id='irdbImportForm' method='post' action='/ir/irdb-import#ir'>");
    fprintf(f, "<label>Save commands to</label><select id='irdbDevice' name='deviceId'>");
    ir_device_options(f, inv, NULL);
    fprintf(f, "</select><label>Database source</label><select id='irdbSource'><option value='all'>All databases</option><option value='irdb'>probonopd/irdb CSV</option><option value='flipper'>Flipper-IRDB .ir</option><option value='lirc'>LIRC remotes</option><option value='smartir'>SmartIR JSON</option><option value='remotecentral'>RemoteCentral Pronto hex</option><option value='custom'>Pasted file or URL</option></select>");
    fprintf(f, "<label>Search terms</label><input id='irdbSearch' list='irdbMatches' placeholder='Pioneer VSX-D1, LG C5, Samsung TV, BeoVision'><datalist id='irdbMatches'></datalist>");
    fprintf(f, "<div id='irdbResults' class='preview hidden'></div>");
    fprintf(f, "<label>Selected file, page, or URL</label><input id='irdbPath' placeholder='Samsung/TV/7,7.csv, TVs/Samsung/Samsung_TV.ir, /cgi-bin/codes/pioneer/receiver/, or a raw URL'>");
    fprintf(f, "<label>Paste IR codes or file contents</label><textarea id='irdbPaste' placeholder='Paste Flipper .ir, LIRC, Pronto Hex, Global Cache sendir, GIRR XML, BroadLink, .irc, CSV, or JSON'></textarea><input id='irdbFile' type='file' accept='.ir,.conf,.lircd,.lirc,.txt,.xml,.girr,.irc,.csv,.json'>");
    fprintf(f, "<label>Command name prefix</label><input id='irdbPrefix' placeholder='TV '>");
    fprintf(f, "<textarea id='irdbPayload' name='payload' class='hidden'></textarea>");
    fprintf(f, "<div id='irdbStatus' class='muted mini'></div><div id='irdbPreview' class='preview hidden'></div><label>Search and import log</label><pre id='irdbLog' class='mini' style='max-height:170px'>Ready.</pre>");
    fprintf(f, "<div class='actions'><button id='irdbLoadIndex' type='button' class='secondary'>Search databases</button><button id='irdbFetch' type='button' class='secondary'>Load selected file</button><button id='irdbParsePaste' type='button' class='secondary'>Parse pasted codes</button><button type='submit'>Save selected commands</button><button type='button' class='ghost' data-next-step='learn'>Learn from remote</button></div></form></div>");
    fprintf(f, "</div></div></div>");
}

static void ir_control_panel(FILE *f) {
    struct ir_inventory *inv = (struct ir_inventory *)calloc(1, sizeof(*inv));
    int i;
    if (!inv) return;
    fprintf(f, "<section id='view-control' data-view='control' class='section'><div class='section-head'><div><h2>Remote control</h2><div class='section-lead'>Choose a saved device, then send its buttons.</div></div></div>");
    if (load_ir_inventory(inv) != 0) {
        fprintf(f, "<div class='panel'><pre>Unable to read ");
        html(f, DEVICE_LIST);
        fprintf(f, "</pre></div></section>");
        destroy_ir_inventory(inv);
        return;
    }
    if (inv->device_count > 0) {
        fprintf(f, "<div class='ir-stored-layout'><div class='panel'><h3>Stored remotes</h3><div class='muted mini'>Choose a saved remote.</div><div class='ir-device-picks'>");
        for (i = 0; i < inv->device_count; i++) {
            const struct ir_device *dev = &inv->devices[i];
            fprintf(f, "<button type='button' class='ir-device-pick%s' data-ir-device-pick='",
                i == 0 ? " active" : "");
            html(f, dev->id);
            fprintf(f, "'><div><strong>");
            html(f, dev->name[0] ? dev->name : "Unnamed device");
            fprintf(f, "</strong><div class='muted mini'>");
            html(f, dev->manufacturer);
            fprintf(f, " ");
            html(f, dev->model);
            fprintf(f, "</div></div><span class='badge'>%d</span></button>", dev->command_count);
        }
        fprintf(f, "</div></div><div class='panel'>");
        for (i = 0; i < inv->device_count; i++) {
            ir_render_device_workspace(f, &inv->devices[i], i == 0);
        }
        fprintf(f, "</div></div>");
    } else {
        fprintf(f, "<div class='panel'><h3>No stored remotes yet</h3><div class='muted'>Create a device in IR Setup, search a code database, or learn commands from an existing remote.</div><div class='actions'><button type='button' data-view-target='ir'>Open IR Setup</button></div></div>");
    }
    fprintf(f, "</section>");
    destroy_ir_inventory(inv);
}

static void ir_panel(FILE *f) {
    struct ir_inventory *inv = (struct ir_inventory *)calloc(1, sizeof(*inv));
    int i;
    if (!inv) return;
    fprintf(f, "<section id='view-ir' data-view='ir' class='section'><div class='section-head'><div><h2>IR setup</h2><div class='section-lead'>Create or edit devices, find codes, and learn missing buttons.</div></div></div>");
    if (load_ir_inventory(inv) != 0) {
        fprintf(f, "<div class='panel'><pre>Unable to read ");
        html(f, DEVICE_LIST);
        fprintf(f, "</pre></div></section>");
        destroy_ir_inventory(inv);
        return;
    }
    ir_setup_flow(f, inv);
    if (inv->device_count > 0) {
        fprintf(f, "<div class='ir-stored-layout'><div class='panel'><h3>Edit existing devices</h3><div class='muted mini'>Choose a saved device to edit details or commands.</div><div class='ir-device-picks'>");
        for (i = 0; i < inv->device_count; i++) {
            const struct ir_device *dev = &inv->devices[i];
            fprintf(f, "<button type='button' class='ir-device-pick%s' data-ir-device-pick='",
                i == 0 ? " active" : "");
            html(f, dev->id);
            fprintf(f, "'><div><strong>");
            html(f, dev->name[0] ? dev->name : "Unnamed device");
            fprintf(f, "</strong><div class='muted mini'>");
            html(f, dev->manufacturer);
            fprintf(f, " ");
            html(f, dev->model);
            fprintf(f, "</div></div><span class='badge'>%d</span></button>", dev->command_count);
        }
        fprintf(f, "</div></div><div class='panel'>");
        for (i = 0; i < inv->device_count; i++) {
            ir_render_device_editor(f, &inv->devices[i], i == 0);
        }
        fprintf(f, "</div></div>");
    } else {
        fprintf(f, "<div class='panel'><h3>No stored remotes yet</h3><div class='muted'>Create a device above, search a code database, or learn commands from an existing remote.</div></div>");
    }
    fprintf(f, "</section>");
    destroy_ir_inventory(inv);
}

static void ir_lab_panel(FILE *f) {
    struct ir_inventory *inv = (struct ir_inventory *)calloc(1, sizeof(*inv));
    if (!inv) return;
    fprintf(f, "<section id='view-lab' data-view='lab' class='section'><div class='section-head'><div><h2>Bulk IR test</h2><div class='section-lead'>Search code libraries, load matching commands into a queue, then save or send them at a controlled pace.</div></div><span class='pill'>up to %d saved commands per device</span></div>", MAX_IR_STORED_COMMANDS);
    if (load_ir_inventory(inv) != 0) {
        fprintf(f, "<div class='panel'><pre>Unable to read ");
        html(f, DEVICE_LIST);
        fprintf(f, "</pre></div></section>");
        destroy_ir_inventory(inv);
        return;
    }
    fprintf(f, "<div class='lab-layout'><div class='panel'><h3>Find command files</h3><div class='callout'><strong>Search first, send second.</strong>Start with a device, brand, model, or database path. Search shows matching files; Load commands reads those files and adds usable, non-duplicate commands to the queue.</div>");
    fprintf(f, "<div class='lab-toolbar'><div><label>Device to save or test on</label><select id='labDevice'><option value='__auto_lab__' selected>Temporary test device</option>");
    ir_device_options(f, inv, NULL);
    fprintf(f, "</select></div><div><label>Database source</label><select id='labSource'><option value='all'>All databases</option><option value='irdb'>probonopd/irdb</option><option value='flipper'>Flipper-IRDB</option><option value='lirc'>LIRC remotes</option><option value='smartir'>SmartIR JSON</option><option value='remotecentral'>RemoteCentral</option></select></div></div>");
    fprintf(f, "<div class='row'><div><label>Device, brand, model, or path</label><input id='labPathFilter' placeholder='air conditioner, Pioneer, Samsung/TV'></div><div><label>Button names to include</label><input id='labCommandFilter' placeholder='off, power off, standby'></div></div>");
    fprintf(f, "<div class='lab-presets'><button id='labOffFilter' type='button' class='ghost'>Power off</button><button id='labPowerFilter' type='button' class='ghost'>Any power</button><button id='labVolumeFilter' type='button' class='ghost'>Volume</button><button id='labInputFilter' type='button' class='ghost'>Inputs</button><button id='labClearFilter' type='button' class='ghost'>Clear</button></div>");
    fprintf(f, "<details class='lab-advanced'><summary>Search limits and timing</summary><label>RemoteCentral page path</label><input id='labRcPath' placeholder='Optional direct page, e.g. /cgi-bin/codes/pioneer/receiver/'>");
    fprintf(f, "<div class='lab-toolbar'><div><label>Files to scan per click</label><input id='labMaxFiles' inputmode='numeric' value='600'></div><div><label>Parallel file reads</label><input id='labWorkers' inputmode='numeric' value='14'></div><div><label>Maximum commands in queue</label><input id='labMaxCommands' inputmode='numeric' value='900'></div><div><label>Delay between file reads (ms)</label><input id='labFetchDelay' inputmode='numeric' value='0'></div></div>");
    fprintf(f, "<div class='lab-toolbar'><div><label>Delay between IR sends (ms)</label><input id='labSendDelay' inputmode='numeric' value='80'></div><div><label>Commands sent per request</label><input id='labBatchSize' inputmode='numeric' value='100'></div></div>");
    fprintf(f, "<label class='inline-check'><input id='labDryRun' type='checkbox'> Dry run (do not send IR)</label></details>");
    fprintf(f, "<div class='actions'><button id='labCandidatesBtn' type='button' class='secondary'>Find matching files</button><button id='labScan' type='button'>Load commands</button><button id='labStored' type='button' class='secondary'>Use saved commands</button><button id='labClear' type='button' class='ghost'>Clear search and queue</button></div>");
    fprintf(f, "<div id='labStatus' class='wizard-status mini'></div><div class='meter'><span id='labMeter'></span></div><div id='labCandidates' class='preview hidden' style='margin-top:10px'></div></div>");
    fprintf(f, "<div class='panel'><h3>Command queue</h3><div class='help'>Selected commands are saved if needed, then sent in small groups so Stop can cancel quickly. Duplicate IR codes are skipped even when databases use different names.</div><div class='lab-summary'><span id='labSummary'>0 queued</span><span>send group limit %d</span></div><div class='queue-tools'><button id='labSelectAll' type='button' class='ghost'>Select all</button><button id='labSelectNone' type='button' class='ghost'>Select none</button><button id='labDropUnchecked' type='button' class='ghost'>Remove unchecked</button></div><div id='labQueue' class='queue-list'><div class='muted mini'>No commands queued.</div></div>", MAX_IR_BATCH_COMMANDS);
    fprintf(f, "<div class='actions'><button id='labImport' type='button' class='secondary'>Save selected</button><button id='labRun' type='button'>Send selected</button><button id='labStop' type='button' class='danger'>Stop sending</button></div>");
    fprintf(f, "<pre id='labLog' class='mini' style='margin-top:12px;max-height:180px'>Ready.</pre></div></div></section>");
    destroy_ir_inventory(inv);
}

struct bt_quick_key {
    const char *code;
    const char *label;
};

static const char *bt_type_label(const char *type) {
    if (strcmp(type, "btkeyboard-nexus") == 0) return "Nexus Player keyboard";
    if (strcmp(type, "fire") == 0) return "Fire TV / media keys";
    if (strcmp(type, "ps3") == 0) return "PlayStation 3";
    if (strcmp(type, "wii") == 0) return "Nintendo Wii";
    return "Standard keyboard (Android TV / SHIELD)";
}

static void bt_type_options(FILE *f, const char *selected) {
    const char *types[] = {"btkeyboard", "btkeyboard-nexus", "fire", "ps3", "wii"};
    size_t i;
    for (i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
        fprintf(f, "<option value='");
        html(f, types[i]);
        fprintf(f, "'%s>", selected && strcmp(selected, types[i]) == 0 ? " selected" : "");
        html(f, bt_type_label(types[i]));
        fprintf(f, "</option>");
    }
}

static void bt_device_options(FILE *f, const struct bt_inventory *inv) {
    int i;
    for (i = 0; i < inv->device_count; i++) {
        fprintf(f, "<option value='");
        html(f, inv->devices[i].id);
        fprintf(f, "'>");
        html(f, inv->devices[i].name);
        fprintf(f, " (");
        html(f, inv->devices[i].bdaddr);
        fprintf(f, ")</option>");
    }
}

static void bt_command_editor(FILE *f, const struct bt_saved_device *dev, const struct bt_saved_command *cmd, int edit) {
    fprintf(f, "<details class='command-editor'><summary>%s</summary><form method='post' action='/bt/command#bluetooth'>",
        edit ? "Edit keyboard command" : "Add keyboard command");
    fprintf(f, "<input type='hidden' name='deviceId' value='");
    html(f, dev->id);
    fprintf(f, "'>");
    if (edit) {
        fprintf(f, "<input type='hidden' name='oldName' value='");
        html(f, cmd->name);
        fprintf(f, "'>");
    }
    fprintf(f, "<div class='row'><div><label>Command name</label><input name='name' required value='");
    html(f, edit ? cmd->name : "");
    fprintf(f, "' placeholder='Open YouTube, Home, Search'></div><div><label>Pause between keys (ms)</label><input name='delayMs' inputmode='numeric' value='%d'></div></div>",
        edit ? cmd->delay_ms : 35);
    fprintf(f, "<label>Keyboard script</label><textarea name='script' class='textarea-tall' spellcheck='false' required placeholder='TEXT hello from harmony&#10;KEY enter&#10;COMBO ctrl+l'>");
    if (edit) html(f, cmd->script);
    fprintf(f, "</textarea><div class='help'>Use TEXT words, KEY enter, COMBO ctrl+l, WAIT 500. TEXT lines are sent through the accurate FIFO helper.</div><div class='actions'><button type='submit'>%s</button></div></form></details>",
        edit ? "Save command changes" : "Add command");
}

static void bt_saved_devices_panel(FILE *f, const struct bt_inventory *inv) {
    int i, j;
    fprintf(f, "<div class='panel bt-saved'><h3>Saved Bluetooth devices</h3><div class='help'>Store paired targets here, then save reusable keyboard scripts as commands. These devices behave like IR devices: you can send, edit, add, or delete commands.</div>");
    if (inv->device_count == 0) {
        fprintf(f, "<div class='muted mini'>No Bluetooth devices saved yet. Pair a target above, refresh status, then save it here.</div></div>");
        return;
    }
    for (i = 0; i < inv->device_count; i++) {
        const struct bt_saved_device *dev = &inv->devices[i];
        fprintf(f, "<div class='bt-device-card'><h4>");
        html(f, dev->name);
        fprintf(f, "</h4><div class='muted mini'>");
        html(f, bt_type_label(dev->type));
        fprintf(f, " / ");
        html(f, dev->bdaddr);
        fprintf(f, " / id ");
        html(f, dev->id);
        fprintf(f, "</div><form method='post' action='/bt/device#bluetooth'><input type='hidden' name='deviceId' value='");
        html(f, dev->id);
        fprintf(f, "'><div class='row'><div><label>Name</label><input name='name' value='");
        html(f, dev->name);
        fprintf(f, "' required></div><div><label>Keyboard type</label><select name='type'>");
        bt_type_options(f, dev->type);
        fprintf(f, "</select></div></div><label>Bluetooth address</label><input name='bdaddr' value='");
        html(f, dev->bdaddr);
        fprintf(f, "' required><div class='actions'><button type='submit'>Save device details</button></div></form>");
        fprintf(f, "<form method='post' action='/bt/delete-device#bluetooth'><input type='hidden' name='deviceId' value='");
        html(f, dev->id);
        fprintf(f, "'><div class='actions'><button class='danger' type='submit'>Delete device</button></div></form>");
        bt_command_editor(f, dev, NULL, 0);
        fprintf(f, "<div class='command-list mini'>");
        for (j = 0; j < dev->command_count; j++) {
            const struct bt_saved_command *cmd = &dev->commands[j];
            if (cmd->retained) continue;
            fprintf(f, "<div class='command'><div><strong>");
            html(f, cmd->name);
            fprintf(f, "</strong><div class='muted'>Keyboard script / %d ms between keys</div><pre class='mini command-preview'>", cmd->delay_ms);
            html(f, cmd->script);
            fprintf(f, "</pre></div><div class='actions'>");
            fprintf(f, "<form method='post' action='/bt/send-command#bluetooth'><input type='hidden' name='deviceId' value='");
            html(f, dev->id);
            fprintf(f, "'><input type='hidden' name='command' value='");
            html(f, cmd->name);
            fprintf(f, "'><button type='submit'>Run command</button></form>");
            fprintf(f, "<form method='post' action='/bt/delete-command#bluetooth'><input type='hidden' name='deviceId' value='");
            html(f, dev->id);
            fprintf(f, "'><input type='hidden' name='command' value='");
            html(f, cmd->name);
            fprintf(f, "'><button class='danger' type='submit'>Delete command</button></form></div>");
            bt_command_editor(f, dev, cmd, 1);
            fprintf(f, "</div>");
        }
        if (dev->command_count == 0) fprintf(f, "<div class='muted mini'>No keyboard commands saved for this device yet.</div>");
        fprintf(f, "</div></div>");
    }
    fprintf(f, "</div>");
}

static void bluetooth_panel(FILE *f) {
    struct bt_inventory btinv;
    const struct bt_quick_key commands[] = {
        {"directionup", "Up"}, {"directiondown", "Down"}, {"directionleft", "Left"}, {"directionright", "Right"},
        {"enter", "Enter"}, {"escape", "Escape"}, {"back", "Back"}, {"menu", "Menu"}, {"home", "Home"}, {"end", "End"}, {"insert", "Insert"},
        {"space", "Space"}, {"tab", "Tab"}, {"backspace", "Backspace"}, {"delete", "Delete"}, {"pageup", "Page Up"}, {"pagedown", "Page Down"},
        {"number1", "1"}, {"number2", "2"}, {"number3", "3"}, {"number4", "4"}, {"number5", "5"},
        {"number6", "6"}, {"number7", "7"}, {"number8", "8"}, {"number9", "9"}, {"number0", "0"},
        {"f1", "F1"}, {"f2", "F2"}, {"f3", "F3"}, {"f4", "F4"}, {"f5", "F5"}, {"f6", "F6"}, {"f7", "F7"}, {"f8", "F8"},
        {"f9", "F9"}, {"f10", "F10"}, {"f11", "F11"}, {"f12", "F12"}, {"ctrll", "Ctrl+L"}, {"ctrlr", "Ctrl+R"}, {"ctrlw", "Ctrl+W"},
        {"ctrlc", "Ctrl+C"}, {"ctrlv", "Ctrl+V"}, {"ctrlx", "Ctrl+X"}, {"alttab", "Alt+Tab"}, {"altf4", "Alt+F4"}, {"ctrlaltdelete", "Ctrl+Alt+Delete"}
    };
    size_t i;
    load_bt_inventory(&btinv);
    fprintf(f, "<section id='view-bluetooth' data-view='bluetooth' class='section'><div class='section-head'><div><h2>Bluetooth keyboard</h2><div class='section-lead'>Make the hub appear as a Bluetooth keyboard, pair it from the device you want to control, then send keys or scripts.</div></div><span id='btConnectionBadge' class='pill warn'>Checking connection…</span></div>");
    fprintf(f, "<div class='bt-layout'><div class='panel'><h3>Pair a device</h3><div class='guide-steps'><div class='guide-step'><b>1</b><div><strong>Start pairing mode here.</strong><div class='muted mini'>The hub becomes visible as the name below.</div></div></div><div class='guide-step'><b>2</b><div><strong>Pair from the target device.</strong><div class='muted mini'>Open Bluetooth settings on the TV, computer, console, or media box and choose the hub.</div></div></div><div class='guide-step'><b>3</b><div><strong>Refresh status, then send keys.</strong><div class='muted mini'>The status box should show a connected target before scripts run.</div></div></div></div>");
    fprintf(f, "<div class='row'><div><label>Name shown during pairing</label><input id='btName' value='Harmony Keyboard' maxlength='48'></div><div><label>Keyboard type</label><select id='btType'><option value='btkeyboard' selected>Standard keyboard (Android TV / SHIELD)</option><option value='btkeyboard-nexus'>Nexus Player only</option><option value='fire'>Fire TV / media keys</option><option value='ps3'>PlayStation 3</option><option value='wii'>Nintendo Wii</option></select></div></div>");
    fprintf(f, "<div class='actions'><button id='btPairingOn' type='button'>Start pairing mode</button><button id='btAdapterStatus' type='button' class='secondary'>Refresh status</button><button id='btPairingOff' type='button' class='danger'>Stop pairing mode</button></div>");
    fprintf(f, "<div class='help'><strong>Google TV, Android TV, and NVIDIA SHIELD:</strong> use Standard keyboard. Nexus is only for the original Nexus Player. Start pairing initializes the local HID profile and keeps the hub discoverable for ten minutes; wait for its success response before selecting the keyboard. If the target was paired with the wrong type, forget the keyboard on both devices before pairing it again. Paired does not mean connected; the live status must show an authenticated encrypted link before keys can be sent.</div><pre id='btPairStatus' class='mini' style='margin-top:12px'>Checking live Bluetooth connection…</pre>");
    fprintf(f, "<details class='lab-advanced'><summary>Manual connection tools</summary><div class='row'><div><label>Bluetooth address</label><input id='btAddr' placeholder='AA:BB:CC:DD:EE:FF'></div><div><label>PIN if requested</label><input id='btPin' inputmode='numeric' placeholder='Optional legacy PIN'></div></div><div class='row'><div><label>Search time (seconds)</label><input id='btTimeout' inputmode='numeric' value='8'></div><div></div></div><div class='actions'><button id='btClassicScan' type='button' class='secondary'>Find classic devices</button><button id='btScan' type='button' class='secondary'>Find BLE devices</button><button id='btStatus' type='button' class='secondary'>Check connection</button><button id='btConnect' type='button' class='secondary'>Connect</button><button id='btDisconnect' type='button' class='danger'>Disconnect</button></div></details>");
    fprintf(f, "<form id='btSaveTargetForm' method='post' action='/bt/device#bluetooth'><input id='btSaveTargetName' type='hidden' name='name'><input id='btSaveTargetType' type='hidden' name='type'><input id='btSaveTargetAddr' type='hidden' name='bdaddr'><div class='actions'><button type='submit' class='secondary'>Save paired target</button></div><div class='help'>Saves the connected Bluetooth target so scripts can be stored as reusable commands.</div></form></div>");
    fprintf(f, "<div class='panel'><h3>Keyboard</h3><div class='help'>Click keys or enable forwarding to type from your physical keyboard. Shift / Ctrl / Alt / Win are sticky — click one then click the target key.</div>");
    fprintf(f, "<div class='actions kb-fwd'><button id='btFwdToggle' type='button' class='secondary'>Forward my keyboard</button><button id='btReleaseAll' type='button' class='danger' style='margin-left:auto'>Release all</button></div>");
    fprintf(f, "<div class='kb-panel'>");
    /* F-row */
    fprintf(f, "<div class='kb-row'>");
    fprintf(f, "<button class='kb-key kb-15' data-kb='escape'>Esc</button>");
    fprintf(f, "<button class='kb-key' data-kb='f1'>F1</button><button class='kb-key' data-kb='f2'>F2</button><button class='kb-key' data-kb='f3'>F3</button><button class='kb-key' data-kb='f4'>F4</button>");
    fprintf(f, "<button class='kb-key' data-kb='f5'>F5</button><button class='kb-key' data-kb='f6'>F6</button><button class='kb-key' data-kb='f7'>F7</button><button class='kb-key' data-kb='f8'>F8</button>");
    fprintf(f, "<button class='kb-key' data-kb='f9'>F9</button><button class='kb-key' data-kb='f10'>F10</button><button class='kb-key' data-kb='f11'>F11</button><button class='kb-key' data-kb='f12'>F12</button>");
    fprintf(f, "<button class='kb-key' data-kb='insert'>Ins</button><button class='kb-key' data-kb='delete'>Del</button>");
    fprintf(f, "</div>");
    /* Number row */
    fprintf(f, "<div class='kb-row'>");
    fprintf(f, "<button class='kb-key' data-kb='grave'>`</button>");
    fprintf(f, "<button class='kb-key' data-kb='number1'>1</button><button class='kb-key' data-kb='number2'>2</button><button class='kb-key' data-kb='number3'>3</button><button class='kb-key' data-kb='number4'>4</button><button class='kb-key' data-kb='number5'>5</button><button class='kb-key' data-kb='number6'>6</button><button class='kb-key' data-kb='number7'>7</button><button class='kb-key' data-kb='number8'>8</button><button class='kb-key' data-kb='number9'>9</button><button class='kb-key' data-kb='number0'>0</button>");
    fprintf(f, "<button class='kb-key' data-kb='minus'>-</button><button class='kb-key' data-kb='equal'>=</button>");
    fprintf(f, "<button class='kb-key kb-2' data-kb='backspace'>⌫ Back</button>");
    fprintf(f, "<button class='kb-key' data-kb='home'>Home</button>");
    fprintf(f, "</div>");
    /* QWERTY row */
    fprintf(f, "<div class='kb-row'>");
    fprintf(f, "<button class='kb-key kb-15' data-kb='tab'>Tab ⇥</button>");
    fprintf(f, "<button class='kb-key' data-kb='q'>Q</button><button class='kb-key' data-kb='w'>W</button><button class='kb-key' data-kb='e'>E</button><button class='kb-key' data-kb='r'>R</button><button class='kb-key' data-kb='t'>T</button><button class='kb-key' data-kb='y'>Y</button><button class='kb-key' data-kb='u'>U</button><button class='kb-key' data-kb='i'>I</button><button class='kb-key' data-kb='o'>O</button><button class='kb-key' data-kb='p'>P</button>");
    fprintf(f, "<button class='kb-key' data-kb='leftbracket'>[</button><button class='kb-key' data-kb='rightbracket'>]</button><button class='kb-key' data-kb='backslash'>\\</button>");
    fprintf(f, "<button class='kb-key' data-kb='end'>End</button>");
    fprintf(f, "</div>");
    /* ASDF row */
    fprintf(f, "<div class='kb-row'>");
    fprintf(f, "<button class='kb-key kb-2' data-kb='capslock'>Caps</button>");
    fprintf(f, "<button class='kb-key' data-kb='a'>A</button><button class='kb-key' data-kb='s'>S</button><button class='kb-key' data-kb='d'>D</button><button class='kb-key' data-kb='f'>F</button><button class='kb-key' data-kb='g'>G</button><button class='kb-key' data-kb='h'>H</button><button class='kb-key' data-kb='j'>J</button><button class='kb-key' data-kb='k'>K</button><button class='kb-key' data-kb='l'>L</button>");
    fprintf(f, "<button class='kb-key' data-kb='semicolon'>;</button><button class='kb-key' data-kb='apostrophe'>'</button>");
    fprintf(f, "<button class='kb-key kb-225' data-kb='enter'>Enter ↵</button>");
    fprintf(f, "<button class='kb-key' data-kb='pageup'>PgUp</button>");
    fprintf(f, "</div>");
    /* ZXCV row */
    fprintf(f, "<div class='kb-row'>");
    fprintf(f, "<button class='kb-key kb-225 kb-mod' data-kb='lshift'>⇧ Shift</button>");
    fprintf(f, "<button class='kb-key' data-kb='z'>Z</button><button class='kb-key' data-kb='x'>X</button><button class='kb-key' data-kb='c'>C</button><button class='kb-key' data-kb='v'>V</button><button class='kb-key' data-kb='b'>B</button><button class='kb-key' data-kb='n'>N</button><button class='kb-key' data-kb='m'>M</button>");
    fprintf(f, "<button class='kb-key' data-kb='comma'>,</button><button class='kb-key' data-kb='period'>.</button><button class='kb-key' data-kb='slash'>/</button>");
    fprintf(f, "<button class='kb-key kb-225 kb-mod' data-kb='rshift'>⇧ Shift</button>");
    fprintf(f, "<button class='kb-key' data-kb='up'>▲</button>");
    fprintf(f, "<button class='kb-key' data-kb='pagedown'>PgDn</button>");
    fprintf(f, "</div>");
    /* Bottom row: modifiers + space */
    fprintf(f, "<div class='kb-row'>");
    fprintf(f, "<button class='kb-key kb-15 kb-mod' data-kb='lctrl'>Ctrl</button>");
    fprintf(f, "<button class='kb-key kb-15 kb-mod' data-kb='lwin'>Win</button>");
    fprintf(f, "<button class='kb-key kb-2 kb-mod' data-kb='lalt'>Alt</button>");
    fprintf(f, "<button class='kb-key kb-sp' data-kb='space'>Space</button>");
    fprintf(f, "<button class='kb-key kb-2 kb-mod' data-kb='ralt'>Alt</button>");
    fprintf(f, "<button class='kb-key kb-15 kb-mod' data-kb='rwin'>Win</button>");
    fprintf(f, "<button class='kb-key kb-15 kb-mod' data-kb='rctrl'>Ctrl</button>");
    fprintf(f, "<button class='kb-key' data-kb='left'>◀</button><button class='kb-key' data-kb='down'>▼</button><button class='kb-key' data-kb='right'>▶</button>");
    fprintf(f, "</div>");
    fprintf(f, "</div>"); /* kb-panel */
    fprintf(f, "<input id='btCode' type='hidden' value=''>");
    fprintf(f, "<div class='actions' style='margin-top:10px'><button id='btEnterTest' type='button' class='secondary'>Test Enter</button></div>");
    fprintf(f, "<div class='save-script-box'><h3>Text block</h3><label>Text to type</label><textarea id='btTextBlock' class='textarea-tall' spellcheck='false' placeholder='Paste text here'></textarea><div class='actions'><button id='btTextSend' type='button'>Send text</button><button id='btTextClear' type='button' class='secondary'>Clear</button></div></div>");
    fprintf(f, "<div class='callout' style='margin-top:14px'><strong>Reliable text sending</strong> The background keyboard helper types TEXT script lines as exact press-and-release pairs. If it is not running, the page falls back to slower key reports.</div><div class='actions'><button id='btRuntimeRefresh' type='button' class='secondary'>Check text helper</button></div><pre id='btRuntimeStatus' class='mini'>Text helper status has not loaded yet.</pre>");
    fprintf(f, "<div class='save-script-box'><h3>Mouse mode</h3><div class='help'>The current Harmony Bluetooth HAL rejects mouse HID profile and mouse report probes, so a real trackpad cannot be enabled from this firmware path yet.</div><div class='preview' style='height:180px;display:grid;place-items:center;color:var(--muted)'>Mouse HID unavailable</div></div>");
    fprintf(f, "<h3 style='margin-top:18px'>Keyboard script</h3><div class='bt-script-layout'><div><label>Script</label><textarea id='btScript' class='textarea-tall' spellcheck='false' placeholder='TEXT hello from harmony&#10;WAIT 300&#10;KEY enter&#10;COMBO ctrl+l&#10;TEXT https://home-assistant.io&#10;KEY enter'></textarea></div><div class='bt-script-tools'><div class='callout'><strong>Script examples</strong>TEXT words, KEY enter, COMBO ctrl+l, WAIT 500. Bare key names are treated as KEY lines. TEXT uses the accurate text helper when available.</div><label>Pause between keys (ms)</label><input id='btScriptDelay' inputmode='numeric' value='35'><div class='actions'><button id='btScriptPreviewBtn' type='button' class='secondary'>Preview script</button><button id='btScriptRun' type='button'>Run script</button><button id='btScriptStop' type='button' class='danger'>Stop script</button></div>");
    if (btinv.device_count > 0) {
        fprintf(f, "<div class='save-script-box'><label>Save this script to</label><select id='btScriptDevice'>");
        bt_device_options(f, &btinv);
        fprintf(f, "</select><label>Command name</label><input id='btScriptCommandName' placeholder='Open YouTube'><div class='actions'><button id='btSaveScriptCommand' type='button' class='secondary'>Save as command</button></div></div>");
    }
    fprintf(f, "</div></div><pre id='btScriptPreview' class='mini' style='margin-top:12px'>Paste a script to preview or run.</pre></div></div>");
    fprintf(f, "<div class='panel'><h3>Bluetooth log</h3><pre id='btLog' class='mini'>Ready. Start pairing mode, then pair from the target device.</pre></div>");
    bt_saved_devices_panel(f, &btinv);
    fprintf(f, "</section>");
}

static void system_panel(FILE *f) {
    char info[8192], logs[8192], last_boot[8192];
    int cloud_blocked = load_cloud_blocker();
    struct webui_auth_config auth;
    load_webui_auth(&auth);
    run_cmd("echo '--- uname ---'; uname -a; echo; echo '--- memory ---'; cat /proc/meminfo; echo; echo '--- mounts ---'; mount; echo; echo '--- processes ---'; ps", info, sizeof(info));
    run_cmd(SYSTEM_RAM_LOG_SECTIONS, logs, sizeof(logs));
    run_cmd(SYSTEM_BREADCRUMB_SECTION, last_boot, sizeof(last_boot));
    fprintf(f, "<section id='view-system' data-view='system' class='section'><div class='section-head'><div><h2>System</h2><div class='section-lead'>Check device information, read logs, or reboot when a saved change needs it.</div></div></div>");
    fprintf(f, "<div class='grid'><details><summary>System information</summary><pre>");
    html(f, info);
    fprintf(f, "</pre></details><details><summary>Logs</summary><pre>");
    html(f, logs[0] ? logs : "no matching logs");
    fprintf(f, "</pre></details><details><summary>Before the last reboot</summary><pre>");
    html(f, last_boot[0] ? last_boot : "no breadcrumb yet");
    fprintf(f, "</pre></details></div>");
    fprintf(f, "<div class='panel' style='margin-top:12px'><h3>Cloud blocker</h3><div class='help'>Make the Hub LAN-only while keeping local web, MQTT, Bluetooth, Wi-Fi recovery, discovery, and SSH control available. Blocking removes the WAN default route and intercepts paired-remote resource and sync commands before they can invoke Logitech services.</div><form method='post' action='/system#system'>");
    fprintf(f, "<label class='inline-check'><input type='checkbox' name='cloudBlocker' value='1' %s> Block Logitech cloud services</label>", cloud_blocked ? "checked" : "");
    fprintf(f, "<div class='help'>Current saved mode: <strong>%s</strong>. The egress route is updated immediately; rebooting also reloads the guarded Harmony handlers and background-task policy.</div>", cloud_blocked ? "blocked" : "allowed");
    fprintf(f, "<div class='actions'><button name='action' value='cloud' type='submit'>Save cloud blocker setting</button><button name='action' value='cloud_reboot' type='submit' class='secondary'>Save and reboot</button></div></form></div>");
    fprintf(f, "<div class='panel' style='margin-top:12px'><h3>Web UI sign-in</h3><div class='help'>Optional HTTP Basic authentication for every page, API call, and export. Leave it off for a trusted local-only hub, or enable it when the hub is reachable by guests or other devices.</div><form method='post' action='/system#system' autocomplete='off'>");
    fprintf(f, "<label class='inline-check'><input type='checkbox' name='authEnabled' value='1' %s> Require username and password</label>", auth.enabled ? "checked" : "");
    fprintf(f, "<div class='grid two'><div><label>Username</label><input name='authUsername' autocomplete='username' required value='");
    html(f, auth.username[0] ? auth.username : "admin");
    fprintf(f, "'><div class='help'>Use plain text without a colon.</div></div><div><label>New password</label><input name='authPassword' type='password' autocomplete='new-password' placeholder='Leave blank to keep current password'><div class='help'>Required the first time you enable sign-in.</div></div></div>");
    fprintf(f, "<div class='help'>Current mode: <strong>%s</strong>.</div>", auth.enabled ? "sign-in required" : "open on local network");
    fprintf(f, "<div class='actions'><button name='action' value='auth' type='submit'>Save sign-in setting</button></div></form></div>");
    fprintf(f, "<div class='panel' style='margin-top:12px'><div class='help'>Refresh Home Assistant discovery if new devices or commands do not appear after changes.</div><form method='post' action='/system#system'><div class='actions'><button name='action' value='rediscover' type='submit'>Refresh Home Assistant discovery</button><button name='action' value='reboot' type='submit' class='secondary'>Reboot hub</button></div></form></div></section>");
}

void render_page(int fd, const char *message) {
    struct mqtt_config mqtt;
    struct wifi_config wifi;
    FILE *f = fdopen(dup(fd), "w");
    if (!f) return;
    load_mqtt(&mqtt);
    load_wifi(&wifi);
    page_head(f, "Harmony Hub Control");
    if (message && message[0]) {
        fprintf(f, "<div class='msg'>");
        html(f, message);
        fprintf(f, "</div>");
    }
    status_panel(f, &mqtt);
    activity_panel(f);
    fprintf(f, "<section id='view-mqtt' data-view='mqtt' class='section'><div class='section-head'><div><h2>MQTT</h2><div class='section-lead'>Connect the hub to Home Assistant through MQTT. The hub can publish its state and listen for activity or IR commands.</div></div></div><div class='grid'>");
    mqtt_form(f, &mqtt);
    fprintf(f, "</div></section>");
    fprintf(f, "<section id='view-wifi' data-view='wifi' class='section'><div class='section-head'><div><h2>Wi-Fi</h2><div class='section-lead'>Change the network the hub joins. If the saved Wi-Fi stops working, hold the reset button to start the recovery access point.</div></div></div><div class='grid'>");
    wifi_form(f, &wifi);
    fprintf(f, "</div></section>");
    ir_control_panel(f);
    ir_panel(f);
    ir_lab_panel(f);
    bluetooth_panel(f);
    backup_panel(f);
    system_panel(f);
    page_end(f);
    fclose(f);
}

/* Compact result page with an explicit status, for form routes whose
 * failures must not read as success: the shell's postHubForm() trusts only
 * 2xx and shows the <div class='msg'> text either way. */
void render_message(int fd, const char *status, const char *message) {
    FILE *f = fdopen(dup(fd), "w");
    if (!f) return;
    fprintf(f,
        "HTTP/1.1 %s\r\nContent-Type: text/html; charset=utf-8\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n"
        "<!doctype html><html><head><meta charset='utf-8'><title>Harmony Hub Control</title></head><body>"
        "<div class='msg'>", status);
    html(f, message);
    fputs("</div><p><a href='/'>Back to Harmony Hub Control</a></p></body></html>", f);
    fclose(f);
}

