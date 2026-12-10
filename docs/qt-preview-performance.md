# Windows 独立发行库预览性能修复（2026-12-10）

## 范围与结论

本轮延续 `432a8a3` 的 Windows 11 x64 独立发行构建；只做本地修改和提交，不推送、不改 Actions、不建 tag/Release。使用同一套 FFmpeg 9.1、MLT 7.42.0、Qt 6.12.1 和阶段 4 H.264/HEVC 长 GOP 含音频夹具，预览输出仍为 960×540，不降低精确帧、双轨内容或同步要求。

优化包含两处：MLT 保留原生格式缩小后再转 RGB，以及纯黑背景直接按请求尺寸生成。单轨播放显著改善；20 次松手延迟有下降的运行，也有 H.264 P95 回升的串行试验，**不能认定稳定降低**。双轨原片、原生窗口呈现和快速连续拖动后的松手延迟仍未达到完整 4K60 实时门禁。不把内容正确或 offscreen 回调接近 60 fps 写成物理设备验收通过。

## 分段证据与最小修复

计时使用 `g_get_monotonic_time()`；此构建 MLT 内置 timing 日志为零，未把零当作耗时。嵌套 filter 计时包含其内侧解码/滤镜，不能相加。初期并行诊断只用于定位，不用于量化：最终串行复测基线与补丁版 decoder warm P50 为 9.98 / 5.38 ms，loader RGBA 960×540 为 73.01 / 12.31 ms，完整时间线 sequential seek P50 为 116.35 / 26.93 ms。旧 `avdeinterlace` 计时包含内层色彩变换与解码，不能独立归因为滤镜本身；分段值及首帧分别保存在 profile 日志中。profile 是真实媒体、真实 release plugin 的分段诊断，不等于完整编辑器测量。

1. `patches/mlt-7.42.0-native-preview-scaling.patch`：
   - `avdeinterlace` 先以 `mlt_image_none` 解码，再读取惰性解码更新后的 progressive；逐行画面不再无条件做全尺寸 YUV422 往返。
   - 真正隔行且请求 progressive 时仍转换 YUV422 并去隔行；没有全局关闭去隔行，也不相信解码前的静态 progressive 标记。
   - 仅 swscale rescale 路径缩小时先请求原生格式，缩小后由外层 `mlt_frame_get_image` 转换到调用方要求的 RGBA；GDK fallback 不支持 planar，保留原先请求格式。补齐 swscale 已支持的 YUV422P16 在外层缩放格式门禁中的遗漏。不改变序列坐标或 affine 几何。
2. `csrc/media.c`：纯黑背景从 `loader-nogl` 改为 `abnormal`，保留图像转换器但不挂尺寸标准化链。颜色 producer 本身能按请求尺寸生成，避免每帧把 3840×2160 黑图缩到 960×540。HDR 原先就使用此路径。

未采用调 decoder threads / MLT slices 的实验，因为没有稳定收益；未采用诊断探针中的强制 8-bit planar 或删除去隔行。未改播放 real-time、buffer、prefill 或帧队列，不通过慢放掩盖掉帧。

固定 MLT 原始源码及 SDL2 所有权补丁保持不变；新增补丁由 `scripts/windows/build-mlt.sh` 幂等应用并保存哈希，打包脚本同时携带两个补丁及修改说明。许可证说明见 [Windows 分发材料](windows-licenses.md)。旧 `9645c40` ZIP **不含本轮修复**，本轮未将它替换或重新标记。

## 指标口径

- 单轨使用独立 FFmpeg 顺序 RGB oracle，定位/播放逐帧比较条码和缩放图 MAE；双轨逐层条码验证未编辑与切分/修剪后的原片、代理四种阶段。
- `releaseExact`：20 次已经等到代理帧后再松手，统计原片精确帧 P50/P95/max；与 61 请求连续 burst 后立即松手的单次 `burst.releaseExactMs` 分列，不能互称。
- `deliveredFps` / `presentationGaps` 是 Qt 预览回调；`skippedTimelineFrames` 是相邻回调之间跳过的时间线位置，未计首帧前/尾帧后的缺口；`timelineRate` 是时间线秒/墙钟秒，接近 1 才是正常推进。稀疏的 Qt 回调 fps 和 skipped 数并非可以直接互相换算的精确完整帧账本。
- 内容同步检查每条音视频轨 0.5/1.5/2.5/3.5 秒脉冲，原始及编辑后均 ≤ 半帧；双轨隔离 PCM 相加与实际混音比较。此证据不含实际声卡时钟。
- 原生 `QQuickView` 使用同一 PreviewProvider、同步 Image 上传，`beforeSynchronizing` 锁存帧序列后在 `frameSwapped` 计数；记录独立图片呈现节奏及结束时窗口回读 MAE。它不是完整编辑器、逐帧屏幕条码采集、物理 scanout 或声画回环。

## 本地证据目录

所有 JSON/日志保存在 `build/qt-perf-round1/`，不提交生成媒体。历史基线、扩展基线、中间诊断和最终运行分别保存，不覆盖成同一个结论。最早的 `native-baseline-uhd.json` 因 QML 尚未 ready 而没有有效呈现帧，其呈现数值作废；`baseline-native-corrected.log` 随后因缺少 Windows 平台插件而失败，其同名 JSON 也不能作为成功证据。新版对 QML readiness、窗口 exposed、distinct frames 和窗口回读均做硬断言。

初期 `final-core-filter.log` 和一次原生测量并行运行，另一轮基线原生采样与 MLT 构建重叠，都只保留为诊断，不用于独占前后改善倍数。最终串行复验使用明确的 Qt 插件目录：旧便携包未携带 offscreen 插件，不能在其目录要求 `qoffscreen.dll` 或把插件加载失败算作性能结果。

### 完整发行回归（最终补丁）

最终联合 Release 构建通过，随后执行 **64/64 CTest，484.31 秒**。该轮从 shell 启动时清除了 `ER_LONG_GOP_REUSE_FIXTURES` 和 `ER_LONG_GOP_NATIVE`，SD/UHD 素材重新生成；两项 Stage 4 分别为 48.56 / 214.00 秒。新增 normalizer 20 组为 0.16 秒；完整回归也包含原生窗口 smoke、音频 scrub、源预览、媒体替换、剪切/变速、效果/淡入淡出/字幕、MCP、格式检查和实际音视频导出。日志为 `final-ctest-driver.log`，SD/UHD 快照为 `full-ctest-{sd,uhd}.json`。另有后置独占串行验证脚本确认变量清除、重生成前后对照和 200 周期压力测试；CTest 的输出日志路径相对于构建目录，因此详细日志另落在 `build/qt-final-release/build/qt-perf-round1/final-ctest.log`。

| 本轮完整 CTest 的 UHD 路径 | Qt 回调 fps | 时间线/墙钟比 |
| --- | ---: | ---: |
| H.264 原片 / 代理 | 59.88 / 59.90 | 见 JSON |
| HEVC 原片 / 代理 | 45.31 / 58.12 | 见 JSON |
| 双轨未编辑原片 / 代理 | 10.29 / 34.13 | 0.711 / 0.963 |
| 双轨编辑后原片 / 代理 | 10.58 / 37.38 | 0.263 / 0.977 |

H.264/HEVC 的 20 次松手精确 P95 为 169.66 / 215.25 ms，burst 松手为 577.98 / 1316.29 ms。完整回归中 SD 的原片/代理/双轨均约 29.8 fps。所有画面身份、半帧内容同步和 PCM 混合断言通过，不能抹去 UHD 原片双轨在该轮的严重慢放和停顿，也不能只选专测的最好数字替代全量结果。

### 独占串行前后复测

在完整回归完成后，依次运行旧便携运行库 + baseline `media.c`、新 MLT 模块 + 当前 `media.c`；offscreen、原生窗口与分段 profile 各自串行，200 周期启停最后执行。夹具复用同一组通过 oracle/ffprobe 的 UHD 媒体。offscreen 配置为 SDL dummy + Qt software；原生配置清除 dummy/backend 覆盖，检查 exposed、distinct frame 和窗口图像回读 MAE。对照数字仍会受系统温度、进程顺序影响；完整套件的结果也一并保留。

| UHD 测量 | baseline | 本地补丁 | UHD 双轨测量 | baseline | 本地补丁 |
| --- | ---: | ---: | --- | ---: | ---: |
| H.264 offscreen 原片 fps | 8.17 | 25.74 | 未编辑原片 fps | 3.80 | 9.58 |
| H.264 offscreen 代理 fps | 16.59 | 56.86 | 未编辑代理 fps | 8.43 | 32.17 |
| H.264 原生窗口 distinct fps（原片/代理） | 5.73 / 12.24 | 28.28 / 30.35 | 未编辑原片/代理 | 5.83 / 16.98 | 26.25 / 29.99 |
| HEVC offscreen 原片/代理 fps | 8.41 / 15.47 | 28.94 / 56.88 | 编辑原片 fps | 3.66 | 14.33 |
| HEVC 原生窗口 distinct fps（原片/代理） | 11.23 / 21.29 | 29.66 / 30.23 | 编辑代理 fps | 7.09 | 53.84 |

串行 offscreen 的 20 次松手精确 P95：H.264 **261→288 ms**（本次对照未改善），HEVC **246→166 ms**；burst 松手：H.264 **725→812 ms**、HEVC **705→675 ms**。这表明不得用此前较低的一次 H.264 P95 宣称稳定改善。H.264 / HEVC 原片随机 seek P95 分别为 931→1417 ms、811→1040 ms；代理 scrub P95 为 200→231 ms、94→52 ms。原片定位仍慢且本轮有波动/恶化。

双轨未编辑/编辑后原片在串行 offscreen 中分别从 3.80/3.66 提升至 9.58/14.33 fps，但编辑后时间线速率仅 0.753；原生窗口编辑后原片从 5.27 提升到 19.91 distinct fps，timeline rate 0.563→0.807，仍不是实时播放。代理更快，编辑代理时间线约 0.987，但不能代替原片路径验收。全量 CTest UHD 双轨原片为 10.29 fps（未编辑）/10.58 fps（编辑后），编辑后时间线速率 0.263；不以某个专测较好运行覆盖这一证据。因此单轨/代理改善显著，但双轨原片、窗口呈现和稳定松手延迟仍不足，4K60 **未通过**。

串行对照中 H.264 / HEVC 编辑内容同步最大偏差为 **0.09375 / 0.0625 ms**（60fps 帧长的约 5.6% / 3.75%），双轨 PCM 混合最大样本误差为 **1**。这是内容时间线测量。窗口 `frameSwapped` 单轨约 28–30 fps、双轨原片约 20–26 fps，窗口回读 MAE 1.76–3.39；它不证明物理显示器 scanout 或声卡同步。DPI 150% 下读回宽 1560 px，窗口尺寸 1040×660，graphics API enum 4（Direct3D 11 RHI）；不是完整编辑器的 UI 场景。

## 可复现探针与回归

`tests/media_profile.c` 为仅显式构建的诊断目标，不进入默认 CTest 或发行运行包。其输出区分 decoder、loader 内侧各 filter、完整时间线 seek/play，首帧与后续样本分列；它不替代画面正确性测试。

```bash
# 在 MSYS2 UCRT64，沿用已经配置的独立发行构建。
export PATH="$PWD/build/windows-pipeline-hdr-deps/prefix/bin:/ucrt64/bin:/usr/bin:$PATH"
export PKG_CONFIG_PATH="$PWD/build/windows-pipeline-hdr-deps/prefix/lib/pkgconfig"
export MLT_REPOSITORY="$PWD/build/windows-pipeline-hdr-deps/prefix/lib/mlt"
export MLT_DATA="$PWD/build/windows-pipeline-hdr-deps/prefix/share/mlt"
export TMPDIR=/c/Users/Firefly/AppData/Local/Temp/opencode
export TEMP=C:/Users/Firefly/AppData/Local/Temp/opencode
export TMP="$TEMP"
cmake --build build/qt-final-release --target editroom_media_profile -j 8
SDL_AUDIODRIVER=dummy build/qt-final-release/editroom_media_profile.exe build/qt-final-release/stage4-uhd/h264.room
ctest --test-dir build/qt-final-release --output-on-failure
```

原生采样复用已生成且仍经过 ffprobe/oracle 校验的夹具；清除 SDL dummy 不等于测到了实际音频延迟：

```bash
unset QT_QUICK_BACKEND SDL_AUDIODRIVER SDL_AUDIO_DRIVER
QT_QPA_PLATFORM=windows ER_LONG_GOP_NATIVE=1 ER_LONG_GOP_REUSE_FIXTURES=1 \
build/qt-final-release/editroom_qt_long_gop_test.exe \
  C:/msys64/ucrt64/bin/ffmpeg.exe C:/msys64/ucrt64/bin/cmake.exe \
  scripts/make-long-gop.cmake build/qt-final-release/stage4-uhd uhd
```

新增 `editroom_mlt_preview_test` 验证逐行/隔行、请求/不请求去隔行、缩小/不缩小的 8-bit planar 与 16-bit 422 planar，以及 GDK fallback，共 20 组：故意让解码前 progressive 错误，断言实际隔行扫描线被处理，逐行或未请求处理时的每行首亮度采样保持一致；另验证 4K 空工程的预览仍是全黑且 alpha=255。原版模块在新测试的原生格式断言失败，补丁版通过。该测试也纳入未来便携暂存验收，测试 EXE 在打 ZIP 前删除。

## 只读 VM/Sandbox 检查

检查 Windows optional features、CPU/系统 CIM、命令可见性、相关服务/进程、Hyper-V namespace、常见安装和 VM 默认目录，以及 `wsl --list --verbose`。未启用功能、未安装工具、未启动 VM/发行版、未修改系统配置。

- 固件虚拟化开启，系统报告 hypervisor 存在；`VirtualMachinePlatform` 启用，`HypervisorPlatform` 禁用，`vmcompute` / `hns` 在运行。
- 未找到 `WindowsSandbox.exe`、`Get-VM`、VBoxManage、VMware vmrun、QEMU 系统命令或检查的默认 VM 目录；Hyper-V CIM namespace 无效。
- 一次进程快照出现 `vmwp`，后续未出现；其来源未确认，不能据此认定有干净 Windows VM。WSL 仅列出已停止的 Debian/WSL2，它不属于 Windows 发行包的干净系统。

因此 **未确认有可用于本次便携包验收的干净 Windows 环境**；有限的只读路径检查不证明整机没有其他 VM。保留 `vm-inventory.json`、`vm-runtime.json`、`vm-process.json`；首次控制台中文编码不完整不影响路径和布尔检查，不把错误信息解码失败当作“没有虚拟机”。

## 仍缺的放行证据

- 双轨原片及原生图片呈现稳定 60 fps、编辑后的正常节奏；原片随机长 GOP 精确定位和 burst 松手尾延迟仍较高。
- 完整编辑器、多屏/DPI、真实 VFR/更长素材、物理显示/音频输出和 seek→play 半帧同步，以及干净 Windows 新包验收。
- Actions 此前持续返回 `HTTP 422: Actions has been disabled for this repository`，由 owner 处理；本轮未改设置或重试发版。不用 API 的 enabled/state 字段、历史绿灯或旧 ZIP 代替新远端双 job、artifact 和 Release 证据。
