# GitHub / Gitee

建议 GitHub 作为主仓库，需要时在 Gitee 保留同一份提交的副本。GitHub 的个人主页可置顶项目；Gitee 可通过仓库导入或本地另一个 remote 同步。

官方说明：
- https://docs.github.com/en/account-and-profile/how-tos/profile-customization/pinning-items-to-your-profile
- https://help.gitee.com/questions/GitHub仓库快速导入Gitee及同步更新

## 本项目的准备

代码、README、接口、架构、学习说明和测试放在同一目录。.gitignore 排除运行数据、SQLite、构建产物、日志和环境文件。GitHub Actions 已通过 Windows 构建、33 个业务场景、25 个真实 HTTP 场景、4 个网络生命周期场景、108 组哈希对照与 14 个 Chromium 界面场景。完整记录见 [验证结果](VALIDATION.md)。

项目主仓库：https://github.com/tttyyh/filedock 。下面保留首次发布和后续同步的操作参考。

## 在 GitHub 建立主仓库

在自己的 GitHub 账号新建名为 filedock 的空仓库。可先选 Private，整理好后再决定公开。创建空仓库时不额外生成 README。

在项目目录检查：

```powershell
git status
git diff --cached
```

如果尚未设置作者身份，只为本项目配置自己的名字和 GitHub noreply 邮箱或愿意公开的邮箱：

```powershell
git config user.name "你的提交名"
git config user.email "你的GitHub noreply邮箱"
```

初次提交与上传：

```powershell
git add .
git commit -m "feat: add FileDock file service prototype"
git remote add origin https://github.com/你的用户名/filedock.git
git push -u origin main
```

如果已有提交，跳过重复 commit；如果已有 origin，先查看 `git remote -v`，不要盲目覆盖。身份验证使用正常登录流程，密码／Token 不写进仓库或 remote URL。

## Gitee 副本

在 Gitee 建立空仓库后：

```powershell
git remote add gitee https://gitee.com/你的用户名/filedock.git
git push -u gitee main
```

平时以同一本地 Git 历史开发，按需分别 push 到 origin 和 gitee。保持 GitHub 为主，避免同时在两个平台独立修改导致分叉。

## 求职展示前

1. 复现完整测试，并检查当前提交的 GitHub Actions 结果；浏览器测试需额外运行 scripts/browser-test.ps1。
2. 添加由自己实际运行获得的截图或简短演示。
3. 记录几次独立实现、修复或优化。
4. 核对没有提交个人资料、账号信息或测试数据库。
5. 决定是否公开与采用何种许可证，再发布。

公开代码不自动等于授予任意使用权；当前尚未替你决定开源许可证。
