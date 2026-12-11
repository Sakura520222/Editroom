# Editroom 迁移功能对照与验收

行为基准为本仓库 Swift 版 `ebbcf8e`。功能清单来自 [README](../README.md)、[应用菜单](../Editroom/App/EditroomApp.swift#L243)、[快捷键动作](../Editroom/App/Shortcuts.swift#L105)、[项目模型](../Editroom/Model/Project.swift)、[MCP 工具定义](../Editroom/MCP/MCPTools.swift)和 [Swift 自测](../Editroom/App/SelfTest.swift)。Swift 自测用例名称用于定位行为和素材要求。

交付目标使用 C++20 应用层和 Qt 6 Quick/QML 界面，通过 C ABI 复用现有 C17 工程模型与剪辑命令，媒体层继续使用 MLT 和 FFmpeg。当前只验收 Windows 11 x64；**macOS 构建、parity、发行及 runner 容量工作已按 owner 决定移出范围（2026-12-09）**，下文历史记录及未完成项保留，不再作为当前门禁；Swift 仍作为 Windows 行为基准且平台抽象保持可移植。下文已勾选的 C/GTK 实测是回归基准，切换主入口前仍需通过 Qt 应用的正常操作路径验证。

## Qt 迁移进度

- 本批 Windows Qt 默认入口、发行材料、实际包与 CI/干净系统未验项集中在 [终点批次报告](qt-final-report.md)：独立发行全量 63/63、200 次启停和 `9645c40` 最终双包本地验收通过，Qt 最终 ZIP 再次验证真实 Whisper/效果/分析/自动剪辑/更新。工具名称对齐及本地构建通过不代表正式放行；未勾选的 Magic、平台、完整 HDR、4K60 和发布门禁继续保留。

- [x] 2026-12-10 补齐 MCP `analyze_media`、`set_effects` 和 `auto_edit`，44 个 Swift 工具名称全部对齐，保留额外 `cancel_export`。真实后台分析、效果像素、自动剪辑规划/改善、单次撤销、取消/冲突安全及实际导出进入专项回归；不代表 Magic 配方、AgentConnect、Apple Voice Isolation 或所有参数组合完全等价。见 [MCP 对比矩阵](qt-edit-parity.md)、[自动剪辑](qt-auto-edit.md)、[效果](qt-effects.md) 和 [媒体分析](qt-media-analysis.md)。

- [x] 2026-12-09 撤销语义后续：Qt 导入/重定位移出剪辑历史，素材删除恢复和 redo known-ID 边界对齐 Swift；历史从 64 提升至 200，附每工程 256 MiB 保留预算，大工程会提前淘汰旧步骤。实现提交 `0d55d43` 本机 53/53 通过；该提交的 Windows Qt scrubbing 堆损坏由后续 `acfef68` 的 MLT 所有权补丁修复，后者双 job 全绿。完整边界及证据见 [撤销预算报告](qt-history-budget.md)。下文阶段 3 的库历史差异和旧整库回滚描述为历史状态，不作为当前语义。

- [x] 阶段 3 新增四组真实 H.264/H.265、不同分辨率/帧率、单/双源音流及中文空格路径的导入剪辑链 CTest，覆盖联动切分/修剪/移动/删除、失败回滚、六次撤销重做、入出点和保存重开；聚焦本机 1/1 通过（7.17 秒），提交 `0f9a4d0` 联合完整 **50/50 CTest 通过（177.78 秒）**，已注册 MCP 工程/剪辑专项全部复跑。MCP 44 个 Swift 声明与真实 Qt 清单比较，缺 `analyze_media`、`auto_edit`、`set_effects`，不勾选完整工具契约。素材库撤销/历史深度差异明确保留待 owner 决策，详细三档盘点与验证状态见 [阶段 3 行为验收](qt-edit-parity.md)。
- [x] 阶段 3 提交 `0f9a4d0` 的 [Windows Actions](https://github.com/Sakura520222/Editroom/actions/runs/48092217752) C/GTK、Qt 两 job 全绿；Qt 独立集成 1/1 与其余 47/47 通过，新增编码媒体剪辑链 4.64 秒。此为源码验收，不代表真实 Swift UI、所有媒体格式、库历史等价或正式发行。
- [x] 阶段 2：提交 `4fb89f5` 已 push，远端 Windows 源码 Actions 的 C/GTK、Qt 两 job 已通过（[48077848914](https://github.com/Sakura520222/Editroom/actions/runs/48077848914)）；Qt 独立集成 1/1 与其余 46/46 全绿。本机 Qt/GTK 联合完整 **49/49 CTest 通过，174.60 秒**，包含新增 Qt 公共控制器工程读写与四类路径测试。Swift 参考实际执行、构造夹具字段矩阵、离线路径与真实卷/SMB 的边界见 [工程兼容验收](qt-project-compatibility.md)。不代表真实 Swift GUI 样本验收完成。
- [x] （历史）阶段 2 Swift 存储层互读：提交 `e2df731` 的 [Windows Actions](https://github.com/Sakura520222/Editroom/actions/runs/48084731260) 全绿；[Intel macOS 互读 job](https://github.com/Sakura520222/Editroom/actions/runs/48084731284/job/147542037118) 实际编译 Swift 6.1.2 Foundation 参考，构造 `.cutplay` / `.room` 的 Swift → Qt → Swift 与 Qt → Swift 逐字段通过，项目测试 **6/6，53.76 秒**。Apple Silicon job 未取得 runner 后取消。~~完整 macOS/arm64 验收仍待 runner 容量~~ **owner 决定移出范围（2026-12-09）**；不再等待容量或复验。

- [x] 2026-12-08 本次阶段 1 重新验收：沿用遗留实现，在 `main`（owner 明确指定）用新目录 `build/qt-port-stage1` 完成 Qt/GTK 联合源码构建与 **44/44 CTest**；Qt-only 新目录源码构建与原生启动、GTK-only 新目录构建分别通过。原生 Windows/D3D11 窗口为 1280×800，确认 `visible=true`、`exposed=true` 和 `frameSwapped=true` 后退出 0。当前是 UCRT64 开发依赖验证，未重验历史发行 ZIP、真实 Whisper、4K60 或干净系统；后续 Windows 远端 CI 通过证据见上方阶段 2 记录。命令、版本锁、EXE 哈希、日志位置、阶段门和后续风险见 [Qt 迁移计划](qt-port-plan.md)。下列较早功能证据保留，不能视为本次全部重新验收。
- [x] Windows UCRT64 可用 `-DER_BUILD_QT=ON -DER_BUILD_GTK=OFF` 单独构建 Qt 应用。C++20 控制器通过 C ABI 使用当前的 C17 工程与媒体代码。Qt 编辑、撤销重做和 MCP 修改同一个工程，预览线程和导出任务读取对应快照。
- [x] [Qt 集成测试](../tests/qt_integration.cpp)覆盖中文路径导入、音画联动切分、撤销重做、来回定位时解码画面的变化、播放推进、`.room`/`.cutplay` 读写、工程搬迁后的相对路径、MP4 音画回读和入出点区间导出。Qt 窗口以实际工程启动，已用指针事件验证选择、定位、拖移、修剪和双击放置。
- [x] Qt 已接入回环 MCP 服务和 `--mcp` 桥接。集成测试通过 HTTP 增加标记，然后在 Qt 控制器中撤销、重做。独立测试用真实 Qt 程序验证 stdio 桥接。完整 MCP 工具和 Magic 仍按下文逐项迁移。
- [x] Qt 构建保留 C 核心的 `--format-check` 和发行版专用 `--check-for-updates` 入口。Qt 更新面板提供手动与自动检查、稳定版与测试版渠道、跳过和稍后提醒。下载验证 ZIP 文件头、长度和 SHA-256 后暂存。安装切换、重启和发布后的端到端更新仍待验收。
- [x] Qt 片段属性接入恒速与变速曲线、淡入淡出与曲线、片段增益、转场和生成标题/纯色样式。一次应用共享一个撤销事务。集成测试覆盖失败时回滚、变速和淡变同改、文字样式与撤销。
- [x] Qt 导出提供原比例、9:16、1:1、4:5、分辨率、质量和取景预览。Qt 与编码共用 C 画幅计算。实际回读验证了左侧取景的 80×100 HEVC。队列使用各任务入队时的工程快照，支持逐项取消，拒绝重复和等待期间发生变化的目标文件。HDR 路径的能力和限制另列。
- [x] WAV 和含音频的 MP4 可按混音导出，或选择 −14、−16、−23 LUFS。目标随导出任务保存，处理选定范围的完整 48 kHz 双声道混音，应用增益和四倍采样真峰值限制，裁掉前视延迟并补齐尾部。FFmpeg 回读验证了 WAV、H.264 和 HEVC 的响度、音频长度与画面。Windows 窗口从入出点导出的 1.5 秒 WAV 实测 −16.0 LUFS。[导出回归](../tests/export_loudness.c) · [响度与限制器回归](../tests/loudness.c)
- [x] Qt 的 MCP `export`、`export_status` 和 `cancel_export` 与界面共用导出队列。导出接收工程快照、入出点、画幅和响度目标。指定响度的结果返回编码成品的 LUFS 和真峰值。实际回读验证了 1 秒 −16 LUFS WAV 和 180×320 无声 HEVC。HTTP 和 stdio 实测等待超过四秒时，同一会话的其他请求仍可响应。切换标签、关闭原工程或删除 MCP 会话后，已提交任务继续运行。默认输出名遇到冲突会编号，最终保存使用独占提交以保护入队后出现的同名文件。[MCP 集成回归](../tests/qt_mcp_export.cpp) · [独占提交回归](../tests/export_loudness.c)
- [x] Qt 的 MCP `get_frame` 后台渲染原片时间线，内联返回长边最多 640 像素的 PNG。`look_at_media` 内联返回照片或最多 12 帧的 JPEG 联系表，按原始 PTS 选帧并沿用 Swift 的请求时间标签。HTTP 和 stdio 实测验证了切点、字幕、VFR、保留当前预览状态和大图响应。素材测试验证了旋转、非方形像素和带标记的 HLG/PQ 转 SDR，带 Display P3 ICC 的照片转为 sRGB。[Qt 图像回归](../tests/qt_mcp_images.cpp) · [原素材取帧回归](../tests/source_frames.c)
- [x] MCP 原素材取帧支持具有明确色彩标记的 10 位 Apple Log 和 Log 2 MOV，使用对应色域和 Swift 曲线转为 Rec.709。两种合成 ProRes HQ 样本均通过定量像素测试，冲突或未知标记和 ProRes RAW 有明确诊断。相机原片、Swift 实机像素对照及时间线播放和导出的 Log 色彩链仍待验证。[Log 原素材测试](../tests/source_frames.c)
- [x] Qt 已接入波纹删除、波纹首尾修剪、闭合空隙、音画分离、跨工程剪贴、轨道锁定、隐藏、静音、独奏、增益和排序。自动放置优先使用空闲视频轨和音轨。测试重复放置同一素材不会覆盖原有联动片段。
- [x] Qt 片段变换支持缩放、水平和垂直位移及三条独立运动。实测工程曲线往返、缩放后的画中画位置、竖幅画面适配及实际 H.264 像素。FCPXML 保留静态变换字段，动画曲线与 Swift 版同属未导出项。
- [x] Qt 调色支持曝光、对比度、饱和度、色温、色调、三色轮和分段亮度、内置 Look、`.cube` 和强度混合。共用 C 预览和编码链路验证颜色、透明度、工程重开与非顺序定位。本阶段为 SDR 调色。
- [x] Qt 效果面板接入旋转圆角遮罩、羽化与反选、绿幕/蓝幕、投影。实测预览和 H.264 解码像素。羽化与阴影使用 CPU 近似算法。优化的独立 LGPL 构建在当前主机验证了全分辨率 4K 效果像素，单次定位约 0.30–0.50 秒，实时性能仍待优化。
- [x] Qt 支持将 UTF-8 SRT 或 Swift 词级时间戳缓存导入关联的声音片段，在时间线查看字幕、改词、调整大小、位置及样式，并在预览与 MP4 上渲染。实测字幕随切分和变速、画幅变化保留正确时序及高亮。跨工程粘贴会重映射字幕源 ID 并保留目标已有字幕，MCP 可读取字幕轨道状态。
- [x] Qt 字幕面板可选用本机 `whisper-cli` 和模型进行离线识别，保存用户选择的程序、模型和语言，显示进度并允许取消。Windows 使用 whisper.cpp b5907、tiny.en Q5_1 模型和带延时英语音轨的素材，实测 Unicode 路径、源时间校正、修改素材后拒绝旧识别结果，以及将词级时间戳写回选中片段。自动语言和多语言准确度仍待验收。
- [x] Qt 的 MCP `get_transcript` 可在后台转写整条原素材，返回以源时间为准的句子、停顿和可选的词级时间。`search_media` 用素材名称和已有转写匹配连续词组，查询不会启动识别。字幕面板和 MCP 共用按源文件及识别环境身份校验的本地缓存。Windows HTTP 和 stdio 验证了 1.384 秒的首词和短语命中，新进程可查回原结果，同大小同修改时间替换素材后旧结果失效。场景索引仍待迁移。[MCP 转写回归](../tests/qt_mcp_transcription.cpp)
- [x] Qt 的 MCP `playback` 和 `history` 使用当前标签的播放控制和撤销历史。定位沿用 Qt 时间线范围。Qt 与 C/GTK 共用 `set_track` 和 `set_sequence`，每次有效修改提交一条历史，参数作为整体校验。HTTP 和 stdio 实测了原片切点两侧的换帧、轨道隐藏和撤销后的画面、序列尺寸与帧率及 HDR 设置，以及标签页隔离。[Qt MCP 时间线回归](../tests/qt_mcp_timeline.cpp) · [C 模型回归](../tests/track_edit.c)
- [x] Qt 的 MCP `import_media`、`add_clip` 和 `save_project` 沿用 Swift 契约。导入先校验路径存在，文件夹保持关联并随后续扫描更新；`add_clip` 接受素材 ID 或名称，默认放在目标轨道末尾并按帧对齐，视频自动链接到该时段空闲的音轨，支持轨道、源起点与时长参数，锁定轨道和越界源起点报错；从未保存路径的工程拒绝 MCP 保存。导入不占剪辑撤销步骤，剪辑提交到界面共用的撤销历史。真实素材实测了多文件与文件夹导入、默认与显式放置、保存后关闭标签从磁盘重开，以及 stdio 桥接追加剪辑并保存后的完整回读。[Qt MCP 工程回归](../tests/qt_mcp_project.cpp)
- [x] Qt 的 MCP `delete_clips`、`duplicate_clip`、`detach_audio`、`reverse_clip`、`freeze_frame`、`set_audio` 和 `set_transition` 沿用 Swift 契约。删除作用于完整链接组并可波纹闭合空隙；复制按帧对齐落位并覆盖覆盖区间；反向切换链接组的源区间并镜像变速曲线；冻结帧在组内切分、插入静帧并把后续片段连同链接整体后移；电平与淡变按 -60…12 dB 和片段时长钳制；转场校验相邻切口与视频轨道，`make_room` 保留 0.5 秒头部且清除转场不还原修剪。错误文案与 Swift 一致，均作为单条历史提交。真实素材实测了全部工具的默认与显式参数、锁定与不存在 ID 的报错、撤销还原，以及 stdio 桥接删除冻结帧并保存后的回读。[Qt MCP 剪辑回归](../tests/qt_mcp_edits.cpp)
- [x] Qt 的 MCP `add_title`、`set_title_style`、`add_solid`、`set_solid_color` 和 `delete_markers` 沿用 Swift 契约。标题默认选 V2 以上首个空闲轨道（无则新建），实色选择首个空闲视频轨道；标题的字词、字号、颜色、位置、描边与阴影，实色的十六进制颜色（含默认黑与非法报错），以及标记的单个、全部与空参删除均与上游一致，并经保存重开逐字节回读。字体名按原样透传（未做本机已装字体校验，与 Swift 的差异）。`er_project_add_text`/`er_project_add_solid` 增加可选轨道参数，GTK 与 Qt 调用点保持自动选轨行为。[Qt MCP 剪辑回归](../tests/qt_mcp_edits.cpp)
- [x] Qt 的 MCP `list_looks`、`set_grade` 和 `set_speed_ramp` 沿用 Swift 契约。`list_looks` 返回九个内置 look；`set_grade` 接受 clip_ids 或单个 clip_id，look 支持内置名称与 .cube 路径（校验存在与三维表解析），曝光/对比/饱和、强度、色温色调与三段电平按上游范围钳制，enabled 关闭生效，全中性时清空调色（保存回读 grade 为空）；音频、标题与实色分别给出上游同款拒绝文案。`set_speed_ramp` 在链接组上以 `around` 缓入 `speed`、`ease` 控制过渡、`to` 省略时快段延伸到源末尾（退出速度即中段速度），`remove` 恢复匀速，越界与缺参文案一致。实测保存回读调色与曲线字段，以及 stdio 桥接共用的编辑链路。[Qt MCP 剪辑回归](../tests/qt_mcp_edits.cpp)
- [x] Qt 的 MCP `set_transform` 沿用 Swift 契约。缩放(0.05…10)与位移(±5)钳制，`focus_x/y` 按焦点取景换算；zoom/x_move/y_move 支持 in、in_out、out、off，起点、时长、缓动与 `from`/`from_focus` 起点（省略 mode 的显式 `from` 隐式全片段平移），复位清空变换；放大超过一帧时按 Swift `clampOffsets` 限制取景偏移；恒等变换不落盘。音频与标题分别给出上游同款拒绝文案。实测焦点取景、定时推近与复位后的保存回读，以及 stdio 桥接共用编辑链路。变速曲线移除后片段保持当前速度（与 Swift 一致）。[Qt MCP 剪辑回归](../tests/qt_mcp_edits.cpp)
- [x] Qt 的 MCP `note_media` 沿用 Swift 契约：按素材写入本机笔记（新建 csrc/media_notes.c，存于用户数据目录的 Editroom/Notes，键为路径加大小与修改时间的指纹，上限 800 字符），替换旧笔记并拒绝空文本与未知素材，文案与上游一致；`list_media` 随素材回传 "notes"。实测保存后回读、空文本与未知 ID 报错。`analyze_media` 的时刻评分、人脸与稳定性分析仍待迁移。[Qt MCP 剪辑回归](../tests/qt_mcp_edits.cpp)
- [x] Qt 的 MCP `download_media` 沿用 Swift 契约：https 直链校验（环回 http 仅为本地端到端测试放行），下载到工程的 Downloaded Music 目录（未保存时在应用数据目录），按 URL/服务端/类型推断扩展名，文件名清洗至 80 字符并自动编号，200 MB 上限、空文件与非音频（探测需有音轨且至少 1 秒）分别按上游文案拒绝；来源页、许可与下载时间记入 Sources.txt，文件随即入库并返回 `added`/`saved_to`/`note`。`ErMcpActions` 新增 download_start/poll/free 异步通道，Qt 侧 QNetworkAccessManager 实现。测试用本机 TCP 服务器覆盖成功下载、许可记录、非 https 拒绝与网页假链接拒绝。[Qt MCP 剪辑回归](../tests/qt_mcp_edits.cpp)
- [x] Qt 的 MCP `set_captions` 接入共享离线识别与字幕核心，支持默认或显式链接声音片段、字号与位置钳制、高亮、隐藏、逐片移除及移除整轨。返回 Swift 的 `{"captions": ...}` 包装（移除整轨为 null），`get_project` 返回样式、片段 ID、总块数及前 60 块的时间与文字。修改先在副本完成，再作为一条撤销历史提交；识别期间工程修改、替换或关闭时拒绝陈旧结果。真实 Whisper 回归覆盖未配置拒绝、识别、重复操作、撤销重做和并行标记编辑保留。`edit` 接受 `{at, text}` 数组，按操作前布局匹配包含该时刻的字幕，或在前后 0.5 秒内选择中点最近的一块；同词数逐词替换、不同词数合并覆盖原始词、Unicode 空白输入删词，并保留来源身份以支持再次改词与重新分句。支持隐藏轨改词、新建字幕同时改词，非法目标使整批操作回滚。HTTP 和 stdio 回归覆盖撤销重做与保存回读。[Qt MCP 字幕回归](../tests/qt_mcp_transcription.cpp) · [字幕核心回归](../tests/captions.c)
- [x] 2026-12-08 字幕切片：Windows 固定 LGPL 依赖联合构建 45/45、独立 Qt 发布构建 41/41 通过，补充字幕保存回读与缓存重开断言后聚焦回归连跑三次通过。`build/qt-mcp-captions-dist` 的运行包与对应依赖源码包均通过 SHA-256、CRC。最终 ZIP 全新解压至中文空格路径后，在系统 PATH 下通过格式检查、原生窗口播放、真实 MCP 字幕/转写测试及临时更新启动。[最终 ZIP 验收脚本](../scripts/windows/verify-qt-archive.ps1)；本地日志位于 `build/qt-mcp-captions-verify-release/verification.log`。不等同于干净系统或 GitHub Actions 验收。
- [x] 2026-12-08 MCP 改词补齐：工作区联合构建 45/45、独立 Qt 发布构建 41/41 通过；字幕核心、剪贴板及真实 Whisper MCP 聚焦回归各连续三次通过，C17 严格语法检查通过。此项属于源码构建验证，前述 `build/qt-mcp-captions-dist` 历史 ZIP 不包含这次改词功能，不能作为其便携发行包验收依据。
- [x] Windows 更新安装基础在隔离夹具内验证了 ZIP 校验和受限解包、目录替换、实际 Qt 启动及失败回滚。真实发布信任链和生产安装入口仍待完成。
- [x] Qt 标签页保有独立的编辑、撤销重做、播放位置及时间线视口。共享预览线程按顺序交接播放设备，剪贴板和导出队列在标签间共用，同一 MCP 会话随当前工程切换。测试覆盖不同画面的预览路由、真实音视频工程反复切换并播放、重复打开、跨工程粘贴、受保护的关闭及手动另存冲突。窗口测试同时验证了快捷键和关闭后台标签时继续播放。[Qt 集成测试](../tests/qt_integration.cpp)
- [x] Qt 的悬停预览（K）显示指针下的帧和时间码，保留时间线播放头。拖动试听（Shift+S）默认关闭，启用后从同一份 C 混音取 80 毫秒的 32 kHz 双声道片段，带短淡入淡出。已有混音的增益、淡变、变速重叠、静音和独奏与导出 WAV 重采样后的结果逐样本一致。Windows 的 SDL 磁盘后端回读验证了两声道电平和两端淡变，回归覆盖正常播放、素材监看和标签切换时的设备交接。内存试听上限为 45 分钟，物理音频设备待验收。[混音测试](../tests/scrub_audio.c) · [Qt 设备测试](../tests/qt_audio_scrub.cpp)
- [x] Qt 音频片段按可见区间绘制源 RMS 波形，随裁剪、倒放、变速和片段增益取样。音轨显示分轨电平，监看区显示主输出左右声道。Windows 窗口验证了实际波形、播放电平、暂停清空和试听指针对应的电平。电平按 Swift 的源波形估算。Qt 的波形和 C 混音分析在重启后可复用用户缓存，同尺寸同时间戳的源文件替换或缓存损坏会触发重建。[波形回归](../tests/audio_waveform.c) · [磁盘缓存回归](../tests/audio_waveform_cache.c) · [Qt 电平回归](../tests/qt_audio_scrub.cpp)
- [x] Qt 音轨右键菜单可以设置触发轨和压低幅度。改动可撤销，设置随 `.room` 保存和重开。双轨素材验证了触发前渐降、短间隔保持、重叠包络插值、结束后恢复，以及静音和独奏时的处理。正常播放的 48 kHz SDL 回读在稳定段测得 −18 dB。WAV 导出重采样和试听 PCM 逐字节一致。[自动压低音量回归](../tests/audio_duck.c)
- [x] Qt 接入空闲自动保存、最近工程及工作区恢复。连续两次强制终止后，按原顺序恢复了已命名、未命名及空白标签，并激活上次选中的未命名工程。测试还覆盖旧会话迁移、另存为、放弃修改、原文件重现和恢复快照重名冲突。[工作区测试](../tests/qt_workspace.cpp)
- [x] Qt 接收命令行、应用内拖放和系统文件打开事件。已实测中文路径的进程间转发、主进程异常终止后接管、启动与运行时分派、重复项目和并发导入排队，以及混合拖放后在实际窗口生成联动音视频轨。Windows 便携包提供可选的「打开方式」注册脚本。Windows Explorer 实际关联仍待验收；~~macOS Finder/Dock 实机~~ **owner 决定移出范围（2026-12-09）**。[Qt 集成测试](../tests/qt_integration.cpp)
- [x] 本地 Qt 便携包以独立 LGPL 媒体库构建，附 Qt 对应源码和 SHA-256。含中文和空格的暂存路径在移除 MSYS2 的 `PATH` 后通过实际编辑、媒体回读和导出验证。构建命令见 [Windows 构建与发版](../scripts/windows/README.md)。
- [x] Windows 标签工作流同时构建 GTK 和 Qt，分别验证便携运行，再用一份 SHA-256 清单核对两套运行包和对应源码。本地以工作流相同的双前端发行配置通过 23 项 CTest。稳定版和预发布草稿参数、校验失败及标签提交不匹配已通过离线模拟。[Windows 发版工作流](../.github/workflows/windows-release.yml)
- [ ] Windows Qt 首发发行仍待验收。实测措辞区分本地开发、独立 LGPL 媒体库发布构建、干净路径验证、干净系统验证和 Windows GitHub 托管工作流结果。
- [ ] （历史）[macOS Qt workflow](../.github/workflows/macos-ci.yml) 曾包含依赖检查、CTest 和 Cocoa 启动验证，保留 workflow 与脚本作为历史记录。~~真实 macOS runner、独立 LGPL 依赖构建和无 Homebrew 环境验收仍待完成~~ **owner 决定移出范围（2026-12-09）**；workflow 现仅手动触发，不修复、不重试。

## 已验证的 C/GTK 基准

- [x] CMake 在 Windows UCRT64 构建 C17 应用，GTK 4 提供编辑窗口，MLT 与 FFmpeg 提供基础解码、混音和编码。
- [x] [现有 C 集成测试](../tests/smoke.c)验证双视频轨和双音频轨、媒体片段放置与覆盖、音画联动切分与修剪、基础 `.room` / `.cutplay` 重定位、长 GOP 非顺序定位以及 H.264/AAC MP4 的画面切点和混音。
- [x] Windows 真实 GTK 窗口渲染过工程，编辑动作和拖动信号在 GTK 运行时得到验证。验收仍需覆盖原生鼠标输入、文件对话框、物理音频设备以及干净系统上的发行包。
- [x] [轨道测试](../tests/track_edit.c)和[波纹编辑测试](../tests/ripple_edit.c)覆盖轨道编辑、锁定行为、联动移动和覆盖、波纹剪辑、闭合空隙及分离音频。
- [x] C17 工程支持标记和入出点。[媒体集成测试](../tests/smoke.c)验证它们随工程重开，并检查区间播放停止位置和重基准导出的每一帧。
- [x] [淡变测试](../tests/fades.c)覆盖工程读写以及真实导出的画面和声音淡变。[导出测试](../tests/export_formats.c)解码检查 HEVC、WAV 和无音轨 MP4，并检查取消后原目标文件是否完整。FCPXML 输出通过[结构测试](../tests/fcpxml.c)，仍需在目标剪辑器验证导入效果。
- [x] [剪贴板测试](../tests/clipboard.c)、[重新链接测试](../tests/relink.c)和[媒体库移除测试](../tests/media_library.c)覆盖跨工程粘贴、素材时长变化和音画重新链接，以及从工程移除后保留源文件。GTK 窗口的动作和手势测试还覆盖了片段属性、素材筛选和跨窗口粘贴。
- [x] Windows GTK 实测了同时打开多个工程、最近工程、目录拖入与手动刷新、导出名称和目录记忆，以及已命名工程的自动保存。强制结束进程后，已命名工程的未保存编辑和未命名工程均可恢复，手动保存和明确放弃会清理各自副本。工程测试覆盖命名副本相对原目录重定位、未命名副本及旧 `.cutplay` 的空目录相对路径。
- [x] [时间映射测试](../tests/clip_time.c)覆盖恒速、冻结帧、反向、重开后的非顺序定位，以及导出切点、静音区间和反向声源顺序。GTK 实测恒速、撤销重做、反向切换和冻结帧命令。
- [x] Windows [构建](../.github/workflows/windows-ci.yml)和[打包发版](../.github/workflows/windows-release.yml)流程已写入仓库。独立媒体库构建在本机产出便携 ZIP、媒体库源码 ZIP 和 SHA-256 校验值。便携包解压到含中文和空格的路径后，在移除 MSYS2 的 `PATH` 下通过音视频验收。远端源码构建 Actions 已通过，远端发行打包与 Release 草稿仍待验证。触发方式见 [Windows 构建与发版](../scripts/windows/README.md)。

## 工程与媒体库

| 功能 | Swift 基准 | C 验收条件 |
| --- | --- | --- |
| 文件兼容 | [`SavedDocument`](../Editroom/Model/EditorModel.swift#L46)、[`Project`](../Editroom/Model/Project.swift#L488) | 用旧 `.cutplay`、当前 `.room` 和带全部可选字段的真实工程测试。读取旧版默认值。跨操作系统检查相对路径和素材 ID，验证 Swift → C → Swift 回读以及 C 文件独立打开。 |
| 保存与会话 | [`EditorModel`](../Editroom/Model/EditorModel.swift)、[`Workspace`](../Editroom/Model/Workspace.swift)、[`TabStrip`](../Editroom/UI/TabStrip.swift) | 新建、打开、保存、另存、最近工程及清空、外部文件关联、标签切换和关闭、退出前确认、自动保存、崩溃和重启恢复。两个打开工程各有独立撤销和播放状态。 |
| 素材操作 | [`MediaStore`](../Editroom/Engine/MediaStore.swift#L122)、[`LibraryView`](../Editroom/UI/LibraryView.swift)、[`WindowDrops`](../Editroom/UI/WindowDrops.swift) | 批量文件、目录树和系统拖入，图库缩略图与列表、单选及批选、名称筛选、原片预览、Reveal in Media、显示磁盘位置、项目内移除和系统回收站。手动导入选择并滚动到新素材，AI 导入保持用户当前选择。 |
| 源文件变化 | [`MediaFolders`](../Editroom/Model/MediaFolders.swift)、[`PromisedMedia`](../Editroom/Model/PromisedMedia.swift)、[`MediaStore`](../Editroom/Engine/MediaStore.swift#L166) | 整个工程及素材目录搬迁、缺失媒体提示和手动批量重定位。检测文件和目录更名、覆盖、旋转元数据变化、同名不同格式的唯一替换。片段随源时长缩短并可撤销。目录同步保留被项目隐藏的项。区分磁盘删除和项目移除。临时传入文件在保存时迁入工程对应位置。 |
| 画面与声音格式 | [`FormatCheck`](../Editroom/App/FormatCheck.swift)、[`MediaStore`](../Editroom/Engine/MediaStore.swift#L344) | 以同一批相机、手机、MXF、MKV、WebM、音频及静图覆盖探测、方向、解码、缩略图、拖动定位和实际导出。检查 VFR、长 GOP、透明图片、非方像素、多个流、损坏或失效源及中文路径。 |

- [x] `folders`、`hiddenMedia` 和导出目标进入 C 工程模型。目录搬迁会补齐目录内缺失素材及排除项的路径。手动刷新识别新增素材并尊重排除项。测试使用根据 Swift 字段构造的旧工程，覆盖中文子目录、空相对路径和同名文件。
- [ ] 扩充工程兼容素材库。使用 Swift 实际生成的工程覆盖 `captionFixes` 的 UUID 键字典、`magicHistory` 及资产历史键，并验证 Swift → C → Swift 往返。当前 C 版保留部分附加 JSON，活动效果需逐项进入 C 的编辑状态和渲染图。
- [x] 明确标注的构造夹具经真实 Swift Foundation 编解码，Qt 公共控制器保存重开后再由 Swift 回读，覆盖 `captionFixes` UUID 键字典、`magicHistory`、Data 与默认值；上项真实 GUI 工程和完整历史字段/效果组合仍不勾选。见 [逐字段矩阵](qt-project-compatibility.md)。
- [x] Qt 媒体库支持嵌套目录、搜索、从剪辑找到素材、刷新、重新读取、素材和根目录重定位，以及从工程移除。历史真实窗口验证中文嵌套路径、离线标识、替换素材后两条联动轨从 8 秒裁到 3 秒；原“撤销重定位恢复路径”语义已由后续 Swift 对齐取代，单文件重定位清空历史，重读缩短素材仅裁尾可撤销且保留新元数据。工程搬移会保留剪辑、素材 ID 和排除路径。[Qt 素材工作流测试](../tests/qt_media_edit.cpp)
- [x] Qt 媒体库可从右键菜单打开原片监看。视频、静帧和纯音频均可打开，带时长的素材可播放、暂停、逐帧和拖动。实际窗口及联动测试验证源片播放时可回到时间线，项目播放头和选中剪辑保持原状态，随后可继续播放项目。工作区切换和当前源文件变化会关闭原片监看。[原片监看测试](../tests/qt_source_preview.cpp) [项目联动测试](../tests/qt_integration.cpp)
- [x] Qt 在启动、重新聚焦及活动工程期间检查文件变化。Windows 在后台轮询，避免观察器阻挡目录改名。实测新增、稳定替换、整目录改名、离线与再出现、相同大小和时间戳的文件替换，以及撤销后同一磁盘变化不会重复应用。超出观察范围的移动可手动重定位。[素材监测测试](../tests/qt_media_watch.cpp)
- [ ] 实测 Windows Explorer 文件关联和窗口激活。~~macOS Finder/Dock 及素材监测~~ **owner 决定移出范围（2026-12-09）**。
- [x] 跨盘符、UNC、相对路径、可选字段缺失四类离线重定位进入 CTest：验证目标存在时回退、保存/重开、目标缺失时保留离线路径；Unicode 路径在同一测试覆盖。见 [矩阵与限制](qt-project-compatibility.md)。
- [ ] 真实跨卷另存、SMB 凭据/权限、Unicode 工作区全流程仍待验证。GLib 路径处理和文件监控承担通用文件行为，Windows 同盘更名跟踪需验证文件身份。~~macOS 书签有效性~~ **owner 决定移出范围（2026-12-09）**。
- [ ] 移植 `RELINK`、`RELOAD`、`OPENING`、`IMPORT SHOWN`、`PROMISED FILES`、`REPLACED FILE`、`RELOAD ROTATED`、`FOLDERS`、`MEDIA DELETE`、`PASTE ACROSS` 和历史工程样本。

## 编辑、时间线与播放

| 功能 | Swift 基准 | C 验收条件 |
| --- | --- | --- |
| 序列和轨道 | [`Project`](../Editroom/Model/Project.swift#L706)、[`TimelinePanel`](../Editroom/UI/TimelinePanel.swift#L445)、[`InspectorView`](../Editroom/UI/InspectorView.swift) | 可编辑分辨率和帧率，首次导入及手动匹配，动态增删轨，画面顺序及音轨顺序一致。轨道隐藏、静音、独奏、锁定、增益和压低关联均进入工程。增删和状态修改可撤销，预览、播放及导出各自读到相同状态。 |
| 片段交互 | [`TimelineCanvas`](../Editroom/UI/TimelineCanvas.swift)、[`EditorModel`](../Editroom/Model/EditorModel.swift)、[`Project`](../Editroom/Model/Project.swift#L706) | 点击、框选、多选及链接选择。移动、跨轨和拖到新轨、剪刀及选择工具、覆盖、防重叠、吸附、贴合编辑、两边修剪、分割、删除、波纹剪辑、闭合单空隙和全部空隙、分离音频、复制、剪贴与跨工程粘贴。锁定轨、链接在分段后及多选的行为逐项对照。 |
| 标记和范围 | [`Project`](../Editroom/Model/Project.swift#L525)、[`playRange`](../Editroom/Model/Project.swift#L614)、[`EditorModel`](../Editroom/Model/EditorModel.swift#L1237) | 标记在播放头创建、按帧拖动、命名、六种颜色、跳转和单个或全部删除。入出点可单独设置、可清除，交叉时清除另一端，至少一帧才形成有效范围。参与吸附、区间播放、循环及导出。范围切分重基准时保留源进点和区内标记，并验证首帧为空、空轨及锁定轨。组织 `@marker:` / `@in-out` 进入同一工程数据。 |
| 浏览与播放 | [`PlaybackEngine`](../Editroom/Engine/PlaybackEngine.swift)、[`ScrubCache`](../Editroom/Engine/ScrubCache.swift)、[`Timecode`](../Editroom/Model/Project.swift#L1224) | 播放、逐帧、上一和下一编辑点、拖动、鼠标掠过、音频掠过、循环、全屏和适配、源预览回到时间线。支持时间显示格式，滚动、滚动条手柄缩放、播放头保持位置、轨高调整、胶片及波形。检查停止后的表头和画面，快速 seek → play 起始声音、暂停空闲后续播、连续循环和关闭窗口释放设备。 |
| 时间映射 | [`SpeedRamp`](../Editroom/Model/SpeedRamp.swift)、[`Reverser`](../Editroom/Engine/Reverser.swift)、[`CompositionBuilder`](../Editroom/Engine/CompositionBuilder.swift) | 恒速、变速曲线、速度变化时推移随后片段、冻结帧插入与时长、反向画面和音频、旧 `reversedFrom`。验证速度与源时间逆映射、拆分后同一时刻的源帧、坡度与时间线长度、音画同步、转场借用的素材余量。 |

- [ ] 跟踪当前轨道与标记批次。模型、GTK 命令、项目文件、实际混音和预览分别检查。入出点需同时检查整段导出和仅范围导出，以及循环实际停止与回跳位置。
- [x] 恒速、冻结帧和当前版的反向播放进入 C 工程和预览导出。C 媒体层的恒速音频经 FFmpeg `atempo` 保持音高。Windows 独立 LGPL 构建实测 2× 的 440 Hz 振幅为 0.1413，原速为 0.1414。含 44.1 kHz AAC 的 VFR 素材通过 1.5×、2.5× 正播和 0.75× 反播验证，范围导出的 PCM 与整段导出中对应样本逐字节一致。块交接处的局部音量仍有差异，旧版 `reversedFrom` 兼容继续对照。
- [x] Qt 可编辑变速曲线，C 工程、预览、导出和 FCPXML 共用时间映射，实测工程重开、切分和反向定位。曲线音频沿同一源时钟做波形相似重叠合成。固定 LGPL 构建用 VFR 44.1 kHz AAC 验证了正放、倒放、约 0.67× 与 2.04× 的频率和前后声段顺序。30 fps 和 30000/1001 fps 的范围 PCM 与整段对应的样本逐字节一致。独立处理块接缝仍有短时电平下降。[变速音频测试](../tests/clip_time.c)
- [ ] 移植 `TRACKS`、`OVERWRITE LINKS`、`RANGE`、`VIEW LIMITS`、`TIMECODE`、`STICKY EDGE`、`STICKY`、`RIPPLE TRIM`、`GAPS+PASTE`、`SPEED GROUP`、`SPEED MIXED`、`SPEED MANY STICKY`、`RAMP`、`FREEZE` 和 `REVERSE`。
- [x] 阶段 4 已建立 Windows 长 GOP/同步 CTest，使用 H.264 GOP 60、HEVC GOP 120/250 及 B 帧，独立 RGB oracle 比较快速拖动和松手精确帧；4K60 H.264/H.265 原片/代理均零错误帧，双视频双音轨切分/修剪后每轨内容同步最大偏差 0.094/0.063 ms（≤ 半帧），实际混音与隔离轨相加最大样本误差 1。详见 [阶段 4 报告](qt-stage4-long-gop.md)。
- [x] 已取得 Windows UCRT64 开发版的长 GOP 定位基线。带 AAC 的 4K30 H.264 素材共 192 帧，只有开头的关键帧，含 127 个 B 帧。C 预览链路 48 次随机定位均解出 960×540 帧，耗时中位数 347 毫秒、P95 734 毫秒。拖动交互、掉帧和同步需继续优化和测量。
- [x] Qt 播放头拖动使用按源时间生成的帧内 MPEG-4 代理。实测 4K 长 GOP H.264 在连续拖动中更新画面，松手与原片精确定位的像素一致。后台任务可取消，缓存可跨打开复用，素材替换会使代理失效。生产缓存上限为 6 GB。10 位 HDR、旋转、非方形像素以及无法忠实映射时钟的素材回退到原片。[C 代理测试](../tests/scrub_proxy.c) [Qt 拖动测试](../tests/qt_scrubbing.cpp)
- [x] SDR VFR 代理保留源素材的逐帧 PTS、时间基和终点。实测含 B 帧与 AAC 的不等间隔 VFR，以及标称帧率含细微抖动的 H.264，在原生和 24 fps 时间线上定位与原片选帧一致。固定 LGPL 发行依赖下，实际 4K VFR H.264/AAC 在 Qt 控制器上的 48 次定位 P95 为原片 417 毫秒、代理 95 毫秒。同次验证了松手精确定位、原片播放和缓存失效。
- [x] Windows 固定依赖发行版对同一份 4K30 H.264 长 GOP 素材分别执行 48 次原片和代理定位。Qt 控制器从提交到返回画面的 P95 为 358 毫秒和 94 毫秒。实际窗口通过拖动、松手和播放三种路径的参考像素比对。
- [x] 播放消费者使用独立的 MLT 画幅配置。改变显示分辨率时保留合成坐标，画面与时间戳一起交付。实测恢复了变速叠层与两处提示，停止后精确定位保持一致。正向恒速（包括固定倍速）可使用已就绪的高分辨率视频代理，保留原片音频和导出。在 View 菜单通过 Playback Proxies 切换。[C 播放回归测试](../tests/scrub_proxy.c)
- [x] Qt 由 MLT 的有效画面事件唤醒，并按结束截止时间完成播放。通知播放最多保留四帧，以便接收短时间内连续到达的画面。回归刻意等待两个有效通知再开始取帧，验证像素与时间戳按顺序对应、提前停止后回调不再到达，以及快速定位后丢弃旧播放通知。[播放通知测试](../tests/scrub_proxy.c)
- [x] View 菜单的 Render Playback Preview 在后台预合成整个工程或当前循环范围的 SDR 视频。播放时使用临时副本和原片音频。实测两个相邻区间按同一源时钟衔接，原工程与临时副本导出的音频 PCM 逐字节一致。真实窗口验证了播放、暂停恢复精确帧、编辑失效，以及重新进入素材监看。[预合成与 Qt 回归](../tests/qt_scrubbing.cpp)
- [x] 符合几何和效果条件的 SDR 素材代理直接按预览尺寸合成。以两路 4K60、双音轨和静态变换的同一 4 秒工程对照，单独计时从 14.855 秒降到 4.495 秒，240 帧预览文件逐字节一致。重叠区间的 18 张解码帧与完整预览完全一致。调色、标题、字幕和无法保持画幅的情况使用原序列尺寸。[预合成实现](../csrc/timeline_preview.c)
- [x] 播放预览可以复用重叠范围内已验证的临时视频，只合成缺失的前后段。标记和入出点改动可以复用原文件，同时按当前工程重新创建播放图。音频设置、素材、效果或外部 LUT 变化会重新验证并按需重建。实测跨新旧片段接缝播放，循环范围外仍使用原预览路径。[Qt 预览验证](../tests/qt_scrubbing.cpp)
- [x] 同一双视频双音轨 4K60 工程在 960×540 的预合成播放中，MLT 和 Qt 控制器均记录到连续的第 45 至 239 帧。Qt 记录约 59.67 帧/秒，窗口内交付从 190 帧提高到 195 帧。两处画面提示匹配时间戳，快速定位后没有旧帧。240 帧 4K60 H.264 导出与之前的文件逐字节一致，音画提示偏差约 0 和 19 毫秒。[4K60 诊断](../tests/qt_4k60.cpp)
- [ ] 4K60 实时性能仍未达标：最终 52/52 全量运行中，本机 offscreen/software 回调 H.264 原片/代理约 11.84/33.13 fps、HEVC 约 10.63/31.01 fps；原片 seek P95 957.8/978.5 ms、代理 scrub P95 229.6/108.1 ms，双轨原片 6.67/6.08 fps（未编辑/编辑后）。内容正确性已通过，优化挂起；物理呈现及 seek → play 运行时音频时钟偏差 ≤ 半帧仍未验收，不把内容映射等同实际输出同步。[阶段 4 报告](qt-stage4-long-gop.md)
- [ ] 复核监看窗口的实际显示节奏。4K60 预合成样本中 MLT 事件的帧间隔 P95 为 33.65 毫秒，Qt 控制器为 35.08 毫秒，原生回调已存在成批交付。仍需测量窗口渲染提交、屏幕实际呈现及使用物理音频设备时的同步。
- [x] （历史）同一工程离线导出 3840×2160、60 fps、240 帧 H.264 和 48 kHz 双声道 AAC；本阶段导出仍留阶段 5，未重复计算为本阶段导出验收。[4K60 诊断](../tests/qt_4k60.cpp)

## 画面、字幕、音频和导出

| 功能 | Swift 基准 | C 验收条件 |
| --- | --- | --- |
| 图层、标题和构图 | [`CompositionBuilder`](../Editroom/Engine/CompositionBuilder.swift)、[`TimelineCompositor`](../Editroom/Engine/TimelineCompositor.swift)、[`ZoomMove`](../Editroom/Model/ZoomMove.swift) | 颜色块和带字体、字重、颜色、位置、描边、阴影的文字。设置变换、位置和缩放动画，支持画中画、遮罩及羽化、绿幕或蓝幕、投影。修剪或切分后动画仍对应原素材时间。导出和预览取相同布局和效果参数。 |
| 色彩及 HDR | [`ColorGrade`](../Editroom/Model/ColorGrade.swift)、[`SourceColor`](../Editroom/Engine/SourceColor.swift)、[`ClipEffects`](../Editroom/Engine/ClipEffects.swift) | 内置 Look 与 `.cube` LUT、曝光、对比度、饱和度、色温、色调、色轮、分色调节、黑白与中间调色阶。属性复制、调色复制、批量应用、重置及移除效果。SDR Rec.709、HLG Rec.2020、PQ／Log 输入、混合 SDR/HDR、10-bit HEVC 和正确像素格式及色彩标签。 |
| 转场及淡变 | [`Project`](../Editroom/Model/Project.swift)、[`CompositionBuilder`](../Editroom/Engine/CompositionBuilder.swift) | 叠化、经黑色过渡和擦除，画面及声音淡入淡出曲线，音画余量借帧、等功率音频交叉渐变和边界行为。短素材、锁定轨、变速前片段、视频未链接音频、批量添加和统一撤销。 |
| 混音与分析 | [`AudioStream`](../Editroom/Engine/AudioStream.swift)、[`AudioScrubber`](../Editroom/Engine/AudioScrubber.swift)、[`AudioEnhancer`](../Editroom/Engine/AudioEnhancer.swift)、[`Loudness`](../Editroom/Engine/Loudness.swift)、[`Limiter`](../Editroom/Engine/Limiter.swift) | 轨和片段增益、实时表头和波形、音频拖动扫听、按对话压低其他轨、音量均衡、指定 LUFS 和真峰值限制、自动节拍。Voice Isolation 强度、频域语音和其余部分的对齐、混音音量一致性。实时播放及离线导出共用音频时间映射。 |
| 转写、字幕和搜索 | [`Transcripts`](../Editroom/Engine/Transcripts.swift)、[`SceneTags`](../Editroom/Engine/SceneTags.swift)、[`Captions`](../Editroom/Model/Captions.swift)、[`CaptionRenderer`](../Editroom/Engine/CaptionRenderer.swift) | 生成带开始与结束时间的词级转写，语言自动及手选、未支持语言提示、异步任务和缓存失效。支持查找短语和场景、命中时间与片段、普通词的别名。字幕从音频片段链路生成，支持上下文式选中、纠正、拼合、删词和撤销，设置字号、位置、逐词高亮、描边和颜色。字幕随修剪、变速和移位，预览、MP4 和转写查询看到同一结果。 |
| 导出界面及队列 | [`Exporter`](../Editroom/Engine/Exporter.swift)、[`ExportSheet`](../Editroom/UI/ExportSheet.swift)、[`ExportProgress`](../Editroom/UI/ExportProgress.swift) | MP4（H.264/HEVC、可关闭音频）和 WAV，分辨率、高质量或 Web、原比例与 9:16、1:1、4:5、取景偏移及放大；支持入出点、预览、记住路径和名称、覆盖提示、批量排队、取消、进度及时间估计、错误和打开结果。HDR 固定 HLG HEVC 输出。 |
| FCPXML | [`FCPXMLExporter`](../Editroom/Engine/FCPXMLExporter.swift)、[`ExportSheet`](../Editroom/UI/ExportSheet.swift#L285) | FCPXML 1.10 以帧有理数表示时刻，输出媒体引用、宽高、主线及连接轨、gap 和标题。各效果的传递范围以 Swift 导出的文件及提示为准。验证 XML 结构、特殊字符、Windows 文件 URL、帧率、时间偏移和音视频引用，并实际导入目标剪辑器检查会话。 |

- [ ] 把片段的时间映射、图层顺序、混音和色彩处理作为可独立验证的渲染输入。MLT 用已证明语义一致的滤镜或合成服务。需精确复制的算法设独立的 C 实现，由播放、定位、导出和取帧共同调用。10-bit/float HDR 路径需要在转进 GTK 显示或编码输出前保持高精度。
- [ ] 用 Swift 自测的公开构造数据和可重新生成的素材复现 `CUBE FILES`、`FILM PRINT`、`LEVELS MIDTONES`、`GRADE LEVELS`、`GRADE PASTE`、`PROPERTIES`、`TITLE STYLE`、`EFFECTS`、`EFFECTS PIP`、`PLACEMENT`、`ZOOM`、`HDR`、`UPSCALE` 和 `SHAPES`。比较实际像素、透明度和色彩标签。
- [x] Qt 序列设置可保存 HLG 工程。C 媒体链路支持有限范围 BT.2020 HLG 4:2:0、同画幅、正常速度、不带旋转或效果的素材硬切与多轨覆盖。预览映射到 SDR。固定 LGPL 发行构建从 Qt 界面实际导出了 4K HLG Main10。NVENC 和 AMF 均通过 258×146、30000/1001 fps 的精度和色彩标签检查，以及 AAC 混音、切点、取消测试。按所选分辨率和帧率探测编码器。模拟无设备和实测不受支持的小尺寸均返回错误并保留原目标。WAV 仍可导出。[HDR 导出回归测试](../tests/export_formats.c)
- [x] Windows 同一时间线接受 Rec.709 SDR、HLG/PQ Rec.2020、带明确标记的 Apple Log 和 Log 2。共享媒体图完成原片定位、播放与导出。HLG 项目保留直通 HLG 的 10 位精度，将 SDR 参考白映射到 75% HLG，并将 PQ 转换到 HLG。SDR 工程对 HDR 输入作高光压缩，回读检查 BT.709 标签。长 GOP 切点、2× 恒速、SDR 色阶和字幕、Main10 码值以及不支持的配置保留目标文件由 [时间线色彩测试](../tests/source_frames.c) 覆盖。
- [x] Windows HLG 工程从 16 位 HLG RGBA 图层合成标题、字幕、纯色、调色和色阶。遮罩、色键、淡变与叠化由工程时间和透明度驱动，在 Rec.2020 线性光中混合，编码前打包为 10 位 HLG。全幅无效果 HLG 保留直通。NVENC Main10 长 GOP 夹具核对正向曲线、反向和反向曲线的帧序，并回读 AAC。
- [ ] 完成原生 HDR 预览、HDR 片段变换与投影、冻结、取景、其他画幅与色域、相机实拍以及 4K HDR 实时性能。当前 HDR 视频需要与序列同尺寸、方形像素且无旋转，观看器使用 SDR 映射。
- [ ] 复现 `TRANSITIONS`、`TRANSITIONS MANY`、`TRANSITION ROOM`、`TRANSITION SHORT HANDLES`、`AUDIO CROSSFADE`、`AUDIO SCRUB`、`METERS`、`LOUDNESS`、`VOICE ISOLATION`、`--enhance-check`。测量解码后样本的频率、峰值、响度、延迟和长文件漂移。
- [x] 淡变已进入 C 版模型、`.room` 读写、MLT 渲染和时间线拖动：四种曲线与 Swift 逐帧增益一致（`tests/fades.c` 按导出采样验证），切分丢切口侧淡变、修剪收紧、联动组同改；时间线楔形和圆点拖动走现有动作与撤销。Swift 上游没有独立 FADES 自测，淡变随渲染冒烟与 `AUDIO CROSSFADE` 覆盖；检查器滑条与曲线选择仍待迁移。
- [x] 纯色和多行标题支持选轨、切分、跨工程粘贴、保存重开及检查器设置。Pango/Cairo 与 MLT 预览和导出共用文字、字体、字重、大小、位置、颜色、透明度、描边和阴影。测试验证不同预览尺寸及实际 H.264 回读。字体缺失时使用 Sans，字体度量与阴影近似可能产生像素差异。
- [x] FCPXML 结构测试验证恒速、冻结帧和反向的时间映射，链接音频和标记偏移，以及多行标题和纯色发生器的资源、轨道和样式字段。Final Cut Pro 或 DaVinci Resolve 实际导入仍待验证。
- [x] C 渲染链路新增叠化、淡黑及左向右擦除，覆盖素材余量、自动腾出余量、联动音频交叉淡变和多轨排序。测试以实际画面和解码音频为准。FCPXML 主故事线采用与 Swift 相同的 Cross Dissolve 映射，目标剪辑器导入仍待实测。
- [x] 独立 LGPL 媒体库的 4:5 HEVC 导出覆盖 80×100 和 82×102。Kvazaar 编码时对齐，使用 HEVC 显示窗口保留可见画幅。回读验证像素切点、AAC 混音与取消后的原文件。
- [ ] 复现 `SPEECH LANGUAGE`、`CAPTION UNDO`、`CAPTIONS`、`SEARCH WORDS`。先用确定的词级时间戳验证布局和编辑规则，再用真实语音和含场景素材验证识别后端、缓存及端到端搜索。

## Magic 和 MCP

- [Windows Qt MCP 逐工具验收](qt-mcp-contract.md)记录 44 项公开工具、两种传输、已复验场景及剩余差异。
- [Windows 外部代理连接](qt-agent-connect.md)记录 Claude Desktop、Claude Code 与 Codex 的配置位置、传输、移动和断开行为。
- [Windows Magic 草稿](qt-magic.md)记录临时 Claude Code/Codex 会话、Local Quick Edit 与显式标题、工程请求历史和 `@` 引用、草稿音视频预演、草稿内撤销重做及一次提交。Swift 多游标表演、离线配方和真实账号素材任务仍待验收。

- [ ] **工具契约**。以 [`MCPTools`](../Editroom/MCP/MCPTools.swift#L57) 和 [`moreTools`](../Editroom/MCP/MCPTools.swift#L907) 为清单，把工具名、参数类型、默认值、错误和结构化响应作为测试夹具。覆盖项目和媒体读取、导入、下载、转写和搜索、接触表及取帧、手工剪辑和效果、轨道与序列、标记范围、字幕、播放和历史、自动剪辑、保存和导出状态。测试窗口操作和工具调用操作的是同一份项目状态。
- [ ] **IPC 与连接**。用 [`MCPServer`](../Editroom/MCP/MCPServer.swift) 和 [`MCPBridge`](../Editroom/MCP/MCPBridge.swift) 对照 localhost HTTP `127.0.0.1:47920/mcp`、标准输入输出 `--mcp`、握手、会话、客户端身份、连接开关、端口占用、多实例和单独 Magic 会话。通过 C17 本地服务器和桥接进程实现。保留 [`AgentConnect`](../Editroom/MCP/AgentConnect.swift) 的 Claude Desktop、Claude Code 和 ChatGPT/Codex 连接、断开和已连接状态，Windows 适配器核对实际客户端的路径及配置格式。检查现有配置合并、可撤销断开和程序目录搬迁后的桥接。
- [ ] **提供方**。[`MagicAgent`](../Editroom/Magic/MagicAgent.swift) 以外部已登录 CLI 的流式输出驱动 MCP，保留这种无需另填 API key 的使用路径。用 C 子进程适配器做运行能力探测、模型和推理级别选择、流式状态、取消与登录失效反馈。Local 路径需要 Windows 可离线运行的推理适配器接入 [`LocalBrain`](../Editroom/Magic/LocalBrain.swift) 的结构化配方，同时移植确定性规则。命令识别器覆盖部分功能后，需用自然语言长请求和真正离线推理验收 Local。
- [ ] **编辑过程**。以 [`MagicMentions`](../Editroom/Magic/MagicMentions.swift)、[`AutoPlanner`](../Editroom/Magic/AutoPlanner.swift)、[`MCPDraft`](../Editroom/Magic/MCPDraft.swift) 和 [`MagicShow`](../Editroom/Magic/MagicShow.swift) 为基准，移植资产、片段、文件夹（含仅本级）、时间点、选中项、区间、标记的 `@` 提及，音乐节拍与素材段落规划，自动插片、标题、字幕或组合请求，剪辑改进和经由 MCP 的批量编辑。Magic 预演在草稿持有自己的撤销重做，结果按单次撤销提交。支持展示工具的工作过程、多个代理游标、历史及推荐请求，支持取消、过期草稿和失败回滚。
- [ ] **端到端证明**。移植 `MARKER MENTIONS`、`MENTION FOLDER`、`HISTORY`、`AI RESULT SHOW`、`LOCAL TITLE`、`LOCAL ADD`、`LOCAL CAPTIONS`、`LOCAL COMBINED`、`LOCAL ZOOM`、`LOCAL IMPROVE`、`MOMENTS`、`AUTO PLAN`、`MCP TOOLS`、`MCP MORE`、`MAGIC DRAFT`、`AGENT CONNECT` 和 `DOWNLOAD`。自动测试以受控 MCP 请求和 provider 事件夹具为主。另在 Windows 实测已登录的真实 Claude 和 ChatGPT/Codex，以及断网 Local；记录所用客户端和模型版本。

## Windows 应用与发行

- [ ] **工作区和设置**。以 [`SettingsView`](../Editroom/UI/SettingsView.swift)、[`Theme`](../Editroom/UI/Theme.swift)、[`Shortcuts`](../Editroom/App/Shortcuts.swift) 为准，验证应用菜单、关于信息、外观与强调色、时间格式、图库模式、自动保存、转写语言、快捷键搜索、改绑、冲突转移、清空和恢复默认、Magic 和工作过程开关、更新设置。Qt 操作入口和平台快捷键一致地调用已有编辑命令。移植 `SHORTCUTS` 及 `--dump-menu` 对应的命令覆盖检查。
- [ ] **Windows 平台交互**。Qt Quick 替代 AppKit 和 SwiftUI 的界面路径，现有 C、MLT 和 FFmpeg 媒体层承担剪辑、渲染、解码和编码。验证 Unicode、系统文件选择器、原生拖放及文件关联、缩放、多显示器、键盘焦点、音频设备及解码/编码后端。按上游使用场景验证分发版的可访问性和错误反馈。
- [ ] **独立构建**。在无 Swift、Xcode、仓库 `Vendor/ffmpeg/ffmpeg` Mach-O 的 Windows CI 工作环境中完成配置、编译、测试和打包。保留原项目行为样本和验证素材的来源，发行路径及 Windows 安装产物只依赖 Windows 运行库与数据。移植 Swift 的诊断入口或提供同等信息的可运行命令，其中包括 `--format-check`、`--selftest`、`--bench`、`--bench-files`、`--reverse-bench` 和 `--enhance-check`。
- [x] C 版提供 `editroom.exe --format-check <输出目录> <素材>...`。实测探测、实际音视频解码、取帧、反向、混合时间线、导出和回读，并记录输入色彩元数据和采样差异。完整 HDR 调色和性能诊断另行验收。
- [ ] **发布与更新**。以 [`release.sh`](../scripts/release.sh)、[`publish.sh`](../scripts/publish.sh) 和 [`Updates`](../Editroom/App/Updates.swift) 的用户流程为准。GitHub Actions 从源码构建 Windows x64，实测 CTest、产出可解包运行的包和校验值，并使用相同发布产物写入 GitHub Release。干净 Windows 上验证无需工具链、相对路径可迁移、完整编辑和导出、更新通知、自动检查选项、稍后提醒、跳过和安装后恢复工程。按 [仓库协作指南](../AGENTS.md) 的发布目标验证第三方许可、可重复构建和配套文件。远端验证关联到实际运行的提交 SHA 与发行包 SHA-256。
- [x] Windows 更新模块的版本比较和 Release 资产选择通过 JSON 夹具验证，涵盖稳定版、预发布、草稿、目标仓库 URL 和摘要。网络检查、签名验证、下载、安装和重启仍待接入应用。

## 迁移顺序

1. 新增独立 Qt 6 Quick 构建目标，在 Windows UCRT64 编译并打开实际窗口。
2. 通过 C ABI 接入现有 C17 核心，验证 `.room` 和 `.cutplay` 读写、素材路径重定位和剪辑命令。
3. 接入共享 MLT/FFmpeg 媒体链路，验证探测、取帧、播放和实际导出。HEVC 尺寸限制、变速保音高和 HDR 在媒体层分别验证。
4. 将 QML 时间线接到同一份工程状态，实测长 GOP 拖动、双轨切点和音画同步、范围导出、保存重开。
5. 完善 C++ 应用编排、撤销重做、任务和窗口生命周期。按清单补齐效果、字幕、MCP、Magic 等上游功能。用 GitHub Actions 验证 Windows 构建、测试、发版及干净环境运行，在发行前核对 Qt 模块、插件、媒体库许可证和动态库分发。
6. ~~在 macOS 上验证共享 Qt 界面、C++ 应用层和 C 核心，覆盖原有工作流、项目互读和正式分发。~~ **owner 决定移出范围（2026-12-09）**；Swift release 不变，不以 Qt 替代 Mac 应用。
