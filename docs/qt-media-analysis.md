# Qt 本地媒体分析与 MCP `analyze_media`

## 范围与 Swift 对照

本工具只读素材原文件，不创建片段、不移动播放头、不改变工程、撤销记录或 `.room` / `.cutplay` 格式。
Qt 使用 C++20 后台任务和 C ABI 解码；Swift/GTK 基准实现未改动。

| 项目 | Swift 基准 | Qt 实现 |
| --- | --- | --- |
| 音频输出字段 | `MCPTools.swift` 的 `analyze_media` | `bpm`、`beat_length`、`beat_count`、`first_beat`、最多 80 个 `bar_starts` |
| 音乐分析 | `MediaAnalyzer.beats` | FFmpeg → 22050 Hz 单声道 float → 1024 FFT / 512 hop、Hann 窗、对数幅值频谱通量、局部去趋势、70–180 BPM 自相关、120 BPM 八度先验、低频加权相位、逐拍跟踪、网格拟合/平滑及低频小节相位 |
| 视觉取样 | `MediaAnalyzer.video/photo` | 视频步长 `max(0.25, duration / 60)`，原文件取样最多约 60 帧；按 12 帧分批复用已支持旋转/HDR/Log 的 `er_source_frames_read`；图片尊重方向和颜色空间，最长边 320 |
| 帧指标 | `FrameMeasure.sample` | 160×90 灰度亮度、Laplacian 方差、相邻采样差；48×27 RGB 色彩指标；每两帧真实人脸检测 |
| 评分与片段 | `AutoPlanner.scorer/moments` | 同样的分位归一化、曝光/运动惩罚和人脸权重；0.25 秒窗口、平均分 75% + 最差分 25%，最多 5 个不重叠窗口 |
| 人脸 | Apple Vision | 固定版本 BSD-3-Clause `libfacedetection`；BGR 输入、面积大于画面 0.4%，不使用肤色规则或固定布尔值 |
| 美学、截图/文档识别 | macOS 15 可选 Vision 评分 | Windows 未提供同一 API，不返回伪造分值或截图/文档标记；评分沿用 Swift 缺省美学项 0.12 |

视觉返回 `duration`、`best_moments`、`average_brightness`、`has_faces`；有拍摄/文件创建时间时加 `filmed`。
Windows 与 Apple 的颜色转换、缩放、FFT 浮点和人脸模型不同，不宣称逐位相同或检测结果完全一致。
窗口排序的优化只把连续同分窗口合并成区间，仍在同一个 0.25 秒网格上按时间优先消除重叠；回归与直接 Swift 窗口循环比较。

纯静音、少于等于六秒的声音、无支持流、文件损坏、取消或中途更换文件都会返回错误，不输出固定 BPM 或空成功。
节拍分析限制为两小时源时钟，避免无限解码和无界内存；这是 Qt 的显式限制，不宣称 Swift 没有此边界。
节拍、最佳片段和人脸是启发式分析，不是所有音乐/画面的准确性保证。

## 任务生命周期与缓存

- `ErMcpActions.analysis_start/poll/free` 复用现有 deferred 协议；HTTP 与 stdio 走同一契约，超时 240 秒。
- 每个 MCP 服务最多 8 个排队/进行中的请求、2 个低优先级分析线程；请求捕获独立路径/类型/时长，不借用界面或工程对象到后台。
- 断连、会话删除、服务关闭和超时释放请求时取消其 `GCancellable`；FFmpeg 的 interrupt 回调、解码、FFT 后处理及帧分批之间检查取消，服务销毁等待后台退出。
- 缓存位于 Qt `CacheLocation/Analysis`，不写入工程或素材旁边。SHA-256 键包括规范路径、文件 ID、大小、修改/变更时间的秒/微秒/纳秒、素材类型、时长及算法版本。
- 读取和交付前再次检查源身份，文件变更不沿用旧结果；缓存损坏、校验和不符或数据越界时重新分析。单记录 4 MiB、最多 512 条 / 64 MiB，30 天过期；只清理精确的 64 位十六进制记录名，不删除其他文件。
- `QSaveFile` 原子保存并串行整理记录；无法缓存不阻止真实分析。缓存是可再生本地数据，校验和用于损坏检测，不是对恶意本地写入的安全签名。

## 测试与复现

以下为测试内容说明，执行结果以本节后续实际日志为准，不能把“有测试源码”当作已经通过。

- `editroom_qt_media_analysis_test`：90/120/132/170 BPM 真实 PCM、48 kHz/AAC 与前置静音、静音/短音负向、取消、照片人脸正反例、60 帧运动/清晰度/色彩、窗口与 Swift 循环比较、缓存损坏/同大小同 mtime 覆盖及记录上限。
- `editroom_qt_mcp_analysis_test`：真实 HTTP 和 stdio 分析结果一致、UUID/名称匹配、无效参数/不存在素材/静音负向、并发 ping/工程查询、只读历史和跨标签页快照。
- `editroom_mcp_analysis_test`：仅契约夹具，确定性检查 pending、完成、错误、超时及释放；不拿这项冒充真实媒体分析。

本轮实现后的 UCRT64 本机专项回归为 **3/3，3.48 秒**：`editroom_mcp_analysis_test`、真实媒体 `editroom_qt_media_analysis_test`、HTTP/stdio `editroom_qt_mcp_analysis_test` 全部通过；日志见 `build/qt-analysis-phase8-tests.log`。其中节拍相位先在前八拍确定，再逐拍跟踪，避免略有误差的估计 BPM 在长音频上累积整格漂移。

最终全目标编译通过；上述三项各重复 20 次，共 **60/60** 通过，耗时 **74.63 秒**（`build/qt-analysis-final-repeat-tests.log`）。跨标签页测试用服务端原子缓存写入作为已派发的屏障，不再误用无顺序保证的另一条 HTTP `ping` 或客户端 `isRunning` 状态。相关剪辑兼容与实际 MCP 导出回归 **2/2，12.28 秒**（`build/qt-analysis-final-related-tests.log`）。

在与应用相同的 UCRT64、patched MLT 环境运行：

```bash
cmake --build build/qt-finish -j 8
QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software SDL_AUDIODRIVER=dummy \
  ctest --test-dir build/qt-finish -R 'analysis|edit_parity|mcp_export' --output-on-failure
```

人脸夹具及来源见 `tests/fixtures/analysis/README.md`。音视频在临时目录合成；测试不下载用户媒体、不调用网络模型。
依赖许可证和固定源码校验见 `Vendor/libfacedetection/LICENSE`、`README.editroom.md`；Windows 打包脚本将其许可证放入 `licenses/`，源码放入对应源码归档。

## 尚未完成的后续能力

`analyze_media` 不代表 `auto_edit` 或 `set_effects` 已实现；它们必须分别对照 Swift 的规划/局部改进和实际预览/导出接线验收。
物理音画同步、干净 Windows 安装、系统对话框和真实 4K60 性能不由本组只读分析测试替代。
