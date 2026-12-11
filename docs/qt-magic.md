# Windows Magic 草稿

从 Qt 顶部工具栏打开 **Magic**。本地快速剪辑使用已有 `auto_edit` 的 plain 配方。Claude Code 和 Codex 接受剪辑请求，模型名及低、中、高推理强度可按次选择，空缺时使用客户端默认值。编辑进行时可停止。完成后可调整预览时间，选择应用或丢弃。应用把草稿作为一次撤销步骤提交给原工程。

## 私有会话与提供方

- Swift 的 `MagicAgent` 确定 CLI、检查登录并把 `MCPDraft` 地址交给提供方。Qt 为每次外部 Magic 启动独立回环端口和随机 URL。固定端口上的常规 MCP 服务和 AgentConnect 的持久设置仍由原入口管理。Magic 可在常规服务关闭或默认端口被占用时使用。
- 草稿持有 C 工程副本和自己的撤销历史。会话开放时间线编辑、当前工程、已有素材、帧、缓存检索和分析。保存、导出、导入、下载、磁盘笔记、直接转写和任意文件 LUT 均不开放。Claude Code 和 Codex 的草稿结束后会关闭私有 URL。
- Qt 以临时空目录和实际 Windows 原生 CLI 运行。Claude Code 使用 `--strict-mcp-config` 与流式 JSON，关闭内置工具。Codex 先用 app-server 读取有效 MCP 条目，用本次 `-c` 覆盖停用其他已配置 MCP，并注册 `editroom_magic`，工作目录与会话均为临时。已有同名条目会阻止启动，以免改用既有服务器。两个提供方沿用各自的审批和沙箱；如果用户策略拒绝工具，草稿不会被自动应用。 [Claude Code CLI 参考](https://code.claude.com/docs/en/cli-reference) [Codex CLI 参考](https://learn.chatgpt.com/docs/cli/reference) [Codex app-server 配置读取](https://learn.chatgpt.com/docs/app-server)
- 检查 CLI 能力和登录状态时不会打开登录页面。Qt 只在收到退出成功和结构化成功终止事件后提供草稿。进程失败、登出、流式超时、取消或原工程修订变化会丢弃草稿。成功也须由用户确认应用。

## 已验证范围

- 隔离的 Claude Code 2.1.336 和 Codex CLI 0.175.0 已执行原生命令能力和登出探针。真实 Codex app-server 的有效配置探针确认 `editroom_magic` 使用指定的草稿路径，已有用户 MCP 被停用，原 `read-only` 沙箱及 `on-request` 审批规则仍生效。未使用真实账号发起模型请求，未修改本机客户配置和凭据。
- `editroom_qt_magic_test` 的受控提供方经过真实回环 HTTP 访问 Qt，验证 Claude/Codex 流式输出、私有地址、并发草稿、草稿历史、登出、失败、超时、取消、过期、中文空格目录、本地自动剪辑、预览和一次撤销。中英文 UI 回归经顶部 Magic 按钮开启本地剪辑，从真实草稿渲染预览并丢弃，原工程保持空时间线。

这一轮的预演是可定位的画面预览。Swift 的草稿表演、多游标、完整音频预演、`@` 提及、请求历史、自然语言 Local 配方和离线模型仍待实现或验收。草稿内的撤销重做已有回归，真实登录模型对具体媒体请求的规划质量仍待实测。
