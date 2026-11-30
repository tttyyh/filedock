(function () {
  "use strict";
  const $ = id => document.getElementById(id);
  const transport = new FileDockApi();
  const accountChannel = typeof BroadcastChannel === "function" ? new BroadcastChannel("filedock-account") : null;
  const state = {user: null, epoch: 0, view: "files", files: [], remote: [], fileRequest: 0, refreshRequest: 0, resumeTarget: null, trash: [], trashRequest: 0, trashEnabled: false};
  let register = false, toastTimer, searchTimer, modalSerial = 0;
  const queue = new FileDockUploadQueue({
    request: api,
    onChange: () => renderUploads(),
    onSettled: job => {
      if (!state.user || job.generation !== queue.generation) return;
      if (job.status === "done" && !job.notified) {
        job.notified = true;
        toast(job.file.name + " 已归档");
      }
      task(refresh)();
    }
  });
  function el(tag, cls, text) {
    const node = document.createElement(tag);
    if (cls) node.className = cls;
    if (text !== undefined) node.textContent = text;
    return node;
  }
  function icon(name) {
    const node = document.createElementNS("http://www.w3.org/2000/svg", "svg");
    const use = document.createElementNS(node.namespaceURI, "use");
    use.setAttribute("href", "#i-" + name);
    node.append(use); node.setAttribute("aria-hidden", "true");
    return node;
  }
  function bytes(n) {
    if (!n) return "0 B";
    const units = ["B", "KiB", "MiB", "GiB"];
    const p = Math.min(3, Math.floor(Math.log(n) / Math.log(1024)));
    return (n / Math.pow(1024, p)).toFixed(p ? 1 : 0) + " " + units[p];
  }
  function date(n) {
    return new Date(n * 1000).toLocaleString("zh-CN", {year: "numeric", month: "2-digit",
      day: "2-digit", hour: "2-digit", minute: "2-digit", hour12: false});
  }
  function toast(message) {
    clearTimeout(toastTimer);
    $("toast").textContent = message; $("toast").hidden = false;
    toastTimer = setTimeout(() => {$("toast").hidden = true;}, 4500);
  }
  function stoppedRequest() { return new DOMException("会话已切换", "AbortError"); }
  async function api(path, options = {}) {
    const epoch = state.epoch;
    try {
      const headers = {...options.headers};
      if (state.user) headers["X-FileDock-User"] = String(state.user.id);
      const value = await transport.request(path, {...options, headers});
      if (epoch !== state.epoch) throw stoppedRequest();
      $("connection-label").textContent = "本机服务已连接";
      return value;
    } catch (error) {
      if (error.status === 401 && state.user && epoch === state.epoch)
        showAuth(error.message.includes("其他页面") ? error.message :
          "登录已过期，请重新登录；未完成的上传保留在原账号中。");
      if (error.transient) $("connection-label").textContent = "连接暂时中断";
      throw error;
    }
  }
  function task(fn) {
    return async function () {
      try {return await fn.apply(this, arguments);}
      catch (error) {if (error.name !== "AbortError" && error.status !== 401) toast(error.message);}
    };
  }
  function clearUserState() {
    ++state.epoch; ++state.fileRequest; ++state.refreshRequest; ++state.trashRequest;
    state.user = null; state.remote = []; state.files = []; state.trash = []; state.resumeTarget = null;
    clearTimeout(searchTimer);
    queue.reset();
    $("file-list").replaceChildren(); $("share-list").replaceChildren(); $("activity-list").replaceChildren(); $("trash-list").replaceChildren();
    $("search").value = ""; $("type-filter").value = "all"; $("file-sort").value = "newest";
    $("modal").close(); ++modalSerial;
    $("transfer-mini").hidden = true;
  }
  function showAuth(message = "") {
    clearUserState();
    $("workspace").hidden = true; $("auth-view").hidden = false;
    authMode(false); $("auth-error").textContent = message;
  }
  function enterWorkspace(user) {
    clearUserState(); state.user = user;
    $("auth-view").hidden = true; $("workspace").hidden = false;
    $("username").textContent = user.username;
    $("avatar").textContent = user.username[0].toUpperCase();
  }
  function announceAccount(id) {
    if (accountChannel) accountChannel.postMessage({userId: id});
  }
  if (accountChannel) accountChannel.onmessage = event => {
    const id = event.data && event.data.userId;
    if (state.user && id !== state.user.id)
      showAuth("账号已在其他页面退出或切换，请重新登录；未完成任务仍保留在原账号中。");
  };
  function authMode(value) {
    register = value;
    $("tab-register").classList.toggle("selected", value);
    $("tab-login").classList.toggle("selected", !value);
    $("auth-title").textContent = value ? "创建你的资料空间" : "登录你的空间";
    $("auth-submit").textContent = value ? "创建账号并进入 →" : "登录空间 →";
    $("auth-password").autocomplete = value ? "new-password" : "current-password";
    $("auth-error").textContent = "";
  }
  $("tab-login").onclick = () => authMode(false);
  $("tab-register").onclick = () => authMode(true);
  $("auth-form").onsubmit = async event => {
    event.preventDefault(); $("auth-submit").disabled = true; $("auth-error").textContent = "";
    try {
      const data = await api(register ? "/api/register" : "/api/login", {method: "POST",
        json: {username: $("auth-user").value.trim(), password: $("auth-password").value}});
      $("auth-password").value = "";
      enterWorkspace(data.user); announceAccount(data.user.id); setView("files"); await refresh();
    } catch (error) {if (error.name !== "AbortError") $("auth-error").textContent = error.message;}
    finally {$("auth-submit").disabled = false;}
  };
  $("logout").onclick = task(async () => {
    $("logout").disabled = true; queue.pauseAll();
    try {await api("/api/logout", {method: "POST"}); announceAccount(null); showAuth(); $("auth-user").value = ""; toast("已退出登录");}
    finally {$("logout").disabled = false;}
  });
  function setView(view) {
    if (view === "trash" && !state.trashEnabled) {toast("请重启 FileDock 服务以使用回收站。"); return;}
    state.view = view;
    for (const name of ["files", "uploads", "shares", "activity", "trash"]) $(name + "-view").hidden = name !== view;
    document.querySelectorAll(".nav").forEach(n => n.classList.toggle("active", n.dataset.view === view));
    const titles = {files: "每一份资料，都有位置。", uploads: "每一次传输，都有进度。",
      shares: "分享有期限，管理有入口。", activity: "看见每一次积累。", trash: "误删的资料，还有机会回来。"};
    const names = {files: "全部资料", uploads: "传输任务", shares: "我的分享", activity: "最近活动", trash: "回收站"};
    $("crumb").textContent = names[view]; $("page-title").textContent = titles[view];
    $("page-subtitle").textContent = view === "files" ? "收好文档、代码与灵感，下次需要时轻松找到。" :
      view === "uploads" ? "暂停后可继续；刷新页面后，选择同一份原文件恢复。" :
      view === "shares" ? "可以重新生成链接，也可以随时撤销分享。" : view === "trash" ? "先保留，再决定；恢复资料或主动释放空间。" : "归档、整理与分享，都有记录可查。";
    if (view === "uploads") renderUploads();
    if (view === "shares") task(loadShares)();
    if (view === "activity") task(loadActivity)();
    if (view === "trash") task(loadTrash)();
    renderMini();
  }
  document.querySelectorAll("[data-view]").forEach(n => {n.onclick = () => setView(n.dataset.view);});
  const picker = $("file-picker");
  function chooseFiles(expected = null) {
    state.resumeTarget = expected; picker.multiple = !expected; picker.value = ""; picker.click();
  }
  for (const id of ["choose-top", "choose-upload"]) $(id).onclick = () => chooseFiles();
  $("dropzone").onclick = () => chooseFiles();
  $("dropzone").onkeydown = event => {
    if (event.key === "Enter" || event.key === " ") {event.preventDefault(); chooseFiles();}
  };
  for (const name of ["dragenter", "dragover"]) $("dropzone").addEventListener(name, e => {
    e.preventDefault(); $("dropzone").classList.add("dragging");
  });
  for (const name of ["dragleave", "drop"]) $("dropzone").addEventListener(name, e => {
    e.preventDefault(); $("dropzone").classList.remove("dragging");
  });
  $("dropzone").addEventListener("drop", event => addFiles(event.dataTransfer.files));
  picker.onchange = () => {const target = state.resumeTarget; state.resumeTarget = null; addFiles(picker.files, target); picker.value = "";};
  picker.addEventListener("cancel", () => {state.resumeTarget = null;});
  function addFiles(files, expected = null) {
    if (!state.user) return;
    for (const file of files) {
      try {queue.enqueue(file, expected);}
      catch (error) {toast(error.message);}
      if (expected) break;
    }
  }
  $("mini-open").onclick = () => setView("uploads");
  $("pause-all").onclick = () => queue.pauseAll();
  $("resume-all").onclick = () => queue.resumeAll();
  $("clear-completed").onclick = () => queue.clearCompleted();
  $("refresh").onclick = task(async () => {
    $("refresh").disabled = true;
    try {
      await refresh();
      if (state.view === "shares") await loadShares();
      if (state.view === "activity") await loadActivity();
      toast("资料已刷新");
    } finally {$("refresh").disabled = false;}
  });
  $("search").oninput = () => {clearTimeout(searchTimer); searchTimer = setTimeout(task(loadFiles), 180);};
  $("type-filter").onchange = $("file-sort").onchange = renderFiles;
  async function refresh() {
    if (!state.user) return;
    const epoch = state.epoch, request = ++state.refreshRequest;
    const [stats, pending] = await Promise.all([api("/api/stats"), api("/api/uploads")]);
    if (epoch !== state.epoch || request !== state.refreshRequest) return;
    state.remote = pending.uploads;
    $("stat-files").replaceChildren(document.createTextNode(stats.files + " "), el("small", "", "份"));
    const size = bytes(stats.used_bytes).split(" ");
    $("stat-size").replaceChildren(document.createTextNode(size[0] + " "), el("small", "", size[1]));
    $("stat-shares").replaceChildren(document.createTextNode(stats.shares + " "), el("small", "", "个"));
    $("nav-count").textContent = stats.files;
    $("nav-trash").textContent = stats.trash_files || 0;
    $("storage-label").textContent = bytes(stats.used_bytes) + " / " + bytes(stats.quota_bytes);
    $("storage-progress").value = stats.used_bytes + stats.reserved_bytes;
    $("storage-progress").max = stats.quota_bytes;
    const notes = [];
    if (stats.trash_bytes) notes.push("包含回收站 " + bytes(stats.trash_bytes));
    if (stats.reserved_bytes) notes.push("另有 " + bytes(stats.reserved_bytes) + " 为上传预留");
    $("storage-note").textContent = notes.length ? notes.join("；") + "。" : "让资料有序，让寻找简单。";
    await loadFiles(); renderUploads();
    if (state.view === "trash") await loadTrash();
  }
  function kind(name) {
    const extension = name.split(".").pop().toLowerCase();
    if (["pdf","doc","docx","ppt","pptx","xls","xlsx","txt","md","csv"].includes(extension)) return "document";
    if (["png","jpg","jpeg","gif","webp","svg","bmp"].includes(extension)) return "image";
    if (["cpp","c","h","hpp","py","js","ts","json","java","cs","rs","go","html","css"].includes(extension)) return "code";
    return "other";
  }
  function fileIcon(name) {
    const type = kind(name), node = el("span", "file-icon " + (type === "document" ? "pdf" : type));
    node.append(icon("file")); return node;
  }
  function button(text, action, cls = "") {
    const node = el("button", cls, text); node.type = "button"; node.onclick = task(action); return node;
  }
  async function loadFiles() {
    const request = ++state.fileRequest;
    const search = $("search").value;
    const data = await api("/api/files?q=" + encodeURIComponent(search));
    if (request !== state.fileRequest || search !== $("search").value || !state.user) return;
    state.files = data.files; renderFiles();
  }
  function renderFiles() {
    const type = $("type-filter").value, sort = $("file-sort").value;
    const files = state.files.filter(f => type === "all" || kind(f.name) === type);
    files.sort(sort === "name" ? (a,b) => a.name.localeCompare(b.name, "zh-CN", {numeric: true, sensitivity: "base"}) :
      sort === "size" ? (a,b) => b.size - a.size || a.name.localeCompare(b.name) :
      (a,b) => b.created_at - a.created_at || b.id.localeCompare(a.id));
    $("file-total").textContent = files.length;
    $("file-list").replaceChildren(); $("empty-files").hidden = files.length > 0;
    const filtering = $("search").value || type !== "all";
    $("empty-files").querySelector("h3").textContent = filtering ? "没有找到匹配的资料" : "从第一份资料开始";
    $("empty-files").querySelector("p").textContent = filtering ? "换个关键词或文件类型，试试能否找到。" : "上传一份文档或代码，让这里成为你的资料小站。";
    for (const file of files) {
      const row = el("tr"); row.dataset.fileId = file.id;
      const name = el("td"), holder = el("div", "file-name");
      holder.append(fileIcon(file.name), el("b", "", file.name)); holder.title = file.name; name.append(holder);
      const actions = el("div", "row-actions"), download = el("a", "", "下载");
      download.href = "/api/files/" + file.id + "/download";
      actions.append(download, button("分享", () => share(file)), button("重命名", () => rename(file)),
        button("校验信息", () => checksum(file)), button("删除", () => remove(file), "danger"));
      const cell = el("td", "right"); cell.append(actions);
      row.append(name, el("td", "file-size", bytes(file.size)), el("td", "file-date", date(file.created_at)), cell);
      $("file-list").append(row);
    }
  }
  function modal(options) {
    const serial = ++modalSerial, epoch = state.epoch;
    $("modal-title").textContent = options.title;
    $("modal-description").textContent = options.description || "";
    $("modal-label").textContent = options.label || ""; $("modal-field-label").hidden = !options.label;
    const input = $("modal-input");
    input.type = options.type || "text"; input.value = options.value || ""; input.readOnly = !!options.readOnly;
    input.required = !!options.label; input.maxLength = options.readOnly ? 2000 : 240;
    input.removeAttribute("min"); input.removeAttribute("max");
    if (options.type === "number") {input.min = "1"; input.max = "168";}
    $("modal-error").textContent = ""; $("modal-submit").textContent = options.submit || "确定";
    $("modal-submit").disabled = false; $("modal-submit").classList.toggle("danger", !!options.danger);
    $("modal-form").onsubmit = async event => {
      event.preventDefault(); $("modal-submit").disabled = true;
      $("modal-error").textContent = "";
      try {
        const next = await options.action(input.value);
        if (serial !== modalSerial || epoch !== state.epoch) return;
        if (!options.keepOpen) $("modal").close();
        if (next) modal(next);
      } catch (error) {
        if (serial === modalSerial && epoch === state.epoch && error.name !== "AbortError") $("modal-error").textContent = error.message;
      } finally {if (serial === modalSerial) $("modal-submit").disabled = false;}
    };
    if (!$("modal").open) $("modal").showModal();
    if (options.label) input.focus();
  }
  $("modal-close").onclick = $("modal-cancel").onclick = () => {$("modal").close(); ++modalSerial;};
  function linkModal(data) {
    const link = location.origin + data.url;
    return {title: "分享链接已生成", description: "有效期至 " + date(data.expires_at) +
      "。当前链接仅在这台电脑上有效。关闭后可在“我的分享”中重新生成。", label: "分享链接", value: link,
      readOnly: true, submit: "复制链接", keepOpen: true, action: async () => {
        try {await navigator.clipboard.writeText(link); toast("链接已复制"); $("modal").close();}
        catch (_) {$("modal-input").select(); throw new Error("请选中链接后按 Ctrl+C 复制。");}
      }};
  }
  function share(file) {
    modal({title: "分享这份资料", description: file.name + "。当前为本机分享，其他电脑暂时无法打开。",
      label: "有效时长（1–168 小时）", type: "number", value: "24", submit: "生成分享链接", action: async value => {
        const result = await api("/api/files/" + file.id + "/shares", {method: "POST", json: {hours: Number(value)}});
        task(refresh)(); return linkModal(result);
      }});
  }
  function rename(file) {
    modal({title: "重命名资料", label: "文件名称", value: file.name, submit: "保存名称", action: async name => {
      await api("/api/files/" + file.id, {method: "PATCH", json: {name}}); await refresh(); toast("名称已更新");
    }});
  }
  function checksum(file) {
    modal({title: "文件校验信息", description: file.name + " · " + bytes(file.size) +
      "。下载后可用 Get-FileHash -Algorithm SHA256 检查是否一致。", label: "SHA-256",
      value: file.sha256, readOnly: true, submit: "关闭", action: async () => {}});
  }
  function remove(file) {
    if (!state.trashEnabled) {toast("请重启 FileDock 服务再删除资料，以启用可恢复的回收站。"); return;}
    modal({title: "移入回收站？", description: file.name + " 将暂时移出资料列表，相关分享立即失效。你可以在回收站恢复，文件仍占用空间。",
      submit: "移入回收站", danger: true, action: async () => {
        await api("/api/files/" + file.id, {method: "DELETE"}); await refresh(); toast("已移入回收站，可以恢复");
      }});
  }
  async function loadTrash() {
    if (!state.user || !state.trashEnabled) return;
    const request = ++state.trashRequest;
    const data = await api("/api/trash");
    if (request !== state.trashRequest || !state.user) return;
    state.trash = data.files;
    $("trash-list").replaceChildren(); $("trash-total").textContent = data.files.length;
    $("empty-trash").disabled = !data.files.length;
    if (!data.files.length) $("trash-list").append(el("p", "empty-compact", "回收站是空的。删除后的资料会先保留在这里。"));
    for (const file of data.files) {
      const row = el("div", "list-row trash-row"), detail = el("div", "detail");
      row.dataset.fileId = file.id;
      detail.append(el("b", "", file.name), el("small", "", bytes(file.size) + " · 移入时间 " + date(file.deleted_at)));
      const actions = el("div", "share-actions");
      actions.append(button("恢复", async () => {
        await api("/api/trash/" + file.id + "/restore", {method: "POST", timeout: 60000});
        await refresh(); toast("资料已恢复，原分享链接仍然失效");
      }, "secondary"), button("彻底删除", () => purge(file), "text-button danger"));
      row.append(fileIcon(file.name), detail, actions); $("trash-list").append(row);
    }
  }
  function purge(file) {
    modal({title: "彻底删除这份资料？", description: file.name + " 将永久删除，之后无法从回收站恢复。",
      submit: "彻底删除", danger: true, action: async () => {
        const result = await api("/api/trash/" + file.id, {method: "DELETE"});
        await refresh();
        toast(result.cleanup_pending ? "资料已彻底删除，部分磁盘空间将在服务重启后重试清理" : "资料已彻底删除");
      }});
  }
  $("empty-trash").onclick = () => {
    const snapshot = state.trash.slice();
    if (!snapshot.length) return;
    modal({title: "清空这 " + snapshot.length + " 份资料？", description: "仅永久删除当前列表中的资料；此操作无法恢复。之后新移入回收站的资料会保留。",
      submit: "确认清空", danger: true, action: async () => {
        let completed = 0, pending = false;
        try {
          for (const file of snapshot) {
            let result;
            try {result = await api("/api/trash/" + file.id, {method: "DELETE"});}
            catch (error) {if (error.status === 404) continue; throw error;}
            pending = pending || result.cleanup_pending; ++completed;
          }
        } catch (error) {
          await refresh();
          throw new Error("已确认彻底删除 " + completed + " 份；" + error.message + "。请检查刷新后的列表再重试。");
        }
        await refresh();
        toast(pending ? "当前列表已清空，部分磁盘空间将在服务重启后重试清理" : "当前列表中的资料已彻底删除");
      }});
  };
  async function loadShares() {
    const data = await api("/api/shares");
    $("share-list").replaceChildren();
    if (!data.shares.length) {$("share-list").append(el("p", "empty-compact", "还没有有效的分享，在资料列表中选择资料即可创建。")); return;}
    for (const share of data.shares) {
      const row = el("div", "list-row"), detail = el("div", "detail"); row.dataset.shareId = share.id;
      detail.append(el("b", "", share.name), el("small", "", "有效期至 " + date(share.expires_at)));
      const actions = el("div", "share-actions");
      actions.append(button("重新生成链接", () => modal({title: "重新生成分享链接？",
        description: "原链接会立即失效，有效期保持不变。请把新链接提供给需要下载的人。", submit: "生成新链接",
        action: async () => {
          const result = await api("/api/shares/" + share.id + "/rotate", {method: "POST"});
          task(loadShares)(); return linkModal(result);
        }}), "secondary"), button("撤销分享", async () => {
          await api("/api/shares/" + share.id, {method: "DELETE"}); await Promise.all([refresh(), loadShares()]); toast("分享已撤销");
        }, "text-button danger"));
      row.append(icon("link"), detail, actions); $("share-list").append(row);
    }
  }
  async function loadActivity() {
    const data = await api("/api/audit");
    $("activity-list").replaceChildren();
    const names = {register: "创建账号", login: "登录空间", upload: "上传资料", rename: "重命名资料",
      share: "创建分享", share_rotate: "重新生成分享链接", delete: "删除资料", trash: "移入回收站", restore: "恢复资料", purge: "彻底删除资料"};
    for (const item of data.events) {
      const row = el("div", "list-row"), detail = el("div", "detail");
      detail.append(el("b", "", names[item.action] || item.action), el("small", "", item.detail));
      row.append(icon(item.action.startsWith("share") ? "link" : item.action === "upload" ? "up" : "clock"),
        detail, el("time", "", date(item.created_at)));
      $("activity-list").append(row);
    }
  }
  const labels = {queued: "等待上传", hashing: "正在校验原文件", starting: "准备传输", uploading: "正在上传",
    retrying: "连接波动，正在重试", paused: "已暂停", completing: "正在核对完整文件", done: "上传完成",
    error: "上传未完成", cancelling: "正在取消", cancelled: "已取消"};
  function percent(job) {
    return job.status === "hashing" ? job.hashPercent : job.status === "done" ? 100 :
      job.file.size ? Math.floor(job.offset / job.file.size * 100) : 0;
  }
  function jobText(job) {
    if (job.status === "hashing") return labels.hashing + " · " + job.hashPercent + "%";
    if (job.status === "retrying") return labels.retrying + "（" + job.retries + "/2）";
    let text = labels[job.status] + " · " + bytes(job.offset || 0) + " / " + bytes(job.file.size);
    if (job.status === "uploading" && job.speed > 0) {
      const remaining = Math.ceil((job.file.size - job.offset) / job.speed);
      text += " · " + bytes(job.speed) + "/s" + (remaining > 0 ? " · 约剩 " + remaining + " 秒" : "");
    }
    return text;
  }
  function renderMini() {
    const job = queue.jobs.find(j => !["done","cancelled"].includes(j.status));
    $("transfer-mini").hidden = !job || !state.user || state.view === "uploads";
    if (job) {$("mini-name").textContent = job.file.name; $("mini-status").textContent = jobText(job); $("mini-progress").value = percent(job);}
  }
  function renderUploads() {
    const list = $("upload-list");
    const active = document.activeElement;
    const focusKey = active && active.dataset.taskKey, focusAction = active && active.dataset.taskAction;
    const jobs = queue.jobs.filter(j => j.status !== "cancelled");
    const known = new Set(jobs.filter(j => j.id).map(j => j.id));
    const passive = state.remote.filter(j => !known.has(j.id)).map(j => ({
      key: "remote-" + j.id, id: j.id, file: {name: j.name, size: j.size}, offset: j.offset,
      status: "paused", remote: true, expected: j, error: ""
    }));
    const pendingIds = new Set(state.remote.map(j => j.id));
    let pending = pendingIds.size;
    for (const job of jobs) if (!["done","cancelled"].includes(job.status) && (!job.id || !pendingIds.has(job.id))) ++pending;
    $("nav-pending").textContent = pending;
    const busy = jobs.filter(j => ["hashing","starting","uploading","retrying","queued"].includes(j.status)).length;
    const paused = jobs.filter(j => ["paused","error"].includes(j.status)).length;
    $("pause-all").disabled = !busy; $("resume-all").disabled = !paused;
    $("clear-completed").disabled = !jobs.some(j => j.status === "done");
    $("upload-summary").textContent = busy + " 个进行中 · " + (paused + passive.length) + " 个待继续";
    list.replaceChildren();
    if (!jobs.length && !passive.length) list.append(el("p", "empty-compact", "还没有传输任务，选择一份文件开始上传。"));
    function action(job, text, name, handler, cls = "") {
      const node = button(text, handler, "task-action " + cls);
      node.dataset.taskKey = String(job.key); node.dataset.taskAction = name; return node;
    }
    for (const job of jobs.concat(passive)) {
      const box = el("article", "task"); box.dataset.taskKey = String(job.key); box.dataset.status = job.status;
      const top = el("div", "task-top"), detail = el("div", "task-detail");
      detail.append(el("b", "", job.file.name), el("small", "", jobText(job))); top.append(fileIcon(job.file.name), detail);
      if (["hashing","starting","uploading","retrying","queued"].includes(job.status))
        top.append(action(job, "暂停", "pause", () => queue.pause(job)));
      if (["paused","error"].includes(job.status)) {
        const needsFile = job.remote || (job.expected && job.error);
        const resume = action(job, job.executing ? "暂停中" : needsFile ? "选择原文件继续" : "继续", "resume",
          () => needsFile ? chooseFiles(job.expected) : queue.resume(job));
        resume.disabled = !!job.executing; top.append(resume);
      }
      if (!["done","completing","cancelling"].includes(job.status))
        top.append(action(job, "取消", "cancel", async () => {
          if (job.remote) {await api("/api/uploads/" + job.id, {method: "DELETE"}); await refresh();}
          else await queue.cancel(job);
        }, "danger"));
      const progress = el("progress"); progress.max = 100; progress.value = percent(job);
      progress.setAttribute("aria-label", job.file.name + " " + (job.status === "hashing" ? "校验进度" : "上传进度"));
      box.append(top, progress);
      if (job.error) box.append(el("p", "error", job.error));
      list.append(box);
    }
    if (focusKey) {
      const buttons = Array.from(list.querySelectorAll("button")).filter(n => n.dataset.taskKey === focusKey);
      const replacement = buttons.find(n => n.dataset.taskAction === focusAction && !n.disabled) ||
        buttons.find(n => n.dataset.taskAction === "resume" && !n.disabled);
      if (replacement) replacement.focus({preventScroll: true});
      else {
        const card = Array.from(list.querySelectorAll(".task")).find(n => n.dataset.taskKey === focusKey);
        if (card) {card.tabIndex = -1; card.focus({preventScroll: true});}
      }
    }
    renderMini();
  }
  async function publicShare() {
    $("public-view").hidden = false;
    const token = location.pathname.slice(3);
    try {
      if (!/^[a-f0-9]{64}$/.test(token)) throw new Error("分享链接无效");
      const file = await api("/api/shared/" + token);
      $("public-name").textContent = file.name;
      $("public-info").textContent = bytes(file.size) + " · 有效期至 " + date(file.expires_at);
      $("public-download").href = "/api/shared/" + token + "/download"; $("public-download").hidden = false;
      $("public-hash").textContent = "SHA-256 " + file.sha256;
    } catch (error) {$("public-name").textContent = "这份分享暂时无法打开"; $("public-info").textContent = error.message;}
  }
  async function bootstrap() {
    $("retry-connection").hidden = true;
    try {
      const health = await api("/api/health");
      queue.chunkBytes = health.chunk_bytes; queue.maxBytes = health.max_file_bytes;
      state.trashEnabled = health.trash_supported === true;
      $("trash-nav").hidden = !state.trashEnabled;
      $("update-required").hidden = state.trashEnabled;
      try {const data = await api("/api/me"); enterWorkspace(data.user); setView("files"); await refresh();}
      catch (error) {
        showAuth();
        if (error.status === 401 && health.setup_required) authMode(true);
        else if (error.status !== 401) throw error;
      }
    } catch (error) {
      showAuth(error.message); $("retry-connection").hidden = false;
    }
  }
  $("retry-connection").onclick = bootstrap;
  if (location.pathname.startsWith("/s/")) publicShare(); else bootstrap();
})();
