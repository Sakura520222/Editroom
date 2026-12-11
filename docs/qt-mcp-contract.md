# Windows Qt MCP 工具契约验收

范围为 Swift [`MCPTools.swift`](../Editroom/MCP/MCPTools.swift) 的 44 个公开工具。以 `definitions`、`moreDefinitions` 和 `call`、`callMore` 的处理分支共同为准。例如 Swift 的 `set_grade` 在声明中要求 `clip_ids`，实际处理也接受 `clip_id`。Qt 另公开 `cancel_export`。Windows 构建没有运行 AppKit 或 Swift 剪辑引擎，行为对照来自源码与 Windows 实测。

## 两种传输和编辑边界

- 实际启动 Qt MCP 服务，比对 HTTP 和 `--mcp` stdio 的完整 `tools/list`。先前的 `qt_edit_parity` 检查将工具名与 Swift 44 项逐项比较。本轮 `qt_mcp_edits` 又在两种传输中逐工具发送错误形状、缺列的必填参数、错误字段类型和非法数组元素，检查返回同一工具错误、工程状态和撤销栈保持不变。
- C 与 Qt 共用 [`mcp_tools.c`](../csrc/mcp_tools.c) 的参数及编辑入口。同步编辑在工程副本上执行，成功时交给活动 Qt 工程的撤销历史，失败时丢弃副本。批量调色遇到第二个目标所在轨道锁定的回归，检查错误、撤销步数、脏标识和实际保存回读。Qt 的导入、下载和素材笔记保持各自的历史边界。
- Qt 以文本内容返回数组和普通文本。对象结果同时带文本 JSON 与等值的 `structuredContent`。`get_frame`、`look_at_media` 成功时返回图像内容。对象附加字段及 Qt 的明确错误属于客户端需要考虑的差异。
- Swift 与 Qt 的顶层公开字段和基础类型已经逐工具核对。两处声明差异为 `set_grade` 的单选兼容入口和 `set_effects` 额外接受 `false` 删除效果。Qt 部分输入声明包含额外的默认值、边界和 `additionalProperties: false`。外层字段与数组元素类型在分发前校验。嵌套对象字段、枚举和数值规则由对应工具处理。

## 逐工具结果

表中的测试名省略 `editroom_` 和 `_test`。某个工具通过既有典型场景，仍需逐项验证该行列出的边界。

| 工具 | 输入与默认值 | 已验证行为 | 待验或差异 |
| --- | --- | --- | --- |
| `get_project` | 无参数 | `qt_mcp_project`、`qt_mcp_timeline` 读取当前标签、序列、轨道、片段、播放头和标记，`qt_mcp_edits` 验证新增剪辑元数据 | Qt 片段和标记的顺序沿用工程容器，未复制 Swift 的排序。复合字幕摘要和 Swift GUI 实际工程仍需对照 |
| `list_media` | 无参数 | `qt_mcp_project` 核对素材路径和目录，`qt_mcp_edits` 核对笔记及 HTTP/stdio 数组一致性，`qt_scene_search` 核对 `shows`、`speech`、`says` 与未识别字段 | 人物、物体标签覆盖有限，四个及以上素材的共同标签过滤待专项复验。`list_media` 查现有索引，Windows 仍缺 Swift 导入后自动转写 |
| `import_media` | `paths` 字符串数组 | `qt_mcp_project` 核对导入文件/目录、缺失路径报错和另存回读，`qt_edit_parity` 核对真实 H.264/H.265 和独立素材库历史 | 多音流选择、特殊云盘和真实 SMB/UNC 行为待验 |
| `download_media` | `url`、`source_page`、`licence` 字符串必填，`name` 可省略 | `qt_mcp_edits` 核对受控服务、文件、许可旁注、非 HTTPS 及网页回复拒绝 | 真实外部站点、重定向和实际许可素材待验 |
| `analyze_media` | `asset_id` 字符串，`moment_length` 数值默认 2 秒 | `qt_media_analysis`、`qt_mcp_analysis` 核对图像/视频和节拍、缓存、无效输入、HTTP/stdio | Apple 的美学和工具性识别缺口，长时间真实素材分布待验 |
| `get_transcript` | `asset_id` 字符串，`words` 布尔默认 false | `qt_mcp_transcription` 用真实 Whisper 核对句、停顿、词级源时间及离线缓存重开 | Qt 的状态字段和错误形态更细。导入后自动转写及多语言准确率待验 |
| `look_at_media` | `asset_id` 字符串，`frames` 整数默认 6，`times` 数值数组可覆盖，最多 12 帧 | `qt_mcp_images` 验证 JPEG、VFR 时间标签、排序和边界裁剪、HTTP/stdio | 全部容器和 HDR 取样待验 |
| `note_media` | `asset_id`、`notes` 字符串，替换原笔记 | `qt_mcp_edits` 核对本地保存、按素材回读、拒绝空文本和未知 ID | Qt 返回带 `saved` 的对象，Swift 返回一句文本。跨卷迁移笔记待验 |
| `get_frame` | 可选数值 `time`，默认活动播放头 | `qt_mcp_images`、`qt_mcp_timeline` 核对 640 像素约束、切点、字幕和结果类型 | 真实物理显示与 HDR 画质不由取帧测试证明 |
| `add_clip` | `asset_id` 字符串，`start`、`source_start`、`duration` 数值，`track` 字符串。默认 V1 或 A1，轨尾插入，从源 0 取剩余时长，照片默认 5 秒 | `qt_mcp_project`、`qt_edit_parity` 核对成组音画、失效轨道、移动后保存回读 | 多轨重叠、不同源流选择、锁轨组合待验 |
| `add_title` | `text` 字符串，`start` 默认 0，`duration` 默认 3，`track` 可选 | `qt_mcp_edits` 验证默认 V2 起的空闲轨和标题样式回读 | 短片段及多行字体度量待验 |
| `move_clip` | `clip_id`、`start` 必填，`track` 可选 | `qt_edit_parity` 核对联动移动、一次撤销和保存重开 | 对方轨道锁定、覆盖和所有跨轨组合待验 |
| `trim_clip` | `clip_id` 必填，`start`、`end` 为可选数值 | `qt_edit_parity` 核对首尾、源进点、连接时长和错误回滚 | 变速曲线、过渡余量和锁轨组合待验 |
| `set_speed` | `clip_id`、`speed` 必填，速度范围 0.05…100 | `qt_edit_parity`、剪辑时间测试核对时长、一次撤销和源时间 | 与反向、冻结、变速曲线叠加时仍需逐项对照 |
| `set_speed_ramp` | `clip_id` 必填。`speed` 与 `from`/`to` 或 `remove`，`around` 默认 1，`ease` 默认 0.4 | `qt_mcp_edits` 核对入场、延续到源尾、移除、返回曲线和保存回读 | 完整进出曲线、被裁切后的反向和真实播放性能待验 |
| `set_captions` | `clip_ids` 字符串数组，`edit` 为 `{at,text}` 对象数组，`remove` 等布尔字段、样式数值 | `qt_mcp_transcription` 核对真实识别、原子更新、逐词/合并/删词、撤销重做与保存回读 | 自动判断音乐和语音、翻译准确度及重叠时间段待验 |
| `split_clip` | `clip_id`、`at` 必填，时间按帧对齐 | `qt_edit_parity` 核对左右链接、源进点、一次撤销 | 变速、冻结和过渡端点组合待验 |
| `delete_clips` | `clip_ids` 字符串数组，`ripple` 默认 false | `qt_mcp_edits`、`qt_edit_parity` 核对链接删除、波纹、失败不改工程及回读 | Qt 仍返回含 `deleted` 数量的对象，Swift 返回文本。重叠链接组的多选波纹待验 |
| `set_grade` | `clip_ids` 数组或实际支持的 `clip_id`，可选 `look` 和调色参数 | `qt_mcp_edits` 核对数值、内置 look、`.cube` 路径、锁轨批次回滚、返回 `grade` 和落盘 | 退役 look、HDR 合成与更多 `.cube` 数值边界待验 |
| `list_looks` | 无参数 | `qt_mcp_edits` 核对 9 个内置 look 的数组 | Swift 各 look 真实渲染外观仍需单独比较 |
| `set_audio` | `clip_id` 必填，`gain_db`、`fade_in`、`fade_out` 数值 | `qt_mcp_edits` 核对增益钳制、淡变及撤销，音频核心测试核对输出 | 物理声卡同步、不同淡变曲线的组合待验 |
| `set_transition` | `clip_id`、`kind` 必填，`duration` 默认 0.5 秒 | `qt_mcp_edits` 核对相邻叠化、删除过渡、未知类型、返回 `transition_in` 和保存回读 | 无余量、反向/变速和过渡音频全部组合待验 |
| `add_track` | `kind` 为 video 或 audio | `qt_mcp_timeline`、`qt_edit_parity` 核对新增和撤销 | 空轨与最大轨道数的上限差异待验 |
| `set_sequence` | 可选整数 `width`/`height` 成对、`fps` 数值、`hdr` 布尔 | `qt_mcp_timeline` 核对标准帧率、分辨率、HDR 字段，Qt 同次修改共享撤销 | Swift 的独立 setter 可能分步登记。完整 HDR 合成仍未达标 |
| `playback` | `action` 为 play、pause、seek，seek 需 `time` | `qt_mcp_timeline` 核对播放头、当前标签及 MCP/Qt 一致性 | 物理时钟、待播帧和超出范围 seek 待验 |
| `history` | `action` 为 undo 或 redo | `qt_edit_parity`、`qt_mcp_timeline` 核对 UI 与 MCP 共用一次撤销及重做、标签隔离 | 已命名文件重开会清历史。Magic 独立草稿历史仍缺 |
| `auto_edit` | 无参数，Swift 实际使用 plain 配方 | `qt_mcp_auto_edit` 核对规划/改善、分析与剪辑事务、取消、导出和 HTTP/stdio | 外部 provider、自然语言配方、草稿预演待做 |
| `save_project` | 无参数，工程须已有路径 | `qt_mcp_project` 核对未命名拒绝及已有文件写入，多个专项用实际 `.room` 回读 | Swift GUI 用户工程与权限异常组合待验 |
| `export` | 可选 `name`、`format`、`shape`、`height`、`codec`、`quality`、`include_audio`、`loudness`、`range_only`、`reframe_x/y`、`wait`。默认 MP4/H.264、高质量、带音频、原比例、后台 | `qt_mcp_export` 核对异步/等待、WAV 与真实视频、裁剪、输出保护、多个标签页及 HTTP/stdio | 完整 HDR、极窄尺寸和全部硬件组合待验 |
| `export_status` | 无参数 | `qt_mcp_export` 核对共享队列的等待、运行、成功、失败与取消 | Qt 额外带任务 ID 与错误字段，Swift 失败原因可并在 `status` 文本中 |
| `search_media` | `shows`、`said` 字符串，可单用或求交集 | `qt_scene_search`、`qt_mcp_transcription` 核对别名、源时间、缓存更新与组合查询 | 尚不索引通用场景、动作和情绪，语音短语准确率依赖本地模型 |
| `set_marker` | `marker_id` 可选，新建需 `time`，`name`、`color` 可选，默认黄色 | `qt_edit_parity`、`qt_mcp_edits` 核对新建、回读和一次撤销 | Qt 在同一帧复用现有标记，与 Swift 允许并存的行为有别。错误文字也有差异 |
| `delete_markers` | `marker_ids` 字符串数组或 `all` 布尔 | `qt_mcp_edits` 核对单个、全部、无目标拒绝及混合类型拒绝不删标记 | 成功形态保留 Qt 的 `markers_left` 对象。多标记同帧待验 |
| `set_in_out` | `in`、`out` 数值、`clear` 布尔。先清除或按帧对齐后验证次序 | `qt_edit_parity`、`qt_mcp_export`、`qt_mcp_edits` 核对选区、撤销、导出、空参数和同帧逆序错误 | 清除时 Qt 返回 JSON null，Swift 返回普通文本。单边端点超出可用时长的组合待验 |
| `set_effects` | `clip_id` 与效果对象，Qt 也接受 `false` 删除 | `qt_mcp_effects` 核对分色、色阶、蒙版和绿幕、一次撤销、实际像素和回读，对 Voice Isolation 显式拒绝 | Apple Voice Isolation 和完整 HDR 效果链待做 |
| `set_transform` | `clip_id`，缩放/偏移或焦点、zoom/x_move/y_move 的 mode、起值、开始、时长与缓动、`reset` | `qt_mcp_edits` 核对焦点重构、动画、重置以及回复和落盘字段 | 取景与原生 HDR、动画同时改轴的组合待验 |
| `set_title_style` | `clip_id`，文字、字体、大小、粗体、颜色、位置、描边与阴影 | `qt_mcp_edits`、效果测试核对回复基本样式、保存回读及合成 | Qt 沿用 Windows 字体查找。Swift 同名字体与字体缺失时的回退待验 |
| `freeze_frame` | `clip_id`，可选 `at` 默认为中点，`seconds` 默认 2 | `qt_mcp_edits` 核对实际切点、插入持帧、链接及错误 | 变速与全轨跨轨后续内容待验 |
| `reverse_clip` | `clip_id` 必填，再调用恢复正向 | `qt_mcp_edits` 核对链接一起反转、照片拒绝，时间核心测试核对实际反向媒体 | 长 GOP 复杂文件、反向曲线和长时实际同步待验 |
| `detach_audio` | `clip_id` 为视频或链接音频的 ID | `qt_mcp_edits` 核对双向解除、无链接报错与撤销 | 锁轨只保留半组的行为待验 |
| `duplicate_clip` | `clip_id`，可选数值 `start`，默认链接组末尾 | `qt_mcp_edits` 核对默认/显式起点、链接与独立图片 | Swift 复制整个链接组。Qt 按可编辑轨道过滤，锁住对端的组合待验 |
| `set_track` | `track` 字符串，`hidden`、`muted`、`solo`、`locked` 布尔，`gain_db` 数值 | `qt_mcp_timeline` 核对轨道开关、增益、共享历史及多字段更新 | 完整原生输出和不同轨道类型的冲突参数待验 |
| `add_solid` | 可选 hex `color` 默认黑，`start` 默认 0，`duration` 默认 3，`track` 可选 | `qt_mcp_edits` 核对空闲轨、默认和显式颜色、返回与保存字段 | HDR 实色、取景与叠加组合待验 |
| `set_solid_color` | `clip_id` 和 hex `color` 必填 | `qt_mcp_edits` 拒绝非实色和无效 hex，核对颜色回读 | HDR 色彩链和透明度组合待验 |

额外的 `cancel_export` 接受字符串 `id`。`qt_mcp_export` 验证取消待处理/运行任务，保持目标文件及共享状态。Swift 的 44 项清单没有这个工具。

## 本机结果

源码为 `895f051414896f5ccec40fcb49002664f65bfc00`，含共享编辑修复 `97529fc5345d7d77f27a2dbc1ba8b52c7dbedc31`。MSYS2 UCRT64 使用独立 Windows 发行媒体库，联合构建 Qt 和 C/GTK，配置真实 Whisper。完整 **65/65 CTest 通过**，用时 **465.72 秒**，包含两项长 GOP 回归。HTTP 与 stdio 的现场清单相同，两个入口对 45 项工具的 167 个字段执行错误类型回归。详细输出在本机 `build/mcp-contract-audit/local/`。
