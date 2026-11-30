/* Upload state lives here, separately from page rendering. One queue, bounded retries. */
(function (global) {
  "use strict";
  const abortError = () => new DOMException("操作已停止", "AbortError");
  class FileDockUploadQueue {
    constructor(options) {
      this.request = options.request;
      this.onChange = options.onChange || (() => {});
      this.onSettled = options.onSettled || (() => {});
      this.chunkBytes = options.chunkBytes || 1048576;
      this.maxBytes = options.maxBytes || 536870912;
      this.jobs = [];
      this.generation = 0;
      this.running = false;
      this.sequence = 0;
    }
    changed(job) {
      if (!job || job.generation === this.generation) this.onChange(job);
    }
    stopped(job) {
      return job.generation !== this.generation || job.paused || job.cancelRequested;
    }
    reset() {
      ++this.generation;
      for (const job of this.jobs) {
        job.cancelRequested = true;
        if (job.controller) job.controller.abort();
        if (job.stopHash) job.stopHash();
      }
      this.jobs = [];
      this.changed();
    }
    enqueue(file, expected = null) {
      if (file.size > this.maxBytes) throw new Error(file.name + " 超过 512 MiB。");
      if (expected && (file.name !== expected.name || file.size !== expected.size))
        throw new Error("请选择任务原文件“" + expected.name + "”，名称和大小都需要一致。");
      if (this.jobs.some(j => !["done", "cancelled", "error", "paused"].includes(j.status) &&
          j.file.name === file.name && j.file.size === file.size && j.file.lastModified === file.lastModified))
        return null;
      const job = {key: ++this.sequence, file, expected, id: expected ? expected.id : null,
        generation: this.generation, status: "queued", paused: false, cancelRequested: false,
        offset: expected ? expected.offset : 0, hashPercent: 0, error: "", hash: null,
        retries: 0, executing: false, speed: 0};
      this.jobs.push(job);
      this.changed(job);
      this.pump();
      return job;
    }
    pause(job) {
      if (job.status === "completing" || job.status === "done" || job.status === "cancelled") return;
      job.paused = true;
      job.status = "paused";
      // Let initialization return its ID before pausing, so it remains cancellable.
      if (job.controller && !job.initializing) job.controller.abort();
      if (job.stopHash) job.stopHash();
      this.changed(job);
    }
    resume(job) {
      if (job.executing || job.generation !== this.generation) return;
      job.paused = false;
      job.cancelRequested = false;
      job.status = "queued";
      job.error = "";
      this.changed(job);
      this.pump();
    }
    pauseAll() { for (const job of this.jobs) this.pause(job); }
    resumeAll() {
      for (const job of this.jobs) if (["paused", "error"].includes(job.status)) this.resume(job);
    }
    clearCompleted() {
      this.jobs = this.jobs.filter(job => !["done", "cancelled"].includes(job.status));
      this.changed();
    }
    async cancel(job) {
      if (job.status === "completing") throw new Error("文件正在最终校验，请完成后在资料列表中管理。");
      job.paused = true;
      job.cancelRequested = true;
      job.status = "cancelling";
      if (job.controller && !job.initializing) job.controller.abort();
      if (job.stopHash) job.stopHash();
      this.changed(job);
      if (job.execution) await job.execution.catch(() => {});
      if (job.generation !== this.generation) return;
      try {
        if (!job.id && job.initializationUncertain) {
          // The server may have committed initialization before its response was lost.
          const remote = await this.request("/api/uploads");
          const match = remote.uploads.find(item => item.name === job.file.name &&
            item.size === job.file.size && item.sha256 === job.hash);
          if (match) job.id = match.id;
        }
        if (job.id) await this.request("/api/uploads/" + job.id, {method: "DELETE"});
        if (job.generation !== this.generation) return;
        job.status = "cancelled";
        this.changed(job);
        this.onSettled(job);
      } catch (error) {
        if (job.generation !== this.generation) return;
        if (error.status === 409) {
          job.status = "done"; job.offset = job.file.size;
        } else {
          job.status = "error"; job.error = error.message;
        }
        this.changed(job);
        this.onSettled(job);
        if (error.status !== 409) throw error;
      }
    }
    hashFile(job) {
      return new Promise((resolve, reject) => {
        const worker = new Worker("/hash-worker.js");
        const finish = (error, hash) => {
          worker.terminate();
          job.stopHash = null;
          if (error) reject(error); else resolve(hash);
        };
        job.stopHash = () => finish(abortError());
        worker.onmessage = event => {
          if (this.stopped(job)) { finish(abortError()); return; }
          const data = event.data;
          if (data.error) { finish(new Error(data.error)); return; }
          job.hashPercent = data.progress;
          this.changed(job);
          if (data.hash) finish(null, data.hash);
        };
        worker.onerror = () => finish(new Error("后台文件校验未能启动，请刷新页面后重试。"));
        worker.postMessage({file: job.file});
      });
    }
    validateMeta(job, meta) {
      if (!Number.isInteger(meta.offset) || meta.offset < 0 || meta.offset > job.file.size ||
          meta.size !== job.file.size || meta.sha256 !== job.hash)
        throw new Error("上传记录与原文件不一致，请刷新任务后重试。");
      return meta.offset;
    }
    async call(job, path, options = {}) {
      if (this.stopped(job)) throw abortError();
      job.controller = new AbortController();
      return this.request(path, {...options, signal: job.controller.signal});
    }
    async retryDelay(job, milliseconds) {
      await new Promise((resolve, reject) => {
        const timer = setTimeout(resolve, milliseconds);
        job.controller = new AbortController();
        job.controller.signal.addEventListener("abort", () => {clearTimeout(timer); reject(abortError());}, {once: true});
      });
      if (this.stopped(job)) throw abortError();
    }
    async run(job) {
      job.error = "";
      if (!job.hash) {
        job.status = "hashing"; job.hashPercent = 0; this.changed(job);
        job.hash = await this.hashFile(job);
      }
      if (this.stopped(job)) return;
      if (job.expected && job.hash !== job.expected.sha256)
        throw new Error("这不是任务的原文件：内容校验不一致，请重新选择原文件。");
      job.status = "starting"; job.initializing = true; this.changed(job);
      let meta;
      try {
        if (job.id) {
          try { meta = await this.call(job, "/api/uploads/" + job.id); }
          catch (error) {
            if (error.status !== 404 || job.expected) throw error;
            job.id = null;
          }
        }
        if (!meta) {
          job.initializationUncertain = true;
          meta = await this.call(job, "/api/uploads", {
            method: "POST", json: {name: job.file.name, size: job.file.size, sha256: job.hash}
          });
        }
        job.id = meta.id; job.initializationUncertain = false;
        job.offset = this.validateMeta(job, meta);
      } finally { job.initializing = false; }
      if (this.stopped(job)) return;
      for (const old of this.jobs) if (old !== job && old.id === job.id && !old.executing) old.status = "cancelled";
      if (meta.completed) { job.status = "done"; this.changed(job); return; }
      this.onSettled(job);
      const started = performance.now(), initial = job.offset;
      let failures = 0;
      while (job.offset < job.file.size) {
        if (this.stopped(job)) return;
        job.status = "uploading"; this.changed(job);
        const offset = job.offset;
        const chunk = await job.file.slice(offset, offset + this.chunkBytes).arrayBuffer();
        const digest = await crypto.subtle.digest("SHA-256", chunk);
        const hash = Array.from(new Uint8Array(digest), n => n.toString(16).padStart(2, "0")).join("");
        try {
          const response = await this.call(job, "/api/uploads/" + job.id, {
            method: "PUT", body: chunk, headers: {"Content-Type": "application/octet-stream",
              "Upload-Offset": String(offset), "X-Chunk-SHA256": hash}
          });
          if (!Number.isInteger(response.offset) || response.offset < offset + chunk.byteLength || response.offset > job.file.size)
            throw new Error("服务端返回的上传进度无效，请刷新任务后重试。");
          job.offset = response.offset;
          job.speed = (job.offset - initial) / Math.max(.1, (performance.now() - started) / 1000);
          job.retries = 0; failures = 0; this.changed(job);
        } catch (error) {
          if (this.stopped(job) || error.name === "AbortError") throw abortError();
          const conflict = error.status === 409 && Number.isInteger(error.data && error.data.offset);
          const transient = error.transient || [408, 429, 500, 502, 503, 504].includes(error.status);
          if ((!conflict && !transient) || ++failures > 2) throw error;
          job.status = "retrying"; job.retries = failures; this.changed(job);
          await this.retryDelay(job, 400 * failures);
          // Resolve an acknowledged-on-disk block whose response was lost.
          const current = await this.call(job, "/api/uploads/" + job.id);
          job.offset = this.validateMeta(job, current);
          if (current.completed) { job.status = "done"; this.changed(job); return; }
        }
      }
      if (this.stopped(job)) return;
      job.status = "completing"; this.changed(job);
      try { await this.call(job, "/api/uploads/" + job.id + "/complete", {method: "POST", timeout: 60000}); }
      catch (error) {
        if (this.stopped(job) || (!error.transient && ![500,502,503,504].includes(error.status))) throw error;
        const current = await this.call(job, "/api/uploads/" + job.id);
        if (!current.completed) throw error;
      }
      if (this.stopped(job)) return;
      job.status = "done"; job.offset = job.file.size; this.changed(job);
    }
    async pump() {
      if (this.running) return;
      this.running = true;
      try {
        for (;;) {
          const job = this.jobs.find(j => j.status === "queued" && !j.paused && j.generation === this.generation);
          if (!job) break;
          job.executing = true;
          job.execution = this.run(job);
          try { await job.execution; }
          catch (error) {
            if (job.generation !== this.generation || job.cancelRequested) continue;
            if (job.paused || error.name === "AbortError") job.status = "paused";
            else { job.status = "error"; job.error = error.message; }
          } finally {
            job.executing = false; job.execution = null;
            if (job.generation === this.generation) {
              this.changed(job);
              this.onSettled(job);
            }
          }
        }
      } finally {
        this.running = false;
        if (this.jobs.some(j => j.status === "queued" && !j.paused)) this.pump();
      }
    }
  }
  global.FileDockUploadQueue = FileDockUploadQueue;
})(globalThis);
