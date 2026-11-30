/* Hash large files away from the page thread; only a small slice is read at a time. */
importScripts("/hash.js");
self.onmessage = async function (event) {
  const file = event.data.file;
  try {
    const hash = new FileDockSHA256();
    for (let offset = 0; offset < file.size; offset += 2 * 1024 * 1024) {
      const end = Math.min(file.size, offset + 2 * 1024 * 1024);
      hash.update(new Uint8Array(await file.slice(offset, end).arrayBuffer()));
      self.postMessage({progress: file.size ? Math.floor(end / file.size * 100) : 100});
    }
    self.postMessage({hash: hash.hex(), progress: 100});
  } catch (_) {
    self.postMessage({error: "无法读取这份文件，请重新选择原文件。"});
  }
};
