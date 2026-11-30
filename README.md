# FileDock · 资料港

一个从文件传输出发的 C++ 工程实践项目：把课程文档、实验代码与阅读资料整理到个人空间，支持校验、断点续传和有期限的分享。

**当前版本：v0.3.0，本机运行的工程原型。** 服务端是编译后的 C++ 程序，浏览器提供操作界面。真实文件和元数据保存在运行机器上，无需云账号、模型 API 或前端构建工具。

## 启动

环境：Windows 10/11、Visual Studio 2022，安装“使用 C++ 的桌面开发”、Windows SDK 和 C++ CMake 工具。当前机器已经成功编译过本项目。

1. 双击项目目录中的 `start.cmd`。首次启动或源码更新后会自动构建。
2. 服务就绪后会自动打开浏览器；保持服务窗口开启。也可手动打开 http://127.0.0.1:8787 。
3. 首次使用默认显示“创建账号”，创建当前服务内的个人账号。
4. 拖入文件，或点击“上传资料”。

默认每个文件不超过 **512 MiB**，每个账号有 **2 GiB** 配额，包括未完成任务预留的空间。文件按 **1 MiB** 分块传输。

若端口被占用，可在 PowerShell 中运行：

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\run.ps1 -Port 8790
```

升级到 v0.3 前，请先停止原服务并备份完整 `data` 目录。首次启动会事务迁移资料库，保留已有资料和会话；升级后不支持直接使用旧版二进制降级。

停止服务：在服务窗口按 `Ctrl+C`。重新启动后，资料和已提交的上传进度继续保留。请先停止服务，再备份整个 `data` 文件夹，数据库和文件必须一起保留。

## 现在可以做什么

- 注册、登录、退出；密码通过带盐 PBKDF2-HMAC-SHA256 存储。
- 上传、下载、搜索、重命名、删除资料；支持名称／大小／时间排序、类型筛选和刷新。
- 批量暂停／继续上传、清除已完成记录，显示当前阶段、速度和预计剩余时间。
- 完整文件校验在 Worker 中执行；同一页面已算完的文件哈希可在继续时复用。
- 短暂上传故障自动有限重试；会话失效会清理私有界面和旧账号的延迟响应。
- 多标签页切换账号时同步清理旧页面；请求还会核对界面账号，防止把文件上传到另一个账号。
- 注册／登录写入原子提交；慢请求有总时限，关闭服务会中断未完成的网络连接。
- 暂停上传；刷新页面或重启服务后，重新选择**同一份原文件**继续上传。
- 删除资料先移入回收站，可恢复或彻底删除；回收站仍占用配额，恢复不会重新启用旧分享链接。
- 清空只处理打开确认框时的列表；确认响应丢失后可以安全重试，后来新移入的资料会保留。
- 每块 SHA-256 校验、整文件 SHA-256 校验；错误内容不能完成归档。
- 上传请求重复发送时，校验已写入内容并返回现有进度，避免重复追加。
- 下载支持单个 HTTP Range，支持空文件和中文文件名。
- 创建 1–168 小时有效的分享链接，并随时撤销；链接丢失时可重新生成，旧链接立即失效，原到期时间保留。
- 查看配额、传输任务、有效分享和最近操作记录。
- 各账号的数据由服务端校验所有权，分享链接使用独立随机凭证。
- SQLite WAL、预编译 SQL、8 个工作线程、有界连接队列和按文件加锁。

## 当前边界

- **只监听 `127.0.0.1`。分享用于本机上的链接访问流程演示，不能直接发给另一台电脑下载。** 局域网或公网分享需要后续增加明确的部署配置、HTTPS 等支持。
- 当前服务端使用 Winsock、Windows CNG 和系统 SQLite，支持 Windows；Linux 移植是后续任务。
- HTTP 层是学习用途的有限实现：HTTP/1.0、HTTP/1.1、Content-Length、每个响应后关闭连接。不支持请求 Transfer-Encoding、TLS 或 HTTP/2。
- 文件夹、多端自动同步和版本历史尚未实现。回收站不会自动过期，彻底删除后无法恢复。
- GitHub Actions 已通过 Windows 构建、44 个业务场景、30 个真实 HTTP 场景、4 个网络生命周期场景、108 组哈希对照和 19 个 Chromium 界面操作场景，包含 390 像素宽度下的操作检查。尚未进行吞吐量与延迟基准测试。具体结果见 [验证记录](docs/VALIDATION.md)。

## 项目结构

| 路径 | 作用 |
|---|---|
| `src/main.cpp` | 启动参数、数据目录独占与停止信号 |
| `src/app.cpp` | 路由、登录会话、权限、上传状态和资料管理 |
| `src/http.cpp` / `http.hpp` | Winsock、请求解析、线程池、流式下载和 Range |
| `src/storage.cpp` / `storage.hpp` | SQLite、事务、密码与文件校验 |
| `src/json.hpp` | 有深度限制的 JSON 编解码，仅支持整数数字 |
| `web/` | 无构建依赖的 HTML、CSS、JavaScript 操作界面 |
| `web/client.js` / `uploader.js` / `hash-worker.js` | 请求与超时、可恢复上传队列、后台文件校验 |
| `tests/browser.test.cjs` | 真正操作 Chromium 页面、文件选择和下载的验收测试 |
| `tests/service_tests.cpp` | 直接调用真实业务处理器，使用真实数据库和文件 |
| `tests/integration.py` | 独立启动服务的真实 HTTP 集成测试 |
| `tests/http_tests.cpp` | 慢请求总时限、排队期限、网络连接退出 |
| `tests/hash.test.js` | 与 Node.js 标准库对比浏览器流式 SHA-256 |
| `scripts/` | Windows 构建、启动和测试脚本 |

## 开发与测试

直接用 VS2022 “打开文件夹”打开本项目，识别根目录 `CMakeLists.txt`；也可以运行：

```powershell
.\build.cmd
powershell -ExecutionPolicy Bypass -File .\scripts\test.ps1 -Offline
```

`-Offline` 只运行无需建立网络连接的业务场景和哈希对照测试。完整测试另需 Python 3 和 Node.js：

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\test.ps1
```

浏览器验收需要额外安装测试专用的 Playwright 1.57.0 和 Chromium，首次运行需联网；依赖保存在忽略的构建目录中，不影响应用启动：

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\browser-test.ps1
```

不需要自动打开页面时，可给 `scripts/run.ps1` 加 `-NoBrowser`。

HTTP 和浏览器测试在独立临时目录中运行，不使用个人 `data`。若在限制本机端口访问的执行环境内出现 `WinError 10013`，请在普通 PowerShell 中运行完整测试；该错误不应计为测试通过。

## 继续阅读

- [架构与一致性设计](docs/ARCHITECTURE.md)
- [接口说明](docs/API.md)
- [从这个项目学习什么](docs/LEARNING.md)
- [GitHub / Gitee 发布步骤](docs/PUBLISHING.md)
- [验证结果与限制](docs/VALIDATION.md)
- [需求与操作便利性评估](docs/USABILITY_REVIEW.md)
- [功能完整性与极端情况评估](docs/RELIABILITY_REVIEW.md)

项目初版使用 AI 辅助编写。用于求职前，请完成实际运行、核心代码阅读、独立修改和结果验证，并在简历中准确说明自己的工作。
