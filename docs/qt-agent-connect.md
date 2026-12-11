# Windows 外部代理连接

从 Editroom 的 **设置 → 外部代理连接** 查看客户端配置状态。连接使用现有的 `http://127.0.0.1:47920/mcp`。先在 Editroom 启用外部代理。默认端口被占用时，已有的临时端口仍可通过复制地址使用，此时设置页会暂停写入固定端口的客户端配置。可从设置页断开已有条目。

| 客户端 | 配置与传输 | 发现与移动 |
| --- | --- | --- |
| Claude Desktop | 用户的 `claude_desktop_config.json`，运行绝对路径的 `editroom_qt.exe --mcp --mcp-port 47920`。使用已有 stdio 桥接 | 查找 Windows 本地、漫游及已初始化的 MSIX 重定向路径。实际配置有多个候选时显示冲突。移动或重新解压后，从新的 Editroom 选择 **更新路径**，仅替换此前由 Editroom 写入的启动命令 |
| Claude Code | 用户级 `.claude.json` 的 `mcpServers.editroom`，使用 Streamable HTTP。遵循 `CLAUDE_CONFIG_DIR` | 查找 CLI 和用户配置。项目内 `.mcp.json` 与逐项目本地配置由 Claude Code 按其优先级处理，与 Editroom 安装路径无关 |
| Codex | `CODEX_HOME/config.toml` 的 `[mcp_servers.editroom]`，没有覆盖目录时使用用户 `.codex`。使用 Streamable HTTP | 查找 Windows CLI 和用户配置。项目配置、配置档和 WSL 状态由各客户端处理，与 Editroom 安装路径无关 |

Claude Desktop 6.6395.0.0 的实际配置位于 `%LOCALAPPDATA%\Claude\claude_desktop_config.json`。兼容发现公开 SDK 所列的 `%APPDATA%\Claude` 布局。Claude Code 2.1.336 的 CLI 已在不含实际凭据的隔离进程中验证 `CLAUDE_CONFIG_DIR/.claude.json` 用户作用域。Codex CLI 0.175.0 同样验证了 `CODEX_HOME/config.toml`。 [Claude Desktop 旧版配置位置](https://py.sdk.modelcontextprotocol.io/get-started/real-host/) [Claude Code MCP 作用域](https://code.claude.com/docs/en/mcp#user-scope) [Codex 状态目录](https://learn.chatgpt.com/docs/config-file/environment-variables) [Codex MCP 传输](https://learn.chatgpt.com/docs/extend/mcp?surface=cli)

## 配置保护与边界

- **已配置**表示找到了 Editroom 管理的条目。客户端生效还取决于运行状态、作用域及组织策略。保存后按设置页提示重新启动客户端或打开新会话。Editroom 菜单的 **启用外部代理** 仍控制整个本地服务。
- 仅在用户选择连接、更新路径或断开时写入配置。JSON 只修改目标成员，保留其他字段的原始字节、顺序和行尾。Codex 使用 toml++ 校验 TOML，并增删带归属注释的条目。独立凭据文件、项目和组织配置均在写入范围之外。
- 已有同名条目或用户修改过的管理条目报告冲突。无法无损扩展的内联 TOML 表、重复 JSON 键、损坏文件和锁冲突均保留原内容。写入使用独立锁文件、提交前内容复核和原子替换。断开只移除仍能确认归属的条目。由 Editroom 创建的空配置文件可保留，原有文件的无关内容可原样回读。
- 这套接入沿用 Windows 本机 MCP 服务。Claude Desktop 的实际重启加载、组织管理策略、远端执行器及 Magic 的自然语言/provider、已登录外部代理的自动驱动仍待独立验收。

## 回归

`editroom_qt_agent_connect_test` 使用临时客户端配置和真实 Qt MCP 监听器，覆盖默认端口占用和关闭、重复启用、保留原始配置、冲突、锁定、断开、Unicode 空格路径及移动后的 stdio 握手。便携包测试使用其中的 DLL，在系统 PATH 下运行移动后的桥接，读取项目响应后退出桥接。

在本机指定 `EDITROOM_AGENT_TEST_CLAUDE` 和 `EDITROOM_AGENT_TEST_CODEX` 还可运行真实 CLI 探针。Claude Code 对隔离设置显示 Connected，Codex app-server 从隔离设置通过 HTTP 枚举出 `get_project`。测试使用临时配置根和独立子进程环境。 [Codex app-server MCP 发现接口](https://learn.chatgpt.com/docs/app-server#supported-api-methods)
