# Windows Qt 首发候选说明

当前主应用为 Windows 11 x64 的 Qt 6 Quick 前端，C++20 应用层复用原有 C17 工程核心、MLT 和 FFmpeg。解压 `Editroom-<label>-windows-qt-x64.zip` 全部内容，双击根目录 `Editroom.cmd`，或运行 `bin/editroom_qt.exe`。保留 `.room` / `.cutplay` 格式，不迁移或删除 Swift/GTK 源码。

## 本批变化

- Windows 新构建默认启用 Qt；GTK 基准需显式启用。Qt 包是默认打包目标；GTK 参考 ZIP 保留原有 `bin/editroom.exe` 入口。
- Qt MCP 提供 Swift 的全部 44 个工具名称，另有 `cancel_export`。新增真实后台 `analyze_media`、原子 `set_effects`、确定性 `auto_edit` 规划/改善，均使用界面共享工程、撤销与导出链路。
- 效果支持 Hue/Saturation、Levels gamma 往返、部分更新及移除、遮罩/键控/阴影；Voice Isolation 在 Windows 明确拒绝，不用普通降噪冒充。
- `auto_edit` 在空时间线从库规划，在已有画面剪辑时改善；整次只占一个撤销步骤，并拒绝过期、冲突或已取消的后台结果。无自然语言配方和 macOS 多游标表演。
- 便携包收集 Qt 平台插件、QML、翻译和媒体运行库，附匹配源码、许可证、构建材料及 SHA-256；MLT 构建包含 SDL2 帧所有权与原生格式缩放补丁，libtiff 禁用 GPL JBIG。新增性能补丁仅进入重新构建的候选，不属于 `9645c40` 旧 ZIP。

## 使用前请确认

H.264 使用系统 Media Foundation；Windows N 需要 Media Feature Pack。SDR HEVC 使用 Kvazaar；有限 HLG 导出需要支持请求格式/尺寸的 NVENC 或 AMF 设备。Whisper 需自行配置 CLI 与模型，默认不随包附带。应用尚未代码签名，SmartScreen 可能提示未知发布者；不得为此关闭系统防护。

4K60 实时性能尚未达标。当前验收能证明指定合成媒体的定位、内容同步和导出，不代表物理音频设备及屏幕呈现时钟已验收。Magic/provider/AgentConnect、场景搜索、Apple Voice Isolation、完整 HDR 合成、真实 Swift GUI 工程与目标剪辑器 FCPXML 导入仍有未完成项。macOS Qt 不在本次发行范围。

源码 CI、Release 远端构建、干净系统和本地 PATH 隔离是不同层级。只有最终报告中列明的本次提交/包才是本次证据；仓库 Actions 若禁用，则不得发布为全部验收完成。完整状态与 owner 验证清单见仓库 `docs/qt-final-report.md`、`docs/c-port-parity.md`。许可证与用户替换共享库的说明在 `licenses/README.md`。
