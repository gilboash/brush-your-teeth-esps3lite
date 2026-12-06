// Status page served at http://<hostname>.local/ (home network only). Read-only: it shows what the
// device itself knows (today, streak, this week's stars, last week, brush time, device health).
// History, snapshots and automations stay in Home Assistant.
#pragma once

static const char WEB_PAGE[] = R"HTML(<!doctype html>
<html lang="he" dir="rtl">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>צחצוח שיניים</title>
<style>
:root{--bg:#f4f6fb;--card:#fff;--text:#1b2033;--muted:#6b7390;--line:#e3e7f0;--off:#d5dae6}
@media (prefers-color-scheme:dark){:root{--bg:#0f1320;--card:#1a2033;--text:#eef1f8;--muted:#9aa3bc;--line:#2a3148;--off:#39415a}}
*{box-sizing:border-box}
body{margin:0;font:16px/1.4 system-ui,-apple-system,"Segoe UI",Arial,sans-serif;background:var(--bg);color:var(--text)}
main{max-width:980px;margin:0 auto;padding:20px 16px 32px}
header{display:flex;align-items:baseline;justify-content:space-between;gap:12px;flex-wrap:wrap;margin-bottom:6px}
h1{font-size:26px;margin:0}
.now{color:var(--muted);font-size:15px}
.rules{color:var(--muted);font-size:13px;margin:0 0 18px}
.grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(260px,1fr));gap:14px}
.kid{background:var(--card);border-radius:18px;padding:16px;border-top:6px solid var(--c);box-shadow:0 1px 3px rgba(0,0,0,.08)}
.top{display:flex;align-items:center;gap:12px}
.av{width:64px;height:64px;border-radius:50%;flex:none;display:grid;place-items:center;font-size:36px;
    background:color-mix(in srgb,var(--c) 22%,transparent);border:3px solid var(--c);overflow:hidden}
.av img{width:100%;height:100%;object-fit:cover}
.name{font-size:21px;font-weight:700}
.sub{color:var(--muted);font-size:13px}
.slots{display:flex;gap:8px;margin:14px 0 12px}
.slot{flex:1;border-radius:12px;padding:8px 10px;background:var(--off);color:var(--muted);font-weight:600;text-align:center}
.slot.on{background:var(--c);color:#fff}
.nums{display:grid;grid-template-columns:repeat(3,1fr);gap:6px;text-align:center;border-top:1px solid var(--line);padding-top:10px}
.n{font-size:24px;font-weight:700}
.l{color:var(--muted);font-size:12px}
footer{margin-top:20px;color:var(--muted);font-size:13px;display:flex;gap:16px;flex-wrap:wrap}
.err{color:#d8404a}
</style>
</head>
<body>
<main>
<header><h1>🪥 צחצוח שיניים</h1><span class="now" id="now"></span></header>
<p class="rules" id="rules"></p>
<div class="grid" id="kids"></div>
<footer id="dev"></footer>
</main>
<script>
const ANIMAL={bear:"🐻",bunny:"🐰",cat:"🐱",frog:"🐸",owl:"🦉"};
const PERIOD={morning:"עכשיו: חלון בוקר",evening:"עכשיו: חלון ערב",between:"עכשיו: בין החלונות (כוכב בונוס בלבד)",unknown:"השעון עוד לא מסונכרן"};
const esc=s=>String(s).replace(/[&<>"']/g,c=>({"&":"&amp;","<":"&lt;",">":"&gt;",'"':"&quot;","'":"&#39;"}[c]));
const ltr=x=>"\u2066"+x+"\u2069";  // keep times/numbers left-to-right inside Hebrew text
const mmss=s=>Math.floor(s/60)+":"+String(s%60).padStart(2,"0");
let photoVer=Date.now();
async function load(){
  try{
    const d=await (await fetch("/api/state",{cache:"no-store"})).json();
    document.getElementById("now").textContent=PERIOD[d.period]||"";
    document.getElementById("rules").textContent=
      `בוקר ${ltr(d.times.morning)} · ערב ${ltr(d.times.evening)} · עד 3 כוכבים ביום (בוקר, ערב ובונוס) · הכוכבים מתאפסים כל יום ראשון`;
    document.getElementById("kids").innerHTML=d.kids.map(k=>{
      const c="#"+k.color.toString(16).padStart(6,"0");
      const av=k.avatar==="photo"?`<img src="/avatar/${encodeURIComponent(k.id)}.jpg?v=${photoVer}" alt="">`:(ANIMAL[k.avatar]||"🙂");
      const s=k.known?k:{morning:false,evening:false,streak:"–",stars:"–",last_week:"–"};
      return `<section class="kid" style="--c:${c}">
        <div class="top"><div class="av">${av}</div>
          <div><div class="name">${esc(k.name)}</div><div class="sub">זמן צחצוח <bdi dir=ltr>${mmss(k.brush_seconds)}</bdi></div></div></div>
        <div class="slots"><div class="slot ${s.morning?"on":""}">☀️ בוקר</div><div class="slot ${s.evening?"on":""}">🌙 ערב</div></div>
        <div class="nums">
          <div><div class="n">🔥 ${s.streak}</div><div class="l">רצף</div></div>
          <div><div class="n">⭐ ${s.stars}</div><div class="l">השבוע</div></div>
          <div><div class="n">${s.last_week}</div><div class="l">שבוע שעבר</div></div>
        </div></section>`;}).join("");
    const v=d.device;
    document.getElementById("dev").innerHTML=
      `<span>🔋 ${v.battery>=0?v.battery+"%":"?"} ${v.usb_power?"· בחשמל":"· על סוללה"}</span>`+
      `<span>📶 <bdi dir=ltr>${v.rssi} dBm</bdi></span><span>בית חכם: ${v.mqtt?"מחובר":"<b class=err>מנותק</b>"}</span>`+
      `<span>גרסה ${esc(v.version)}</span>`;
  }catch(e){
    document.getElementById("now").innerHTML='<b class="err">אין חיבור לטיימר</b>';
  }
}
load();setInterval(load,15000);
</script>
</body>
</html>)HTML";
