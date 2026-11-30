/* Small same-origin JSON client. Timeout and caller cancellation have distinct messages. */
(function (global) {
  "use strict";
  class FileDockApi {
    async request(path, options = {}) {
      const {json, signal, timeout = 20000, ...rest} = options;
      const controller = new AbortController();
      let timedOut = false;
      const forward = () => controller.abort();
      if (signal) {
        if (signal.aborted) controller.abort();
        else signal.addEventListener("abort", forward, {once: true});
      }
      const timer = setTimeout(() => {timedOut = true; controller.abort();}, timeout);
      try {
        const headers = {...rest.headers};
        const config = {...rest, headers, credentials: "same-origin", signal: controller.signal};
        if (json !== undefined) {
          config.body = JSON.stringify(json);
          headers["Content-Type"] = "application/json";
        }
        const response = await fetch(path, config);
        let data;
        try { data = await response.json(); }
        catch (error) {
          if (controller.signal.aborted) throw error;
          throw new Error("服务响应不完整，请刷新或重试。");
        }
        if (!response.ok) {
          const error = new Error(data.error || "操作失败，请重试。");
          error.status = response.status;
          error.data = data;
          throw error;
        }
        return data;
      } catch (error) {
        if (timedOut) {
          const timeoutError = new Error("连接等待超时，请确认 FileDock 仍在运行后重试。");
          timeoutError.transient = true;
          throw timeoutError;
        }
        if (signal && signal.aborted) throw new DOMException("操作已停止", "AbortError");
        if (error.status || error.transient) throw error;
        if (error instanceof TypeError) {
          const networkError = new Error("暂时无法连接服务，请确认 FileDock 仍在运行。");
          networkError.transient = true;
          throw networkError;
        }
        throw error;
      } finally {
        clearTimeout(timer);
        if (signal) signal.removeEventListener("abort", forward);
      }
    }
  }
  global.FileDockApi = FileDockApi;
})(globalThis);
