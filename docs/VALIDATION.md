# 验证记录

本轮完成于 2026-11-30。已在 GitHub Actions 的 Windows 2022 环境完成全部自动检查。

[成功运行记录](https://github.com/tttyyh/filedock/actions/runs/46400600897)；验证的代码提交为 020334858e2cf907c899f09b7cbd337917895792。

| 检查 | 结果 | 范围 |
|---|---|---|
| C++ Release x64 构建 | 本机与云端通过 | 本机 MSVC 19.42 / SDK 10.0.22621.0；云端 MSVC 19.44 / SDK 10.0.26100.0 |
| 真实业务处理器场景 | 22 / 22 通过 | 调用实际处理器，使用真实 SQLite 和文件，不经过 TCP |
| 浏览器流式 SHA-256 对照 | 108 / 108 通过 | 与 Node.js crypto 独立实现比对，包括空输入、块边界、中文和多 MiB 数据 |
| Windows SHA-256 / PBKDF2 | 通过 | 标准 SHA-256 向量，以及 Python hashlib 生成的 PBKDF2 参考值 |
| JavaScript 语法 | 通过 | app.js，hash.js 也通过执行和对照测试 |
| HTML 静态资源 | 通过 | ID 无重复，引用的脚本与样式存在 |
| HTTP 集成测试 | 20 / 20 通过 | GitHub Actions 上启动真实服务，验证 socket 收发、消息分帧、资料与会话接口 |
| 浏览器端到端 | 环境阻塞 | 本机预览连接超时 |
| GitHub Actions | 通过 | Windows 构建、22 个业务场景、20 个 HTTP 场景、108 组哈希对照及测试清理均成功 |
| 吞吐量与延迟测试 | 尚未测量 | 没有填写估算性能数字 |

## 已通过的业务场景

1. 未登录访问、错误密码、退出后的会话失效。
2. 用户名唯一约束。
3. 独立密码／摘要参考向量。
4. 中文和 emoji 文件名、含零字节的二进制往返。
5. 断点恢复、重复分块、冲突块、重复完成请求。
6. 错误分块校验不推进进度。
7. 整文件校验失败及取消后清理。
8. 跨账号下载、删除、重命名、分享和上传任务访问。
9. 有效分享与撤销。
10. 分享过期。
11. 指定范围、后缀范围和非法范围。
12. 空文件。
13. 重命名、搜索、删除及分享级联失效。
14. 路径／文件名、类型和大小校验。
15. 将未完成上传预留空间计入配额。
16. 6 个并发重复分块请求不会重复追加。
17. 重建处理器后会话继续有效，修复未提交尾部字节。
18. 恢复“已重命名、数据库尚未提交”的完成步骤。
19. Host、Origin 和静态资源路径访问边界。
20. 重复 JSON 键、非法 Unicode、非整数和错误 Content-Type。
21. 会话凭证以哈希形式入库。
22. 登录／注册频率限制。

## HTTP 验证环境

本机受限执行环境禁止客户端连接回环端口，产生 WinError 10013，浏览器预览也超时。上传后，在 GitHub Actions 的 Windows 2022 环境中完成了真实 HTTP 集成测试，20 个场景全部通过，测试服务停止和临时数据清理也成功完成。

首次云端构建发现 Windows SDK 10.0.26100.0 的 SQLite 类型声明兼容性问题，已补充与 SQLite 官方定义一致的文件名类型别名。测试脚本显式关闭 SQLite 连接，避免 Windows 上临时数据库文件被占用。

HTTP 自动测试覆盖服务端行为；浏览器事件与视觉布局仍未完成端到端验收，性能指标尚未测量。

普通 PowerShell 中可运行：

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\test.ps1
```

当前受限环境中可运行无需网络连接的检查：

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\test.ps1 -Offline
```

机器可读结果在 [verification.json](verification.json)。
