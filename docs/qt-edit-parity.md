# 阶段 3 素材与剪辑行为验收（2026-12-08）

## 接手盘点：三档状态

“已勾”表示既有清单有测试依据，仍需本轮复跑；“未验”不等于没有代码；不以本轮有限夹具代替完整 Swift 实机对照。

| 档位 | 条目 | 现有依据 / 缺口 |
| --- | --- | --- |
| 已勾 | 文件/目录/Unicode 导入、排队、放置、联动切分、撤销重做、工程重开 | `qt_integration`、`qt_mcp_project` |
| 已勾 | 重定位、重读、目录更名/覆盖、隐藏项、源缩短后修剪 | `qt_media_edit`、`qt_media_watch` |
| 已勾 | 波纹删除/修剪、空隙、音画分离、轨道锁定、覆盖、跨工程剪贴 | `ripple_edit`、`track_edit`、`clipboard`、`qt_integration` |
| 已勾 | MCP 工程/剪辑/历史/轨道/范围、标题/实色、速度/调色/变换 | `qt_mcp_project`、`qt_mcp_edits`、`qt_mcp_timeline`、`qt_mcp` |
| 未验 | Swift 自测 `TRACKS`、`OVERWRITE LINKS`、`RANGE`、`STICKY EDGE`、`STICKY`、`RIPPLE TRIM`、`GAPS+PASTE` 等完整等价移植 | 当前有专项回归，不等于这些命名用例已逐条运行 |
| 未验 | 系统文件对话框、Explorer/Finder/Dock、回收站、真实跨卷/SMB、安全书签、promised files | 需平台/交互及真实环境证据 |
| 未验 | 多流音频选择/全部流展开、完整撤销库行为、连续拖动合并与 200 步历史 | 需明确与 Swift 行为的差异和产品决定 |
| 已补齐 | MCP `analyze_media`、`set_effects` | 2026-12-10 补真实后台分析及效果渲染回归，见 [分析说明](qt-media-analysis.md) 与 [效果说明](qt-effects.md)；不以 UI 局部效果推断 MCP 覆盖 |
| 已补齐 | MCP `auto_edit` | 空时间线规划、现有剪辑改善、真实导出及取消/冲突安全；见 [自动剪辑](qt-auto-edit.md) |
| 未实现 | Magic 草稿/预演、完整场景索引、提供方/AgentConnect 平台集成 | 后续阶段，不在本轮凭剪辑冒烟勾选 |

## 新增媒体链与 Swift 锚点

`editroom_qt_edit_parity_test` 现场生成 H.264/AAC（320×180 24 fps 单音流、640×360 60 fps 双音流）及 H.265/AAC（256×144 25 fps 单音流、480×270 30 fps 双音流），中文空格路径，4 秒；ffprobe 独立确认编码与流数。使用现有 UCRT64 FFmpeg 的 libx264/libx265，不能静默跳过编码器缺失。

每个夹具通过 Qt 公共控制器导入 → 放置 → 音画联动切分 → 首尾修剪 → MCP 移动 → 无效修剪回滚 → MCP 联动删除 → 入出点与交叉清除 → 六次撤销/六次重做 → `.room` 保存重开，比较整个项目 JSON（含 UUID、轨道、源起点和链接），不是只数片段。

左右音画链接互相指向、两端时长和源进点均断言；以 0.51/1.51 秒验证 30 fps 工程的帧对齐，重开后实际 MLT 解码一张编辑结果。输入源流数由 ffprobe 确认，不将“工程有两个音轨”混同于“源文件有两条音频流”。

| 语义 | 未修改的 Swift 基准 | 断言 |
| --- | --- | --- |
| 联动组展开/分割 | `Project.linked` / `Project.split`，`EditorModel.split` | 左右各一组，右段新身份与源起点 2 秒 |
| 修剪 | `Clip.trimHead` / `trimTail`，MCP `trim_clip` | 2.5–3.5 秒、源进点 2.5 秒、联动时长一致 |
| 移动与删除 | MCP `move_clip`、`delete_clips`，`Project.remove` | 链接组移到 5 秒、删除整组、失败不改变工程/历史 |
| 入出点 | `EditorModel.setInPoint/setOutPoint` | 帧对齐；入点越过出点时清空出点；撤销恢复 |
| 单次事务 | `EditorModel.mutate`、MCP `history` | 每个有效剪辑一次撤销；失败不增加一步；保存不增加一步 |

这里是根据 Swift 源码语义写出的确定性期望，不宣称本机实际运行了 Swift UI/剪辑引擎。双音流输入只验证探测和编辑链，当前放置生成一个链接音频片段；不宣称两条源音流均被选中、混音或可单独选择。

## 发现的差异与待决策

> 以下为阶段 3 当时的历史状态。owner 于 2026-12-09 决定对齐 Swift；后续实现、200 步实测预算和最新验证见 [Qt 撤销边界与快照预算](qt-history-budget.md)，不再沿用下面的 `KNOWN DIFFERENCE` 断言。

- **素材库历史**：Swift `EditorModel.importFiles` 直接追加素材，`undo/redo` 保留当前库和重定位；Qt `importFinished` 提交整份工程快照，`restore` 替换所有状态。新增测试明确刻画“导入 → 撤销库为空 → 重做恢复”，并打印 `KNOWN DIFFERENCE`，这不是 Swift 对齐通过；现有 `qt_media_edit` 还依赖重定位可撤销。需 owner 决定跟随 Swift 的库独立历史，还是保留 Qt 现行产品行为，涉及导入、重定位、目录监测和删除恢复，不在本轮擅改。
- **历史深度**：Swift `mutate` 上限 200；Qt `commit` 为 64。当前六步链通过，不宣称深度等价；统一上限/内存预算待决定。
- **工具入口与 UI 不是同一覆盖面**：阶段 3 当时缺三个工具；2026-12-10 已实现并实测 `analyze_media`、`set_effects` 和 `auto_edit`，详见各专项报告，不因 UI 功能存在而推断 MCP 覆盖。

owner 可分别决定两件事：（1）跟随 Swift，把素材库从剪辑历史中解耦，或明确接受 Qt 的完整快照行为；前者会改变“撤销导入/重定位”和异步目录发现后的恢复，需要联动现有测试，后者意味着撤销旧剪辑可能恢复旧库状态，不应继续称完全等价。（2）将上限统一为 200，或保留 64 并接受较早编辑不可撤销；提高上限需评估大工程快照内存，不改变文件格式。两项本轮均**挂起待决策**，没有业务修复或 Swift 基准改动；确定性六步剪辑事务和失败回滚已通过，但不抵消这些差异。

## MCP 清单与覆盖

新测试从 `MCPTools.swift` 的 `tool("...")` 读取 44 个声明，并与真实 Qt HTTP `tools/list` 比较：截至 2026-12-10 全部存在；额外 `cancel_export`，合计 45 个。名字/数量发生变化即失败，防止缺口清单过时；这不代表 Apple 专属功能和 Magic 自然语言配方已迁移。

| 工具 | 本轮执行的 CTest |
| --- | --- |
| `get_project`、`list_media`、`import_media`、`add_clip`、`save_project` | `qt_mcp_project`；新测试补真实 H.264/H.265 编码链 |
| `split_clip`、`trim_clip`、`move_clip`、`set_speed`、`add_track`、`set_marker`、`set_in_out` | 新测试逐个有效调用并撤销，补 UI/MCP 混合历史；旧 `qt_mcp` 仅覆盖其中部分 |
| `delete_clips`、`duplicate_clip`、`detach_audio`、`reverse_clip`、`freeze_frame`、`set_audio`、`set_transition` | `qt_mcp_edits` |
| `add_title`、`set_title_style`、`add_solid`、`set_solid_color`、`delete_markers` | `qt_mcp_edits` |
| `list_looks`、`set_grade`、`set_speed_ramp`、`set_transform`、`note_media`、`download_media` | `qt_mcp_edits`（下载为本机受控服务器，不访问真实版权素材） |
| `set_track`、`set_sequence`、`playback`、`history` | `qt_mcp_timeline` |
| `get_frame`、`look_at_media`、`export`、`export_status`、`cancel_export` | 既有 `qt_mcp_images` / `qt_mcp_export` 全量复跑；不是本阶段画质/性能验收 |
| `get_transcript`、`search_media`、`set_captions` | 名字已公布；真实 Whisper 与字幕语义属于转写/字幕阶段，本轮不冒充复验 |
| `analyze_media` | `qt_media_analysis`、`mcp_analysis`：音频节奏、视频/照片采样、人脸、缓存、后台取消及 HTTP/stdio |
| `set_effects` | `qt_mcp_effects`、`fades`：Hue/Saturation、Levels、蒙版、绿/蓝幕、原子更新、工程往返及实际预览/导出音画 |
| `auto_edit` | `qt_mcp_auto_edit`：plain 规划/改善、音乐节拍、一次撤销、实际导出、后台取消、文档和修订冲突、HTTP/stdio |

Whisper 不影响素材导入或基础剪辑，留到字幕/转写阶段配置真实 CLI、模型和语音夹具；4K60 实时播放、长 GOP 延迟、物理音画同步留阶段 4。新增 60 fps 是低分辨率导入/编辑正确性，不是 4K60 性能验证。

## 验证结果

- 本机现有 UCRT64 联合构建完成；新增聚焦测试 **1/1 通过，7.17 秒**，四种编码/音流夹具全部运行，未跳过编码器。
- 同一提交 `0f9a4d0` 本机 Qt/GTK 联合完整 **50/50 CTest 通过，177.78 秒**；新增链在全量中用时 7.24 秒。媒体导入/监测、Qt 窗口集成、全部已注册 MCP 专项、轨道/波纹/剪贴板、工程互读及媒体导出回归均执行。使用 offscreen/software、SDL dummy；不代表物理音频/系统文件对话框实测，也不含本机未注册的 Swift 或真实 Whisper。
- 提交 `0f9a4d09ca8440f2ac90bcaff0d4b15d802ff2d8` 已 push，Windows Actions [48092217752](https://github.com/Sakura520222/Editroom/actions/runs/48092217752) **两 job 全绿**：C/GTK 3 分 40 秒、Qt 7 分 58 秒。Qt 独立集成 1/1（16.51 秒），其余 47/47（127.64 秒）；新增 `editroom_qt_edit_parity_test` 确实编译并运行通过（4.64 秒），不是仅有测试注册。
- 日志位置：`build/qt-port-stage1/Testing/Temporary/LastTest.log` 和下载的 `build/stage3-windows-ci.log`。历史证据不计入本轮通过数；最终证据提交仅修改中文验收文档，验证实现的 SHA 为上述 `0f9a4d0`。
