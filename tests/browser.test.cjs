// Real Chromium + the compiled C++ service. All accounts and files are disposable fixtures.
"use strict";
const {test, before, after} = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const crypto = require("node:crypto");
const {spawn} = require("node:child_process");
const {once} = require("node:events");
const net = require("node:net");
const {chromium} = require("../build/browser-tools/node_modules/playwright");
const root = path.resolve(__dirname, "..");
const evidence = path.join(root, "build", "browser-evidence");
const password = "browser-test-password-123";
let browser, server, folder, log, base, counter = 0;
const pause = ms => new Promise(resolve => setTimeout(resolve, ms));
async function eventually(check, message, timeout = 15000) {
  const end = Date.now() + timeout;
  let last;
  while (Date.now() < end) {
    try {if (await check()) return;} catch (error) {last = error;}
    await pause(60);
  }
  throw new Error(message + (last ? ": " + last.message : ""));
}
async function freePort() {
  const probe = net.createServer();
  await new Promise((resolve, reject) => {probe.once("error", reject); probe.listen(0, "127.0.0.1", resolve);});
  const port = probe.address().port;
  await new Promise(resolve => probe.close(resolve));
  return port;
}
before(async () => {
  fs.mkdirSync(evidence, {recursive: true});
  folder = fs.mkdtempSync(path.join(root, "build", "browser-run-"));
  const port = await freePort(); base = "http://127.0.0.1:" + port;
  log = fs.openSync(path.join(evidence, "server.log"), "a");
  server = spawn(path.join(root, "build", "Release", "filedock.exe"),
    ["--port", String(port), "--data", path.join(folder, "data"), "--web", path.join(root, "web")],
    {stdio: ["ignore", log, log], windowsHide: true});
  await eventually(async () => {
    if (server.exitCode !== null) throw new Error("Server exited: " + fs.readFileSync(path.join(evidence, "server.log"), "utf8"));
    try {return (await fetch(base + "/api/health")).ok;} catch (_) {return false;}
  }, "FileDock did not start");
  browser = await chromium.launch({headless: true});
}, {timeout: 60000});
after(async () => {
  if (browser) await browser.close();
  if (server && server.exitCode === null) {
    const ended = once(server, "exit");
    server.kill();
    await ended;
  }
  if (log !== undefined) fs.closeSync(log);
  if (folder) {
    const resolved = path.resolve(folder);
    assert.equal(path.dirname(resolved), path.join(root, "build"));
    assert.ok(path.basename(resolved).startsWith("browser-run-"));
    fs.rmSync(resolved, {recursive: true, force: true});
  }
});
async function pageFor(t, mobile = false) {
  const context = await browser.newContext({
    viewport: mobile ? {width: 390, height: 844} : {width: 1365, height: 900},
    isMobile: mobile, hasTouch: mobile, acceptDownloads: true,
    permissions: ["clipboard-read", "clipboard-write"]
  });
  const page = await context.newPage();
  const errors = [];
  page.on("pageerror", error => errors.push(error.message));
  t.after(async () => {
    const name = t.name.replace(/[^a-z0-9]+/gi, "-").toLowerCase();
    try {await page.screenshot({path: path.join(evidence, name + ".png"), fullPage: true});}
    finally {await context.close();}
    assert.deepEqual(errors, [], "Uncaught page errors");
  });
  return page;
}
async function signup(page, navigate = true) {
  const username = "ui_" + (++counter) + "_" + crypto.randomBytes(3).toString("hex");
  if (navigate) await page.goto(base);
  await page.locator("#auth-view").waitFor({state: "visible"});
  await page.locator("#tab-register").click();
  await page.locator("#auth-user").fill(username);
  await page.locator("#auth-password").fill(password);
  await page.locator("#auth-submit").click();
  await page.locator("#workspace").waitFor({state: "visible"});
  return username;
}
async function choose(page, name, buffer, button = "#choose-top") {
  const opened = page.waitForEvent("filechooser");
  await page.locator(button).click();
  await (await opened).setFiles({name, mimeType: "application/octet-stream", buffer});
}
function row(page, name) {
  return page.locator("#file-list tr").filter({has: page.locator(".file-name b", {hasText: name})});
}
async function uploaded(page, name) {
  await eventually(async () => await row(page, name).count() === 1, "File not archived: " + name);
}
async function download(page, name) {
  const arrived = page.waitForEvent("download");
  await row(page, name).getByRole("link", {name: "下载", exact: true}).click();
  const item = await arrived;
  assert.equal(item.suggestedFilename(), name);
  return fs.readFileSync(await item.path());
}
async function json(page, uri) {
  const response = await page.request.get(base + uri);
  assert.equal(response.status(), 200);
  return response.json();
}

test("upload download and account login work through the page", {timeout: 45000}, async t => {
  const page = await pageFor(t);
  const user = await signup(page);
  const data = Buffer.from("课程笔记\nhello FileDock 📚\n", "utf8");
  await choose(page, "课程笔记.txt", data);
  await uploaded(page, "课程笔记.txt");
  assert.deepEqual(await download(page, "课程笔记.txt"), data);
  await page.locator("#logout").click();
  await page.locator("#auth-view").waitFor({state: "visible"});
  await page.locator("#auth-user").fill(user);
  await page.locator("#auth-password").fill(password);
  await page.locator("#auth-submit").click();
  await page.locator("#workspace").waitFor({state: "visible"});
  await uploaded(page, "课程笔记.txt");
});

test("search sorting type filtering and delete confirmation are usable", {timeout: 45000}, async t => {
  const page = await pageFor(t); await signup(page);
  const opened = page.waitForEvent("filechooser");
  await page.locator("#choose-top").click();
  await (await opened).setFiles([
    {name: "a-notes.txt", mimeType: "text/plain", buffer: Buffer.alloc(20, 65)},
    {name: "z-notes.md", mimeType: "text/plain", buffer: Buffer.alloc(200, 66)},
    {name: "picture.png", mimeType: "image/png", buffer: Buffer.alloc(300, 67)}
  ]);
  await eventually(async () => await page.locator("#file-list tr").count() === 3, "Batch did not complete");
  await page.locator("#type-filter").selectOption("document");
  assert.equal(await page.locator("#file-list tr").count(), 2);
  await page.locator("#file-sort").selectOption("name");
  assert.equal(await page.locator("#file-list .file-name b").first().innerText(), "a-notes.txt");
  await page.locator("#search").fill("z-");
  await eventually(async () => await page.locator("#file-list tr").count() === 1, "Search did not settle");
  assert.equal(await page.locator("#file-list .file-name b").first().innerText(), "z-notes.md");
  await page.locator("#search").fill("");
  await page.locator("#type-filter").selectOption("all");
  await eventually(async () => await page.locator("#file-list tr").count() === 3, "Search did not clear");
  await page.locator("#file-sort").selectOption("size");
  assert.equal(await page.locator("#file-list .file-name b").first().innerText(), "picture.png");
  await row(page, "a-notes.txt").getByRole("button", {name: "删除", exact: true}).click();
  await page.locator("#modal-cancel").click();
  assert.equal(await row(page, "a-notes.txt").count(), 1);
  await row(page, "a-notes.txt").getByRole("button", {name: "删除", exact: true}).click();
  await page.locator("#modal-submit").click();
  await eventually(async () => await row(page, "a-notes.txt").count() === 0, "Delete did not refresh the list");
});

test("pause and continue reuse the completed file hash", {timeout: 45000}, async t => {
  const page = await pageFor(t); await signup(page);
  let release, arrived;
  const gate = new Promise(resolve => {release = resolve;});
  const requestSeen = new Promise(resolve => {arrived = resolve;});
  let held = false, workers = 0;
  page.on("worker", () => {++workers;});
  await page.route("**/api/uploads/*", async route => {
    if (!held && route.request().method() === "PUT") {
      held = true; arrived(); await gate;
    }
    try {await route.continue();} catch (_) {}
  });
  await page.locator('[data-view="uploads"]').click();
  const content = Buffer.alloc(3 * 1048576, 68);
  await choose(page, "pause.bin", content, "#choose-upload");
  await requestSeen;
  await page.locator("#upload-list").getByRole("button", {name: "暂停", exact: true}).click();
  release();
  const resume = page.locator("#upload-list").getByRole("button", {name: "继续", exact: true});
  await eventually(() => resume.isEnabled(), "Pause did not settle");
  const before = workers;
  await resume.click();
  await eventually(async () => await page.locator('.task[data-status="done"]').count() === 1, "Continue failed");
  assert.equal(workers, before, "Continue unnecessarily rehashed the file");
  await page.locator('[data-view="files"]').click();
  await uploaded(page, "pause.bin");
  assert.deepEqual(await download(page, "pause.bin"), content);
});

test("reload resume rejects wrong content and continues from server progress", {timeout: 60000}, async t => {
  const page = await pageFor(t); await signup(page);
  let release, arrived, puts = 0, held = false;
  const gate = new Promise(resolve => {release = resolve;});
  const secondBlock = new Promise(resolve => {arrived = resolve;});
  const offsets = [];
  let resuming = false;
  await page.route("**/api/uploads/*", async route => {
    if (route.request().method() === "PUT") {
      if (resuming) offsets.push(Number(route.request().headers()["upload-offset"]));
      if (++puts === 2 && !held) {held = true; arrived(); await gate;}
    }
    try {await route.continue();} catch (_) {}
  });
  const content = Buffer.alloc(3 * 1048576, 69);
  await page.locator('[data-view="uploads"]').click();
  await choose(page, "original.bin", content, "#choose-upload");
  await secondBlock;
  await page.locator("#upload-list").getByRole("button", {name: "暂停", exact: true}).click();
  release();
  await eventually(async () => {
    const u = (await json(page, "/api/uploads")).uploads;
    return u.length === 1 && u[0].offset >= 1048576;
  }, "No committed progress");
  const expected = (await json(page, "/api/uploads")).uploads[0];
  await page.reload();
  await page.locator("#workspace").waitFor({state: "visible"});
  await page.locator('[data-view="uploads"]').click();
  await choose(page, "original.bin", Buffer.alloc(content.length, 70),
    '#upload-list button[data-task-action="resume"]');
  await eventually(async () => (await page.locator("#upload-list .error").innerText()).includes("内容校验不一致"), "Wrong original was not rejected");
  assert.equal((await json(page, "/api/uploads")).uploads.length, 1, "Wrong file created another task");
  resuming = true;
  await choose(page, "original.bin", content, '#upload-list button[data-task-action="resume"]');
  await eventually(async () => await page.locator('.task[data-status="done"]').count() === 1, "Original did not resume");
  assert.ok(offsets.length > 0 && offsets.every(n => n >= expected.offset), "Resumed from the beginning");
  await page.locator('[data-view="files"]').click();
  await uploaded(page, "original.bin");
  assert.deepEqual(await download(page, "original.bin"), content);
});

test("a transient upload connection failure retries automatically", {timeout: 45000}, async t => {
  const page = await pageFor(t); await signup(page);
  let attempts = 0;
  await page.route("**/api/uploads/*", async route => {
    if (route.request().method() === "PUT" && ++attempts === 1) {await route.abort("connectionreset"); return;}
    await route.continue();
  });
  const data = Buffer.alloc(1048576 + 20, 71);
  await choose(page, "retry.bin", data);
  await uploaded(page, "retry.bin");
  assert.ok(attempts >= 2);
  assert.deepEqual(await download(page, "retry.bin"), data);
});

test("cancel during initialization does not leave an invisible upload", {timeout: 45000}, async t => {
  const page = await pageFor(t); await signup(page);
  let release, arrived;
  const gate = new Promise(resolve => {release = resolve;});
  const initialized = new Promise(resolve => {arrived = resolve;});
  await page.route("**/api/uploads", async route => {
    if (route.request().method() === "POST") {arrived(); await gate;}
    await route.continue();
  });
  await page.locator('[data-view="uploads"]').click();
  await choose(page, "cancel.bin", Buffer.alloc(1048576, 72), "#choose-upload");
  await initialized;
  await page.locator("#upload-list").getByRole("button", {name: "取消", exact: true}).click();
  release();
  await eventually(async () => await page.locator("#upload-list .task").count() === 0, "Cancelled task remains");
  assert.equal((await json(page, "/api/uploads")).uploads.length, 0, "An invisible reservation remains");
});

test("expired session discards delayed data before another account logs in", {timeout: 45000}, async t => {
  const page = await pageFor(t); await signup(page);
  await choose(page, "private-old-account.txt", Buffer.from("private"));
  await uploaded(page, "private-old-account.txt");
  let release, arrived, held = false;
  const gate = new Promise(resolve => {release = resolve;});
  const lateResponse = new Promise(resolve => {arrived = resolve;});
  await page.route("**/api/files?*", async route => {
    if (!held) {
      held = true;
      const response = await route.fetch();
      arrived(); await gate;
      await route.fulfill({response}); return;
    }
    await route.continue();
  });
  await page.locator("#search").fill("private");
  await lateResponse;
  await page.request.post(base + "/api/logout");
  await page.locator("#refresh").click();
  await page.locator("#auth-view").waitFor({state: "visible"});
  assert.ok((await page.locator("#auth-error").innerText()).includes("登录已过期"));
  const next = await signup(page, false);
  release();
  await pause(300);
  assert.equal(await page.locator("#username").innerText(), next);
  assert.equal(await page.locator("#file-list tr").count(), 0);
  assert.equal(await page.locator("#upload-list .task").count(), 0);
  assert.ok(!(await page.locator("#workspace").innerText()).includes("private-old-account.txt"));
});

test("sharing can be copied and regenerated with the old link invalidated", {timeout: 45000}, async t => {
  const page = await pageFor(t); await signup(page);
  await choose(page, "share.txt", Buffer.from("share-me"));
  await uploaded(page, "share.txt");
  await row(page, "share.txt").getByRole("button", {name: "分享", exact: true}).click();
  await page.locator("#modal-submit").click();
  await eventually(async () => (await page.locator("#modal-input").inputValue()).startsWith(base + "/s/"), "No share link");
  const original = await page.locator("#modal-input").inputValue();
  await page.locator("#modal-submit").click();
  await eventually(async () => !(await page.locator("#modal").isVisible()), "Copy did not close dialog");
  assert.equal(await page.evaluate(() => navigator.clipboard.readText()), original);
  await page.locator('[data-view="shares"]').click();
  await page.getByRole("button", {name: "重新生成链接", exact: true}).click();
  await page.locator("#modal-submit").click();
  await eventually(async () => (await page.locator("#modal-input").inputValue()).startsWith(base + "/s/"), "No regenerated link");
  const renewed = await page.locator("#modal-input").inputValue();
  assert.notEqual(renewed, original);
  const visitor = await browser.newContext({acceptDownloads: true});
  try {
    const publicPage = await visitor.newPage();
    await publicPage.goto(original);
    await publicPage.getByText("这份分享暂时无法打开", {exact: true}).waitFor();
    await publicPage.goto(renewed);
    await publicPage.locator("#public-download").waitFor({state: "visible"});
    const received = publicPage.waitForEvent("download");
    await publicPage.locator("#public-download").click();
    assert.equal(fs.readFileSync(await (await received).path(), "utf8"), "share-me");
  } finally {await visitor.close();}
});

test("mobile layout keeps file actions within the viewport", {timeout: 45000}, async t => {
  const page = await pageFor(t, true); await signup(page);
  await choose(page, "mobile-notes.txt", Buffer.from("mobile"));
  await uploaded(page, "mobile-notes.txt");
  assert.ok(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth + 1), "Page has horizontal overflow");
  const actions = row(page, "mobile-notes.txt").locator(".row-actions");
  await actions.scrollIntoViewIfNeeded();
  for (const action of await actions.locator("a,button").all()) {
    const box = await action.boundingBox();
    assert.ok(box && box.width >= 36 && box.height >= 36, "Touch target is too small");
    assert.ok(box.x >= -1 && box.x + box.width <= 391, "Action is outside viewport");
  }
  assert.equal((await download(page, "mobile-notes.txt")).toString(), "mobile");
});

test("initial connection failure offers a usable retry action", {timeout: 45000}, async t => {
  const page = await pageFor(t);
  let first = true;
  await page.route("**/api/health", async route => {
    if (first) {first = false; await route.abort("connectionreset"); return;}
    await route.continue();
  });
  await page.goto(base);
  await page.locator("#retry-connection").waitFor({state: "visible"});
  assert.ok((await page.locator("#auth-error").innerText()).includes("无法连接服务"));
  await page.locator("#retry-connection").click();
  await eventually(async () => !(await page.locator("#retry-connection").isVisible()) && (await page.locator("#auth-error").innerText()) === "", "Retry did not restore connection");
  await page.locator("#auth-user").waitFor({state: "visible"});
});

test("account changes notify other tabs and clear private views", {timeout: 45000}, async t => {
  const page = await pageFor(t); await signup(page);
  await choose(page, "tab-private.txt", Buffer.from("private tab"));
  await uploaded(page, "tab-private.txt");
  const other = await page.context().newPage();
  await other.goto(base);
  await other.locator("#workspace").waitFor({state: "visible"});
  await other.locator("#logout").click();
  await page.locator("#auth-view").waitFor({state: "visible"});
  assert.ok((await page.locator("#auth-error").innerText()).includes("其他页面"));
  assert.equal(await page.locator("#file-list tr").count(), 0);
  await other.locator("#auth-view").waitFor({state: "visible"});
  await signup(other, false);
  assert.equal(await page.locator("#workspace").isVisible(), false);
});

test("stale tab cannot upload into a new account even without notifications", {timeout: 45000}, async t => {
  const page = await pageFor(t);
  await page.addInitScript(() => {globalThis.BroadcastChannel = undefined;});
  await signup(page);
  await choose(page, "old-tab-private.txt", Buffer.from("old account"));
  await uploaded(page, "old-tab-private.txt");
  const other = await page.context().newPage();
  await other.goto(base);
  await other.locator("#workspace").waitFor({state: "visible"});
  await other.locator("#logout").click();
  await other.locator("#auth-view").waitFor({state: "visible"});
  await signup(other, false);
  assert.equal(await page.locator("#workspace").isVisible(), true, "Fixture did not retain a stale page");
  await choose(page, "must-not-enter-new-account.txt", Buffer.from("wrong recipient"));
  await page.locator("#auth-view").waitFor({state: "visible"});
  assert.ok((await page.locator("#auth-error").innerText()).includes("其他页面"));
  assert.equal((await json(other, "/api/uploads")).uploads.length, 0);
  assert.equal((await json(other, "/api/files")).files.length, 0);
  assert.equal(await page.locator("#file-list tr").count(), 0);
});

test("cancellation finds committed initialization after its response is lost", {timeout: 45000}, async t => {
  const page = await pageFor(t); await signup(page);
  let release, arrived;
  const gate = new Promise(resolve => {release = resolve;});
  const committed = new Promise(resolve => {arrived = resolve;});
  await page.route("**/api/uploads", async route => {
    if (route.request().method() === "POST") {
      const response = await route.fetch();
      assert.equal(response.status(), 201);
      arrived(); await gate; await route.abort("connectionreset"); return;
    }
    await route.continue();
  });
  await page.locator('[data-view="uploads"]').click();
  await choose(page, "lost-init-response.bin", Buffer.alloc(1048576, 81), "#choose-upload");
  await committed;
  assert.equal((await json(page, "/api/uploads")).uploads.length, 1, "Fixture did not commit initialization");
  await page.locator("#upload-list").getByRole("button", {name: "取消", exact: true}).click();
  release();
  await eventually(async () => await page.locator("#upload-list .task").count() === 0, "Cancelled task remains");
  assert.equal((await json(page, "/api/uploads")).uploads.length, 0);
  assert.equal((await json(page, "/api/stats")).reserved_bytes, 0);
});

test("lost chunk acknowledgement resumes from committed server offset", {timeout: 45000}, async t => {
  const page = await pageFor(t); await signup(page);
  let lost = false;
  const offsets = [];
  await page.route("**/api/uploads/*", async route => {
    if (route.request().method() === "PUT") {
      offsets.push(Number(route.request().headers()["upload-offset"]));
      if (!lost) {
        lost = true;
        const response = await route.fetch();
        assert.equal(response.status(), 200);
        await route.abort("connectionreset"); return;
      }
    }
    await route.continue();
  });
  const content = Buffer.alloc(1048576 + 25, 83);
  await choose(page, "lost-chunk-response.bin", content);
  await uploaded(page, "lost-chunk-response.bin");
  assert.equal(offsets[0], 0);
  assert.equal(offsets[1], 1048576, "The acknowledged-on-disk block was sent again");
  assert.deepEqual(await download(page, "lost-chunk-response.bin"), content);
});

test("trash restores file bytes and never revives an old share", {timeout: 45000}, async t => {
  const page = await pageFor(t); await signup(page);
  const content = Buffer.from("recoverable browser document");
  await choose(page, "recover-browser.txt", content); await uploaded(page, "recover-browser.txt");
  await row(page, "recover-browser.txt").getByRole("button", {name: "分享", exact: true}).click();
  await page.locator("#modal-submit").click();
  await eventually(async () => (await page.locator("#modal-input").inputValue()).startsWith(base + "/s/"), "Share link missing");
  const link = await page.locator("#modal-input").inputValue();
  await page.locator("#modal-close").click();
  const before = await json(page, "/api/stats");
  await row(page, "recover-browser.txt").getByRole("button", {name: "删除", exact: true}).click();
  assert.ok((await page.locator("#modal-description").innerText()).includes("可以在回收站恢复"));
  await page.locator("#modal-submit").click();
  await eventually(async () => await row(page, "recover-browser.txt").count() === 0, "File not moved to trash");
  await page.locator('[data-view="trash"]').click();
  await page.locator("#trash-list .trash-row").waitFor();
  assert.equal((await json(page, "/api/stats")).used_bytes, before.used_bytes);
  const token = link.split("/").pop();
  assert.equal((await page.request.get(base + "/api/shared/" + token)).status(), 404);
  await page.locator("#trash-list").getByRole("button", {name: "恢复", exact: true}).click();
  await eventually(async () => await page.locator("#trash-list .trash-row").count() === 0, "Restore did not refresh trash");
  await page.locator('[data-view="files"]').click();
  await uploaded(page, "recover-browser.txt");
  assert.deepEqual(await download(page, "recover-browser.txt"), content);
  assert.equal((await page.request.get(base + "/api/shared/" + token)).status(), 404);
});

test("mobile trash actions are visible and permanent deletion requires confirmation", {timeout: 45000}, async t => {
  const page = await pageFor(t, true); await signup(page);
  await choose(page, "mobile-trash.txt", Buffer.from("mobile trash")); await uploaded(page, "mobile-trash.txt");
  await row(page, "mobile-trash.txt").getByRole("button", {name: "删除", exact: true}).click();
  await page.locator("#modal-submit").click();
  await eventually(async () => await row(page, "mobile-trash.txt").count() === 0, "Trash move not completed");
  await page.locator('[data-view="trash"]').click();
  await page.locator("#trash-list .trash-row").waitFor();
  assert.ok(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth + 1), "Trash page has horizontal overflow");
  for (const button of await page.locator("#trash-list .trash-row button").all()) {
    const box = await button.boundingBox();
    assert.ok(box && box.width >= 36 && box.height >= 36 && box.x >= -1 && box.x + box.width <= 391, "Trash action inaccessible");
  }
  await page.locator("#trash-list").getByRole("button", {name: "彻底删除", exact: true}).click();
  await page.locator("#modal-cancel").click();
  assert.equal((await json(page, "/api/trash")).files.length, 1);
  await page.locator("#trash-list").getByRole("button", {name: "彻底删除", exact: true}).click();
  await page.locator("#modal-submit").click();
  await eventually(async () => await page.locator("#trash-list .trash-row").count() === 0, "Purge did not refresh list");
  assert.equal((await json(page, "/api/stats")).used_bytes, 0);
});

test("empty trash preserves files moved in after confirmation opened", {timeout: 45000}, async t => {
  const page = await pageFor(t); await signup(page);
  for (const name of ["empty-first.txt", "empty-second.txt"]) {
    await choose(page, name, Buffer.from(name)); await uploaded(page, name);
    await row(page, name).getByRole("button", {name: "删除", exact: true}).click();
    await page.locator("#modal-submit").click();
    await eventually(async () => await row(page, name).count() === 0, "Trash move not completed");
  }
  await page.locator('[data-view="trash"]').click();
  await eventually(async () => await page.locator("#trash-list .trash-row").count() === 2, "Initial trash list wrong");
  await page.locator("#empty-trash").click();
  const other = await page.context().newPage(); await other.goto(base);
  await other.locator("#workspace").waitFor({state: "visible"});
  await choose(other, "keep-new-arrival.txt", Buffer.from("keep new arrival")); await uploaded(other, "keep-new-arrival.txt");
  await row(other, "keep-new-arrival.txt").getByRole("button", {name: "删除", exact: true}).click();
  await other.locator("#modal-submit").click();
  await eventually(async () => await row(other, "keep-new-arrival.txt").count() === 0, "Late trash move not completed");
  await page.locator("#modal-submit").click();
  await eventually(async () => {
    const items = (await json(page, "/api/trash")).files;
    return items.length === 1 && items[0].name === "keep-new-arrival.txt";
  }, "Empty action removed a newer arrival or left old entries");
  await page.locator("#trash-list").getByText("keep-new-arrival.txt", {exact: true}).waitFor();
});

test("older service capability cannot trigger irreversible legacy deletion", {timeout: 45000}, async t => {
  const page = await pageFor(t); let deleted = 0;
  await page.route("**/api/health", async route => {
    const response = await route.fetch(); const health = await response.json();
    delete health.trash_supported; health.version = "0.2.0";
    await route.fulfill({response, json: health});
  });
  await page.route("**/api/files/*", async route => {
    if (route.request().method() === "DELETE") ++deleted;
    await route.continue();
  });
  await signup(page);
  await page.locator("#update-required").waitFor({state: "visible"});
  await choose(page, "legacy-safe.txt", Buffer.from("keep me")); await uploaded(page, "legacy-safe.txt");
  await row(page, "legacy-safe.txt").getByRole("button", {name: "删除", exact: true}).click();
  await page.getByText("请重启 FileDock 服务再删除资料，以启用可恢复的回收站。", {exact: true}).waitFor();
  assert.equal(deleted, 0, "UI called legacy permanent delete");
  assert.equal(await row(page, "legacy-safe.txt").count(), 1);
});

test("empty trash can retry after a committed delete response is lost", {timeout: 45000}, async t => {
  const page = await pageFor(t); await signup(page);
  for (const name of ["uncertain-one.txt", "uncertain-two.txt"]) {
    await choose(page, name, Buffer.from(name)); await uploaded(page, name);
    await row(page, name).getByRole("button", {name: "删除", exact: true}).click();
    await page.locator("#modal-submit").click();
    await eventually(async () => await row(page, name).count() === 0, "Trash move not completed");
  }
  await page.locator('[data-view="trash"]').click();
  await eventually(async () => await page.locator("#trash-list .trash-row").count() === 2, "Trash list wrong");
  let lost = false;
  await page.route("**/api/trash/*", async route => {
    if (route.request().method() === "DELETE" && !lost) {
      lost = true; const response = await route.fetch();
      assert.equal(response.status(), 200);
      await route.abort("connectionreset"); return;
    }
    await route.continue();
  });
  await page.locator("#empty-trash").click(); await page.locator("#modal-submit").click();
  await eventually(async () => (await page.locator("#modal-error").innerText()).includes("已确认彻底删除 0"), "Ambiguous deletion was falsely reported as confirmed");
  assert.equal((await json(page, "/api/trash")).files.length, 1);
  await page.locator("#modal-submit").click();
  await eventually(async () => !(await page.locator("#modal").isVisible()), "Retry did not complete");
  assert.equal((await json(page, "/api/trash")).files.length, 0);
});
