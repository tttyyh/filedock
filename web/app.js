(function () {
"use strict";
const $ = id => document.getElementById(id);
const state = {user:null, view:"files", files:[], remote:[], jobs:[], running:false, epoch:0, chunk:1048576, max:536870912};
let register = false, toastTimer, searchTimer;
function el(tag, cls, text) { const n=document.createElement(tag); if(cls)n.className=cls; if(text!==undefined)n.textContent=text; return n; }
function icon(name) { const svg=document.createElementNS("http://www.w3.org/2000/svg","svg");const use=document.createElementNS(svg.namespaceURI,"use");use.setAttribute("href","#i-"+name);svg.append(use);svg.setAttribute("aria-hidden","true");return svg; }
function bytes(n) { if(!n)return "0 B";const units=["B","KiB","MiB","GiB"];const p=Math.min(3,Math.floor(Math.log(n)/Math.log(1024)));return (n/Math.pow(1024,p)).toFixed(p?1:0)+" "+units[p]; }
function date(n) { return new Date(n*1000).toLocaleString("zh-CN",{month:"2-digit",day:"2-digit",hour:"2-digit",minute:"2-digit",hour12:false}); }
function toast(message) { clearTimeout(toastTimer);$("toast").textContent=message;$("toast").hidden=false;toastTimer=setTimeout(()=>{$("toast").hidden=true;},3500); }
async function api(path, options={}) {
  const config={credentials:"same-origin",...options,headers:{...options.headers}};
  if(config.json!==undefined){config.body=JSON.stringify(config.json);config.headers["Content-Type"]="application/json";delete config.json;}
  let res;
  try {res=await fetch(path,config);}catch(error){if(error.name==="AbortError")throw error;throw new Error("暂时无法连接服务。请确认 FileDock 仍在运行，然后重试。");}
  let data;try{data=await res.json();}catch(_){throw new Error("服务返回格式异常，请稍后重试");}
  if(!res.ok){const error=new Error(data.error||"操作失败");error.status=res.status;error.data=data;throw error;}
  return data;
}
function task(fn) { return async function(){try{await fn.apply(this,arguments);}catch(error){toast(error.message);if(error.status===401)showAuth();}}; }
function showAuth() {$("workspace").hidden=true;$("auth-view").hidden=false;$("transfer-mini").hidden=true;state.user=null;}
function showWorkspace(user) {
  state.user=user;$("auth-view").hidden=true;$("workspace").hidden=false;
  $("username").textContent=user.username;$("avatar").textContent=user.username[0].toUpperCase();
}
function authMode(value) {
  register=value;$("tab-register").classList.toggle("selected",value);$("tab-login").classList.toggle("selected",!value);
  $("auth-title").textContent=value?"创建你的资料空间":"登录你的空间";
  $("auth-submit").textContent=value?"创建账号并进入 →":"登录空间 →";
  $("auth-password").autocomplete=value?"new-password":"current-password";$("auth-error").textContent="";
}
$("tab-login").onclick=()=>authMode(false);$("tab-register").onclick=()=>authMode(true);
$("auth-form").onsubmit=async event=>{
  event.preventDefault();const button=$("auth-submit");button.disabled=true;$("auth-error").textContent="";
  try {
    const data=await api(register?"/api/register":"/api/login",{method:"POST",json:{username:$("auth-user").value.trim(),password:$("auth-password").value}});
    $("auth-password").value="";showWorkspace(data.user);await refresh();setView("files");
  } catch(error){$("auth-error").textContent=error.message;}finally{button.disabled=false;}
};
$("logout").onclick=task(async()=>{
  state.epoch++;for(const j of state.jobs){j.paused=true;if(j.controller)j.controller.abort();}
  await api("/api/logout",{method:"POST"});state.jobs=[];state.remote=[];state.files=[];showAuth();$("auth-user").value="";toast("已退出登录");
});
function setView(view) {
  state.view=view;for(const name of ["files","uploads","shares","activity"])$(name+"-view").hidden=name!==view;
  document.querySelectorAll(".nav").forEach(n=>n.classList.toggle("active",n.dataset.view===view));
  const names={files:"全部资料",uploads:"传输任务",shares:"我的分享",activity:"最近活动"};
  const titles={files:"每一份资料，都有位置。",uploads:"每一次传输，都有进度。",shares:"让需要的资料，恰好送达。",activity:"看见每一次积累。"};
  $("crumb").textContent=names[view];$("page-title").textContent=titles[view];
  $("page-subtitle").textContent=view==="files"?"收好文档、代码与灵感，下次需要时轻松找到。":view==="uploads"?"暂停一下也没关系，重新选择原文件就能接着传。":view==="shares"?"为分享设置期限，把控制权留在自己手中。":"归档、整理、分享，你的空间正在慢慢成形。";
  if(view==="uploads"){renderUploads();$("transfer-mini").hidden=true;}
  if(view==="shares")task(loadShares)();
  if(view==="activity")task(loadActivity)();
}
document.querySelectorAll("[data-view]").forEach(n=>n.onclick=()=>setView(n.dataset.view));
const picker=$("file-picker");
for(const id of ["choose-top","choose-upload"])$(id).onclick=()=>picker.click();
$("dropzone").onclick=()=>picker.click();
$("dropzone").onkeydown=e=>{if(e.key==="Enter"||e.key===" "){e.preventDefault();picker.click();}};
for(const event of ["dragenter","dragover"])$("dropzone").addEventListener(event,e=>{e.preventDefault();$("dropzone").classList.add("dragging");});
for(const event of ["dragleave","drop"])$("dropzone").addEventListener(event,e=>{e.preventDefault();$("dropzone").classList.remove("dragging");});
$("dropzone").addEventListener("drop",e=>addFiles(e.dataTransfer.files));
picker.onchange=()=>{addFiles(picker.files);picker.value="";};
$("mini-open").onclick=()=>setView("uploads");
$("search").oninput=()=>{clearTimeout(searchTimer);searchTimer=setTimeout(task(loadFiles),160);};
async function refresh() {
  const [stats,pending]=await Promise.all([api("/api/stats"),api("/api/uploads")]);
  state.remote=pending.uploads;$("stat-files").replaceChildren(document.createTextNode(stats.files+" "),el("small","","份"));
  const size=bytes(stats.used_bytes).split(" ");$("stat-size").replaceChildren(document.createTextNode(size[0]+" "),el("small","",size[1]));
  $("stat-shares").replaceChildren(document.createTextNode(stats.shares+" "),el("small","","个"));
  $("nav-count").textContent=stats.files;$("nav-pending").textContent=stats.uploads;
  $("storage-label").textContent=bytes(stats.used_bytes)+" / "+bytes(stats.quota_bytes);
  $("storage-progress").value=stats.used_bytes+stats.reserved_bytes;$("storage-progress").max=stats.quota_bytes;
  $("storage-note").textContent=stats.reserved_bytes?"另有 "+bytes(stats.reserved_bytes)+" 为未完成上传预留。":"让资料有序，让寻找简单。";
  await loadFiles();renderUploads();
}
function fileIcon(name) {
  const ext=name.split(".").pop().toLowerCase();const kind=["pdf","doc","docx","ppt","pptx"].includes(ext)?"pdf":["cpp","c","h","py","js","ts","json","zip"].includes(ext)?"code":["png","jpg","jpeg","webp","svg"].includes(ext)?"image":"";
  const box=el("span","file-icon "+kind);box.append(icon("file"));return box;
}
function button(text, fn, cls="") {const b=el("button",cls,text);b.type="button";b.onclick=task(fn);return b;}
async function loadFiles() {
  const search=$("search").value;
  const data=await api("/api/files?q="+encodeURIComponent(search));
  if(search!==$("search").value)return;
  state.files=data.files;$("file-total").textContent=data.files.length;
  $("file-list").replaceChildren();$("empty-files").hidden=!!data.files.length;
  $("empty-files").querySelector("h3").textContent=search?"没有找到匹配的资料":"从第一份资料开始";
  $("empty-files").querySelector("p").textContent=search?"试着换个关键词，或清空搜索。":"上传一份文档或代码，让这里成为你的资料小站。";
  for(const f of data.files){
    const row=el("tr"),name=el("td"),holder=el("div","file-name");holder.append(fileIcon(f.name),el("b","",f.name));holder.title=f.name;name.append(holder);
    const actions=el("div","row-actions");const download=el("a","","下载");download.href="/api/files/"+f.id+"/download";
    actions.append(download,button("分享",()=>share(f)),button("重命名",()=>rename(f)),button("校验值",()=>checksum(f)),button("删除",()=>remove(f),"danger"));
    const cell=el("td","right");cell.append(actions);row.append(name,el("td","",bytes(f.size)),el("td","",date(f.created_at)),cell);$("file-list").append(row);
  }
}
function modal(options) {
  $("modal-title").textContent=options.title;$("modal-description").textContent=options.description||"";
  $("modal-label").textContent=options.label||"";$("modal-field-label").hidden=!options.label;
  const input=$("modal-input");input.type=options.type||"text";input.value=options.value||"";input.readOnly=!!options.readOnly;
  input.required=!!options.label;input.maxLength=options.readOnly?2000:240;input.removeAttribute("min");input.removeAttribute("max");
  if(options.type==="number"){input.min="1";input.max="168";}
  $("modal-error").textContent="";$("modal-submit").textContent=options.submit||"确定";$("modal-submit").disabled=false;
  $("modal-submit").classList.toggle("danger",!!options.danger);
  $("modal-form").onsubmit=async e=>{
    e.preventDefault();$("modal-submit").disabled=true;$("modal-error").textContent="";
    try{const value=input.value;await options.action(value);if(!options.keepOpen)$("modal").close();}
    catch(error){$("modal-error").textContent=error.message;}finally{$("modal-submit").disabled=false;}
  };
  if(!$("modal").open)$("modal").showModal();
  if(options.label)setTimeout(()=>input.focus(),20);
}
$("modal-close").onclick=$("modal-cancel").onclick=()=>$("modal").close();
async function share(f){
  modal({title:"分享这份资料",description:f.name+" · 分享链接在有效期内可用于下载。当前版本运行于本机。",label:"有效时长（1–168 小时）",type:"number",value:"24",submit:"生成分享链接",action:async value=>{
    const data=await api("/api/files/"+f.id+"/shares",{method:"POST",json:{hours:Number(value)}});
    await refresh();const link=location.origin+data.url;
    setTimeout(()=>modal({title:"分享链接已生成",description:"有效期至 "+date(data.expires_at)+"。关闭后可在“我的分享”中撤销；链接本身只展示这一次。",label:"复制下面的链接",value:link,readOnly:true,submit:"复制链接",keepOpen:true,action:async()=>{
      try{await navigator.clipboard.writeText(link);toast("链接已复制");$("modal").close();}
      catch(_){$("modal-input").select();throw new Error("请选中链接后按 Ctrl+C 复制");}
    }}),0);
  }});
}
function rename(f){modal({title:"重命名资料",label:"文件名称",value:f.name,submit:"保存名称",action:async name=>{await api("/api/files/"+f.id,{method:"PATCH",json:{name}});await refresh();toast("名称已更新");}});}
function checksum(f){modal({title:"文件校验信息",description:f.name+" · "+bytes(f.size)+"。下载后可使用 Get-FileHash -Algorithm SHA256 检查是否一致。",label:"SHA-256",value:f.sha256,readOnly:true,submit:"关闭",action:async()=>{}});}
function remove(f){modal({title:"删除这份资料？",description:f.name+" 将从个人空间移除，相关分享也会失效。",submit:"确认删除",danger:true,action:async()=>{await api("/api/files/"+f.id,{method:"DELETE"});await refresh();toast("资料已删除");}});}
async function loadShares() {
  const data=await api("/api/shares");const list=$("share-list");list.replaceChildren();
  if(!data.shares.length){list.append(el("p","empty-compact","还没有有效的分享，在资料列表中选择一份资料即可创建。"));return;}
  for(const s of data.shares){
    const row=el("div","list-row"),detail=el("div","detail");detail.append(el("b","",s.name),el("small","","有效期至 "+date(s.expires_at)));
    row.append(icon("link"),detail,button("撤销分享",async()=>{await api("/api/shares/"+s.id,{method:"DELETE"});await refresh();await loadShares();toast("分享已撤销");},"text-button danger"));list.append(row);
  }
}
async function loadActivity() {
  const data=await api("/api/audit");$("activity-list").replaceChildren();
  const names={register:"创建账号",login:"登录空间",upload:"上传资料",rename:"重命名资料",share:"创建分享",delete:"删除资料"};
  for(const a of data.events){const row=el("div","list-row"),detail=el("div","detail");detail.append(el("b","",names[a.action]||a.action),el("small","",a.detail));row.append(icon(a.action==="share"?"link":a.action==="upload"?"up":"clock"),detail,el("time","",date(a.created_at)));$("activity-list").append(row);}
}
function addFiles(files){
  if(!state.user)return;
  let added=0;
  for(const file of files){
    if(file.size>state.max){toast(file.name+" 超过 512 MiB，暂不支持上传");continue;}
    if(state.jobs.some(j=>j.file.name===file.name&&j.file.size===file.size&&j.file.lastModified===file.lastModified&&!["done","cancelled","error","paused"].includes(j.status)))continue;
    state.jobs.push({file,status:"queued",offset:0,hashPercent:0,paused:false,epoch:state.epoch});added++;
  }
  if(added){renderUploads();processQueue();}
}
const labels={queued:"等待上传",hashing:"正在计算文件校验值",uploading:"正在上传",paused:"已暂停",completing:"正在核对完整文件",done:"上传完成",error:"上传未完成",cancelled:"已取消"};
function percent(j){return j.status==="hashing"?j.hashPercent:j.status==="done"?100:j.file.size?Math.floor(j.offset/j.file.size*100):0;}
function mini(j){if(state.view==="uploads"||!state.user)return;$("transfer-mini").hidden=false;$("mini-name").textContent=j.file.name;$("mini-status").textContent=labels[j.status]+" · "+percent(j)+"%";$("mini-progress").value=percent(j);}
function renderUploads(){
  const list=$("upload-list");list.replaceChildren();const jobs=state.jobs.filter(j=>j.status!=="cancelled");
  const known=new Set(jobs.filter(j=>j.id).map(j=>j.id));
  const passive=state.remote.filter(r=>!known.has(r.id)).map(r=>({id:r.id,file:{name:r.name,size:r.size},offset:r.offset,status:"paused",remote:true,epoch:state.epoch}));
  if(!jobs.length&&!passive.length){list.append(el("p","empty-compact","还没有传输任务，选择一份文件开始上传。"));return;}
  for(const j of jobs.concat(passive)){
    const box=el("article","task"),top=el("div","task-top"),detail=el("div","task-detail");
    detail.append(el("b","",j.file.name),el("small","",labels[j.status]+" · "+bytes(j.offset||0)+" / "+bytes(j.file.size)+(j.status==="hashing"?" · "+j.hashPercent+"%":"")));
    top.append(fileIcon(j.file.name),detail);
    if(["hashing","uploading","completing","queued"].includes(j.status))top.append(button("暂停",async()=>{j.paused=true;j.status="paused";if(j.controller)j.controller.abort();renderUploads();},"task-action"));
    if(["paused","error"].includes(j.status)){const resume=button(j.remote?"选择原文件继续":"继续",async()=>{
      if(j.remote){picker.click();return;}
      j.paused=false;j.status="queued";j.error="";renderUploads();processQueue();
    },"task-action");resume.disabled=!!j.executing;if(j.executing)resume.textContent="暂停中";top.append(resume);}
    if(j.status!=="done")top.append(button("取消",async()=>{
      j.paused=true;if(j.controller)j.controller.abort();
      if(j.id){
        try{await api("/api/uploads/"+j.id,{method:"DELETE"});}
        catch(error){if(error.status===409){j.status="done";await refresh();toast("该文件已完成上传，可在资料列表中管理");return;}throw error;}
      }
      j.status="cancelled";await refresh();
    },"task-action danger"));
    box.append(top);const progress=el("progress");progress.max=100;progress.value=percent(j);progress.setAttribute("aria-label",j.file.name+" 上传进度");box.append(progress);
    if(j.error)box.append(el("p","error",j.error));list.append(box);
  }
}
function interrupted(j){return j.paused||j.epoch!==state.epoch||j.status==="cancelled";}
async function upload(j){
  j.status="hashing";j.error="";renderUploads();const hash=new FileDockSHA256();
  for(let offset=0;offset<j.file.size;offset+=2097152){
    if(interrupted(j))return;
    hash.update(new Uint8Array(await j.file.slice(offset,offset+2097152).arrayBuffer()));
    j.hashPercent=Math.min(100,Math.floor((offset+2097152)/j.file.size*100));renderUploads();mini(j);
    await new Promise(resolve=>setTimeout(resolve,0));
  }
  if(interrupted(j))return;
  j.hash=hash.hex();j.controller=new AbortController();
  let meta;
  if(j.id){
    try{meta=await api("/api/uploads/"+j.id,{signal:j.controller.signal});}
    catch(error){if(error.status!==404)throw error;j.id=null;}
  }
  if(!meta)meta=await api("/api/uploads",{method:"POST",json:{name:j.file.name,size:j.file.size,sha256:j.hash},signal:j.controller.signal});
  if(meta.completed){j.status="done";j.offset=j.file.size;await refresh();return;}
  j.id=meta.id;j.offset=meta.offset;
  // A reselected file replaces a passive or paused copy of the same server task.
  for(const old of state.jobs){if(old!==j&&old.id===j.id)old.status="cancelled";}
  while(j.offset<j.file.size){
    if(interrupted(j))return;
    j.status="uploading";renderUploads();mini(j);const chunk=await j.file.slice(j.offset,j.offset+state.chunk).arrayBuffer();
    const digest=await crypto.subtle.digest("SHA-256",chunk);const chunkHash=Array.from(new Uint8Array(digest),x=>x.toString(16).padStart(2,"0")).join("");
    if(interrupted(j))return;
    j.controller=new AbortController();
    try {
      const response=await api("/api/uploads/"+j.id,{method:"PUT",body:chunk,headers:{"Content-Type":"application/octet-stream","Upload-Offset":String(j.offset),"X-Chunk-SHA256":chunkHash},signal:j.controller.signal});
      j.offset=response.offset;
    }catch(error){if(error.status===409&&Number.isInteger(error.data.offset)){j.offset=error.data.offset;continue;}throw error;}
  }
  if(interrupted(j))return;
  j.status="completing";renderUploads();mini(j);j.controller=new AbortController();
  await api("/api/uploads/"+j.id+"/complete",{method:"POST",signal:j.controller.signal});
  if(j.epoch!==state.epoch)return;j.status="done";j.offset=j.file.size;renderUploads();mini(j);await refresh();toast(j.file.name+" 已归档");
}
async function processQueue(){
  if(state.running)return;state.running=true;
  try {
    while(true){
      const j=state.jobs.find(item=>item.status==="queued"&&item.epoch===state.epoch&&!item.paused);if(!j)break;
      j.executing=true;
      try{await upload(j);}catch(error){
        if(j.epoch!==state.epoch||j.status==="cancelled")continue;
        if(j.paused||error.name==="AbortError")j.status="paused";
        else{j.status="error";j.error=error.message;}
        renderUploads();mini(j);
        if(error.status===401){showAuth();break;}
      }finally{j.executing=false;renderUploads();}
    }
  }finally{state.running=false;}
}
async function publicShare(){
  $("public-view").hidden=false;
  const token=location.pathname.slice(3);
  try{
    if(!/^[a-f0-9]{64}$/.test(token))throw new Error("分享链接无效");
    const f=await api("/api/shared/"+token);$("public-name").textContent=f.name;$("public-info").textContent=bytes(f.size)+" · 有效期至 "+date(f.expires_at);
    $("public-download").href="/api/shared/"+token+"/download";$("public-download").hidden=false;$("public-hash").textContent="SHA-256 "+f.sha256;
  }catch(error){$("public-name").textContent="这份分享暂时无法打开";$("public-info").textContent=error.message;}
}
(async()=>{
  if(location.pathname.startsWith("/s/")){await publicShare();return;}
  try{
    const health=await api("/api/health");state.chunk=health.chunk_bytes;state.max=health.max_file_bytes;
    try{const data=await api("/api/me");showWorkspace(data.user);await refresh();}
    catch(error){showAuth();if(error.status!==401)$("auth-error").textContent=error.message;}
  }catch(error){showAuth();$("auth-error").textContent=error.message;}
})();
})();
