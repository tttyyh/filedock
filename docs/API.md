# API v0.3

默认地址 `http://127.0.0.1:8787`。JSON 请求使用 `Content-Type: application/json`；错误返回 `{"error":"说明"}`。会话通过 `fd_token` Cookie 传递。浏览器登录后为私有 API 附带 `X-FileDock-User: 用户ID`；若界面账号与当前 Cookie 账号不一致，返回 401 且不执行操作。此字段用于避免多标签页状态错位，身份和所有权仍由会话验证。除健康检查、注册登录、分享读取和界面资源外，其余接口需要登录。

## 账号和资料

| 方法 | 路径 | 请求或用途 |
|---|---|---|
| GET | `/api/health` | service、version、setup_required、share_scope、请求数及容量限制 |
| POST | `/api/register` | `{"username":"student","password":"your-password"}` |
| POST | `/api/login` | 同上 |
| POST | `/api/logout` | 使当前会话失效 |
| GET | `/api/me` | 当前账号 |
| GET | `/api/stats` | 资料数、使用量、预留空间、有效分享数 |
| GET | `/api/files?q=keyword` | 按文件名检索，返回 files 数组 |
| GET / HEAD | `/api/files/{id}/download` | 下载；支持一个 Range |
| PATCH | `/api/files/{id}` | `{"name":"new-name.pdf"}` |
| DELETE | `/api/files/{id}` | 移入回收站并撤销关联分享；重复请求返回 200 |
| GET | `/api/audit` | 当前账号最近 50 条记录 |

用户名为 3–32 位 ASCII 字母、数字或下划线；密码为 8–128 UTF-8 字节。登录和注册共享本机服务级别的每分钟 30 次限制。

健康检查的 `service` 为 `"filedock"`，`version` 为 `"0.3.0"`；`setup_required` 表示服务中尚无账号，`share_scope` 当前固定为 `"local"`。`trash_supported: true` 表示支持可恢复的删除流程；新页面连接旧服务时会阻止删除并提示重启。

## 回收站

| 方法 | 路径 | 用途 |
|---|---|---|
| GET | `/api/trash` | 当前账号回收站资料，返回 files 数组，包含 deleted_at |
| POST | `/api/trash/{id}/restore` | 校验实际大小和 SHA-256 后恢复；不恢复旧分享链接 |
| DELETE | `/api/trash/{id}` | 彻底删除，仅允许回收站资料；返回 ok 和 cleanup_pending |

活跃资料不能通过回收站接口彻底删除（409）；非所有者得到 404。恢复已恢复资料返回 200；已彻底删除资料不能恢复。缺失或截断文件恢复返回 409，内容哈希不一致返回 422。

`/api/stats` 的 files 只计活跃资料，used_bytes 包括活跃资料和回收站；trash_files／trash_bytes 分别给出回收站数量和大小。未完成上传仍另外预留配额。移入回收站不会释放容量，恢复也不再额外申请配额。

回收站不自动过期。清空在界面按确认时的 ID 列表逐项调用 DELETE；不包含随后新移入的资料，部分失败时显示已确认数量，并允许重试跳过已删除项目。该批量操作不承诺全有或全无。

若数据库已提交而系统删除暂时失败，cleanup_pending 为 true；下次启动重试清理孤立文件。配额为逻辑统计，不保证立即等于磁盘释放量。

## 分块上传

初始化：

```http
POST /api/uploads
Content-Type: application/json

{"name":"notes.pdf","size":123456,"sha256":"64位小写十六进制SHA256"}
```

返回 id、offset、size 等任务字段。若已有同账号、同名、同大小、同哈希的未完成任务，返回原任务和进度。新建返回 201，恢复返回 200。

```http
PUT /api/uploads/{id}
Content-Type: application/octet-stream
Upload-Offset: 0
X-Chunk-SHA256: 当前块的64位小写十六进制哈希
Content-Length: 当前块长度

[二进制字节]
```

每块 1 字节至 1 MiB；不超过声明大小。成功返回 `{"offset":新的位置,"replayed":false}`。内容一致的已提交块可幂等重试，返回现有进度和 replayed:true。位置冲突返回 409，并包含服务端 offset。

| 方法 | 路径 | 用途 |
|---|---|---|
| GET | `/api/uploads` | 当前账号全部未完成任务 |
| GET | `/api/uploads/{id}` | 查询任务状态 |
| POST | `/api/uploads/{id}/complete` | 校验大小、整文件哈希并归档 |
| DELETE | `/api/uploads/{id}` | 取消未完成任务、释放预留空间 |

空文件仍需初始化与完成，不发送空分块。已完成任务不能用取消接口删除，使用资料删除接口。资料仍在活跃列表时，重复完成请求返回原资料信息；移入回收站后不能通过完成接口恢复。

## 分享

| 方法 | 路径 | 请求或用途 |
|---|---|---|
| POST | `/api/files/{id}/shares` | `{"hours":24}`，范围 1–168；返回 id、相对 url 和 expires_at |
| GET | `/api/shares` | 当前账号有效分享，明文 token 不再返回 |
| POST | `/api/shares/{id}/rotate` | 为自己的有效分享生成新凭证；返回 id、相对 url 和原 expires_at |
| DELETE | `/api/shares/{id}` | 撤销自己的分享 |
| GET | `/api/shared/{token}` | 不登录读取有效分享的资料信息 |
| GET / HEAD | `/api/shared/{token}/download` | 不登录下载有效分享 |
| GET | `/s/{token}` | 分享下载页面 |

重新生成分享凭证不会延长到期时间，旧链接立即失效；已过期分享不能通过此接口恢复，非所有者请求返回 404。数据库仍只保存凭证哈希。

当前只支持回环地址，分享 URL 不是公网链接。查不到或不属于当前账号的资料／任务返回 404。

## 常见状态

| 状态 | 含义 |
|---|---|
| 400 | 字段、JSON、文件名或上传分块长度无效 |
| 401 | 未登录或会话过期 |
| 403 | Host 或请求来源不被允许 |
| 404 | 不存在、不可访问或分享失效 |
| 408 | 请求总时限耗尽（包含连接接受后的排队与接收时间，默认 15 秒） |
| 409 | 状态冲突、配额不足、未上传完整 |
| 413 | 文件或请求体超出大小限制 |
| 416 | 下载范围无效 |
| 422 | 分块或整文件校验失败 |
| 429 | 登录／注册尝试太频繁 |
| 501 | 不支持请求 Transfer-Encoding |

请求头上限 16 KiB，请求体上限 1 MiB；JSON 接口另限 16 KiB。JSON 数字仅支持有符号 64 位整数，拒绝重复键、非法代理项和过深嵌套。HTTP 响应带 Content-Length 并关闭连接。 单次请求的排队与接收总时限为 15 秒；单次响应发送总时限为两分钟，超过时限会关闭连接。当前界面没有整次下载的自动重试，慢速下载与 Range 恢复需在后续部署验收时继续验证。
