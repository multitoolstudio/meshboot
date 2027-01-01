#pragma once
// Management page served in Wi-Fi mode. Works offline (the device's hotspot
// has no internet), so it only uses system fonts and inline CSS/JS.

static const char WEB_PAGE[] PROGMEM = R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>MeshBoot</title>
<style>
:root{--bg:#edf1f2;--card:#fff;--ink:#172a33;--muted:#5e7079;--line:#cbd5d9;--acc:#0f766e;--acc-ink:#fff;--bad:#b42318;--warn:#8a5a00;
--fam-meshtastic:#2f855a;--fam-meshcore:#2b6cb0;--fam-rnode:#6b46c1;--fam-unknown:#6b7780}
@media (prefers-color-scheme:dark){:root{--bg:#0e1b21;--card:#15262e;--ink:#e3ecef;--muted:#93a6ae;--line:#2a3e47;--acc:#2dd4bf;--acc-ink:#062a26;--bad:#f97066;--warn:#f5c26b}}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--ink);font:15px/1.45 system-ui,-apple-system,"Segoe UI",Roboto,sans-serif}
main{max-width:640px;margin:0 auto;padding:20px 16px 48px}
h1{font-size:24px;margin:0;letter-spacing:-.01em}
h2{font-size:17px;margin:28px 0 10px}
.sub{color:var(--muted);margin:2px 0 0}
.slots{display:flex;gap:4px;margin:18px 0 4px}
.slot{flex:1;height:34px;border-radius:6px;border:1px dashed var(--line);display:flex;align-items:center;justify-content:center;font-size:12px;color:var(--muted);overflow:hidden;white-space:nowrap;padding:0 6px}
.slot.used{border:0;color:#fff;background:var(--c)}
.meter{font-size:13px;color:var(--muted);font-variant-numeric:tabular-nums}
.p{background:var(--card);border:1px solid var(--line);border-radius:10px;margin:0 0 10px;border-left:5px solid var(--c)}
.p summary{list-style:none;cursor:pointer;display:flex;gap:12px;align-items:center;padding:12px 14px}
.p summary::-webkit-details-marker{display:none}
.p .who{flex:1;min-width:0}
.p .name{font-weight:600;font-size:16px;overflow-wrap:anywhere}
.p .fw{color:var(--muted);font-size:13px}
.p .note{color:var(--warn);font-size:13px;margin-top:2px}
.tag{font-size:12px;color:var(--acc);font-weight:600}
.body{padding:0 14px 14px;border-top:1px solid var(--line)}
.row{display:flex;flex-wrap:wrap;gap:8px;align-items:center;margin-top:12px}
button,.file{font:inherit;border-radius:8px;border:1px solid var(--line);background:var(--card);color:var(--ink);padding:8px 14px;cursor:pointer}
button.go{background:var(--acc);color:var(--acc-ink);border-color:var(--acc);font-weight:600}
button.del{color:var(--bad);border-color:currentColor;background:transparent}
button:disabled{opacity:.5;cursor:default}
button:focus-visible,summary:focus-visible,input:focus-visible,select:focus-visible{outline:3px solid var(--acc);outline-offset:2px}
input[type=text],select{font:inherit;padding:8px 10px;border-radius:8px;border:1px solid var(--line);background:var(--bg);color:var(--ink);min-width:0;flex:1}
input[type=file]{font-size:13px;max-width:100%}
label.chk{font-size:13px;color:var(--muted);display:flex;gap:6px;align-items:center}
.box{background:var(--card);border:1px solid var(--line);border-radius:10px;padding:14px}
.box p{margin:0 0 4px;color:var(--muted);font-size:14px}
.or{color:var(--muted);font-size:13px;margin:14px 0 0}
#msg{position:sticky;top:0;z-index:2;margin:0 -16px 12px;padding:10px 16px;font-size:14px;display:none}
#msg.ok{display:block;background:var(--acc);color:var(--acc-ink)}
#msg.err{display:block;background:var(--bad);color:#fff}
#msg.busy{display:block;background:var(--ink);color:var(--bg)}
.empty{color:var(--muted);padding:14px;border:1px dashed var(--line);border-radius:10px}
footer{margin-top:32px;display:flex;justify-content:space-between;align-items:center;color:var(--muted);font-size:13px}
</style></head><body><main>
<div id="msg" role="status" aria-live="polite"></div>
<h1>MeshBoot</h1>
<p class="sub" id="summary">Loading...</p>
<div class="slots" id="slots" aria-label="Firmware slots"></div>
<div class="meter" id="meter"></div>

<h2>Profiles</h2>
<div id="list"></div>

<h2>Add a profile</h2>
<div class="box">
<p>Upload firmware to create a profile with a fresh identity.</p>
<div class="row"><input type="text" id="newName" placeholder="Profile name (optional)" maxlength="40"></div>
<div class="row"><input type="file" id="newFile" accept=".bin"><button class="go" id="newBtn">Add profile</button></div>
<div class="row"><label class="chk"><input type="checkbox" id="newForce">Install even if unrecognised (custom firmware only)</label></div>
<p class="or" id="reuseTitle">Or reuse firmware that's already installed:</p>
<div class="row" id="reuseRow"><select id="reuseSel"></select><button id="reuseBtn">Add profile</button></div>
</div>

<footer><span id="ver"></span><button id="exitBtn">Leave Wi-Fi mode</button></footer>
</main>
<script>
const $=id=>document.getElementById(id);
const esc=s=>String(s??"").replace(/[&<>"']/g,c=>({"&":"&amp;","<":"&lt;",">":"&gt;",'"':"&quot;","'":"&#39;"}[c]));
const famColor=f=>`var(--fam-${["meshtastic","meshcore","rnode"].includes(f)?f:"unknown"})`;
const mb=b=>(b/1048576).toFixed(b<1048576?2:1)+" MB";
let S=null,busy=false,gone=false;

function say(text,kind){const m=$("msg");m.textContent=text;m.className=kind||"";}

async function api(path,opts){
  const r=await fetch(path,Object.assign({method:"POST",headers:{"X-MeshBoot":"1"}},opts||{}));
  let j={};try{j=await r.json()}catch(e){j={ok:false,message:"The device sent an unreadable reply."}}
  return j;
}

async function load(){
  S=await (await fetch("/api/state")).json();
  const free=S.slots.filter(s=>!s.used).length;
  $("summary").textContent=`${S.profiles.length} profile${S.profiles.length==1?"":"s"}, ${free} of ${S.slots.length} firmware slots free`;
  $("slots").innerHTML=S.slots.map(s=>{
    const fw=S.firmware.find(f=>f.slot==s.label);
    return fw?`<div class="slot used" style="--c:${famColor(fw.family)}" title="${esc(fw.familyLabel+" "+fw.version)}">${esc(fw.familyLabel)}</div>`
             :`<div class="slot" title="Free, ${mb(s.size)}">free</div>`;
  }).join("");
  $("meter").textContent=`Saved data uses ${mb(S.store.used)} of ${mb(S.store.total)}`;
  $("ver").textContent="Launcher "+S.version+" on "+S.board+(S.boardProblem?` (running without its board settings: ${S.boardProblem})`:"");
  if(S.unsaved){say("Data from the last session couldn't be saved because storage is full. Delete a profile to free space.","err")}
  $("list").innerHTML=S.profiles.length?S.profiles.map(row).join(""):
    `<div class="empty">No profiles yet. Upload a Meshtastic, MeshCore or RNode .bin below to create one.</div>`;
  const sel=$("reuseSel");
  sel.innerHTML=S.firmware.map(f=>`<option value="${esc(f.slot)}">${esc(f.familyLabel+" "+f.version)}</option>`).join("");
  $("reuseTitle").hidden=$("reuseRow").hidden=!S.firmware.length;
}

function row(p){
  const fw=S.firmware.find(f=>f.slot==p.slot);
  const fwText=fw?`${fw.familyLabel} ${fw.version}`:"No firmware";
  return `<details class="p" style="--c:${famColor(p.family)}">
<summary><div class="who"><div class="name">${esc(p.name)}</div>
<div class="fw">${esc(fwText)}, saved data ${mb(p.dataBytes||0)}${p.isDefault?' <span class="tag">starts at power-on</span>':""}</div>
${p.blocked?`<div class="note">${esc(p.note)}</div>`:""}</div>
<button class="go" data-act="boot" data-id="${p.id}" ${p.blocked?"disabled":""}>Start</button></summary>
<div class="body">
<div class="row"><input type="file" accept=".bin" id="f_${p.id}"><button data-act="update" data-id="${p.id}">Update firmware</button></div>
<div class="row"><label class="chk"><input type="checkbox" id="x_${p.id}">Install even if unrecognised (custom firmware only)</label></div>
<div class="row"><input type="text" id="n_${p.id}" value="${esc(p.name)}" maxlength="40" aria-label="Profile name"><button data-act="rename" data-id="${p.id}">Rename</button></div>
${p.bluetooth=="own"||p.bluetooth=="stock"?`<div class="row"><label class="chk"><input type="checkbox" data-bt="${p.id}" ${p.bluetooth=="own"?"checked":""}>Own Bluetooth address, so the phone keeps its pairing when you switch profiles</label></div>`:""}
<div class="row">${p.isDefault?"":`<button data-act="default" data-id="${p.id}">Start this at power-on</button>`}
<button class="del" data-act="delete" data-id="${p.id}">Delete profile</button></div>
</div></details>`;
}

function upload(qs,file){
  return new Promise(res=>{
    const x=new XMLHttpRequest(),fd=new FormData();
    fd.append("file",file,file.name);
    x.upload.onprogress=e=>{if(e.lengthComputable){const p=Math.round(e.loaded*100/e.total);
      say(p<100?`Uploading ${file.name}: ${p}%`:"Checking and installing. This takes up to a minute; keep this page open.","busy")}};
    x.onload=()=>{try{res(JSON.parse(x.responseText))}catch(e){res({ok:false,message:"The device sent an unreadable reply."})}};
    x.onerror=()=>res({ok:false,message:"Upload failed. Check you're still connected to the MeshBoot Wi-Fi."});
    x.open("POST","/api/upload?"+qs);x.setRequestHeader("X-MeshBoot","1");x.send(fd);
  });
}

// The device can still be busy right after an install, so a refresh that
// fails is retried before giving up. Buttons are re-enabled whatever happens:
// only the ones load() redraws would come back on their own.
async function reload(){
  for(let i=0;i<4;i++){
    try{await load();return true}catch(e){await new Promise(r=>setTimeout(r,700))}
  }
  say("Couldn't refresh this page; the device may still be busy. Reload to see the current state.","err");
  return false;
}

async function run(fn){
  if(busy)return;busy=true;
  document.querySelectorAll("button").forEach(b=>b.disabled=true);
  try{const r=await fn();if(r){say(r.message,r.ok?"ok":"err")}}
  finally{
    if(!gone){
      busy=false;
      document.querySelectorAll("button").forEach(b=>b.disabled=false);
      await reload();  // redraws the lists, including blocked profiles
    }
  }
}

document.addEventListener("click",e=>{
  const b=e.target.closest("button");if(!b||busy)return;
  const id=b.dataset.id,p=S&&S.profiles.find(x=>x.id==id);
  switch(b.dataset.act){
  case "boot":e.preventDefault();
    run(async()=>{const r=await api("/api/boot?profile="+id);
      if(r.ok){gone=true;say(`Starting ${p.name}. The Wi-Fi hotspot will turn off.`,"ok");return null}return r});break;
  case "update":{const f=$("f_"+id).files[0];if(!f){say("Choose a .bin file first.","err");return}
    run(()=>upload(`mode=update&profile=${id}&force=${$("x_"+id).checked?1:0}`,f));break}
  case "rename":run(()=>api(`/api/rename?profile=${id}&name=${encodeURIComponent($("n_"+id).value)}`));break;
  case "default":run(()=>api("/api/default?profile="+id));break;
  case "delete":if(confirm(`Delete "${p.name}"?\n\nIts identity, contacts, channels and settings are erased and can't be recovered. Its firmware is removed too if no other profile uses it.`))
    run(()=>api("/api/delete?profile="+id));break;
  }
});
document.addEventListener("change",e=>{
  const b=e.target.dataset.bt;if(!b||busy)return;
  run(()=>api(`/api/bluetooth?profile=${b}&own=${e.target.checked?1:0}`));
});
$("newBtn").onclick=()=>{const f=$("newFile").files[0];if(!f){say("Choose a .bin file first.","err");return}
  run(()=>upload("mode=new&force="+($("newForce").checked?1:0)+"&name="+encodeURIComponent($("newName").value),f))};
$("reuseBtn").onclick=()=>run(()=>api(`/api/create?slot=${encodeURIComponent($("reuseSel").value)}&name=${encodeURIComponent($("newName").value)}`));
$("exitBtn").onclick=()=>run(async()=>{await api("/api/exit");gone=true;say("Wi-Fi mode closed. The device is back at its menu.","ok");return null});
reload().catch(()=>say("Couldn't reach the device.","err"));
</script></body></html>)HTML";
