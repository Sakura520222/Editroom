# Windows Magic 草稿

从 Qt 顶部工具栏打开 **Magic**。本地请求留空时使用已有 `auto_edit` 的 plain 配方。对已有视频或照片的时间线，也可以输入 `添加标题“片名”在结尾` 或 `Add title “Name” at @playhead`。这一分支沿用 Swift `LocalTitle` 的叠加轨、位置、时长和淡入淡出行为，支持开头、结尾、播放头、标记和时码。Claude Code 和 Codex 接受剪辑请求，模型名及低、中、高推理强度可按次选择，空缺时使用客户端默认值。

编辑进行时可停止。进入草稿后可以播放实际音视频、定位、调整监听音量，以及在 Windows 默认音频输出发生改变后重连。进入草稿时原工程的预览暂停并交出播放设备，丢弃或换标签时草稿释放设备，原工程保留原播放位置。草稿的撤销重做不会改变原工程的时间线。按 **应用草稿** 后，整份草稿成为原工程的一次撤销步骤。

外部请求可以引用 `@media:素材名`、`@folder:目录名:only`、`@clip:片段名`、`@selected`、`@in-out`、`@playhead`、`@00:00:04:12` 和 `@marker:标记名`。目录默认包含子目录，`:only` 只列当前目录的素材。编辑器在发出请求前解析引用，把工程内 ID、时间或范围随原文交给提供方。输入 `@` 后可通过项目引用菜单补全。请求历史保存到工程的 Swift 兼容 `magicHistory` 字段，最近 20 条去重请求可选回输入框。工程撤销重做照常保留请求历史。

## 私有会话与提供方

- Swift 的 `MagicAgent` 确定 CLI、检查登录并把 `MCPDraft` 地址交给提供方。Qt 为每次外部 Magic 启动独立回环端口和随机 URL。固定端口上的常规 MCP 服务和 AgentConnect 的持久设置仍由原入口管理。Magic 可在常规服务关闭或默认端口被占用时使用。
- 草稿持有 C 工程副本和自己的撤销历史。会话开放时间线编辑、当前工程、已有素材、帧、缓存检索和分析。保存、导出、导入、下载、磁盘笔记、直接转写和任意文件 LUT 均不开放。Claude Code 和 Codex 的草稿结束后会关闭私有 URL。
- Qt 以临时空目录和实际 Windows 原生 CLI 运行。Claude Code 使用 `--strict-mcp-config` 与流式 JSON，关闭内置工具。Codex 先用 app-server 读取有效 MCP 条目，用本次 `-c` 覆盖停用其他已配置 MCP，并注册 `editroom_magic`，工作目录与会话均为临时。已有同名条目会阻止启动，以免改用既有服务器。两个提供方沿用各自的审批和沙箱；如果用户策略拒绝工具，草稿不会被自动应用。 [Claude Code CLI 参考](https://code.claude.com/docs/en/cli-reference) [Codex CLI 参考](https://learn.chatgpt.com/docs/cli/reference) [Codex app-server 配置读取](https://learn.chatgpt.com/docs/app-server)
- 检查 CLI 能力和登录状态时不会打开登录页面。Qt 只在收到退出成功和结构化成功终止事件后提供草稿。进程失败、登出、流式超时、取消或原工程修订变化会丢弃草稿。成功也须由用户确认应用。

## 已验证范围

- 隔离的 Claude Code 2.1.336 和 Codex CLI 0.175.0 已执行原生命令能力和登出探针。真实 Codex app-server 的有效配置探针确认 `editroom_magic` 使用指定的草稿路径，已有用户 MCP 被停用，原 `read-only` 沙箱及 `on-request` 审批规则仍生效。未使用真实账号发起模型请求，未修改本机客户配置和凭据。
- `editroom_qt_magic_test` 使用受控 Claude/Codex 进程和真实回环 HTTP，检查结构化引用中的素材 ID、私有作用域、流式成功和失败、登出、超时、取消、并发实例、过期工程、历史保存重开，以及 Unicode 与空格路径。另用实际含音轨的素材与 SDL PCM 输出验证播放、监听音量、重连、切换标签、应用后交回设备和撤销。
- 中英文 UI 回归通过顶部 Magic 按钮检查历史回填、引用补全、本地剪辑和标题、草稿内撤销重做、播放及重连。尺寸为 1280×800 和 860×560。最终 Qt ZIP 在只有 Windows 系统目录的 PATH 下重跑该入口和受控提供方回归。

## 待对照的 Swift 行为

- `MagicShow` 从时间线锚点排程移动、剪切和检查器操作，用带依赖的编辑任务呈现多个游标，也能以单个命名游标播放代办序列。Windows 当前提供状态流与最终草稿回放，游标表演和细粒度工具过程待迁移。
- `LocalBrain` 的 Foundation Models 结构化配方、结合场景判断的自然语言、标题以外的组合命令及推荐请求待迁移。本地已提供 plain 快速剪辑和显式标题指令。请求历史以菜单回填，Swift 输入框的历史快捷键和自动推荐待迁移。
- 实际账号处理具体素材的结果、物理扬声器之间的热切换、干净 Windows 11 系统和真实 Swift 工程互读仍待实测。
