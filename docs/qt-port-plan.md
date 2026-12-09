# Editroom Qt 迁移计划

## 范围与现状（2026-12-08）

目标是在 Windows 11 x64 复刻仓库内 macOS Swift 版的行为。**owner 决定移出范围（2026-12-09）**：不再投入 macOS 构建、parity 或发行验收，不追 Apple Silicon runner 容量；历史记录保留，后文历史中的 macOS 待验项均不再是当前门禁。共享 C++20 / Qt 6 Quick / C17 和平台抽象保持可移植，Swift 仍为行为基准。行为依据为 `Editroom/`、`Editroom/App/SelfTest.swift`，逐项验收见 [功能对照](c-port-parity.md)。不得删除 Swift/Xcode 和 C/GTK 基准，不改变 `.room` / `.cutplay` 语义。

当前顺序：阶段 4 长 GOP、双轨同步及 H.264/H.265 4K60 基线 → 撤销语义与历史上限对齐 Swift（已派发，见 [撤销预算](qt-history-budget.md)）→ 单独派发 Qt Linguist i18n（全界面 tr/qsTr、zh-CN/en-US、lupdate/lrelease、设置切换与布局验证）→ MCP `analyze_media` / `auto_edit` / `set_effects` 对照 Swift 补齐 44 工具并保留 `cancel_export`。撤销 owner 决策已落定；阶段 4 物理输出同步和 4K60 实时性能遗留仍独立保留。

本次接手时已有大量未提交 C、Qt、测试与 CI 实现，并非空白骨架。保留这些实现作为现行基础，不退回最小演示应用。阶段 1 按 owner 要求直接在 `main` 整理，未新建迁移分支；阶段 2 owner 进一步授权小步提交并 push、运行真实 Actions，覆盖此前“不 push、不运行远端 CI”的限制。接手起点为 `fe9983c`。既往测试记录不等同于本次重新验收或完整迁移完成。

## 目录与责任边界

| 位置 / 目标 | 责任 |
| --- | --- |
| `Editroom/`、`Editroom.xcodeproj/` | Swift 行为、工程模型、播放/导出与自测基准，保留不动。 |
| `csrc/project.*`、剪辑模块；`editroom_core` | C17 工程状态、数据结构、读写、确定性剪辑命令；MLT/FFmpeg 媒体链路仍在 C 核心。 |
| `csrc/editor.c`、`timeline.*`、`update_ui.*`；`editroom` | 独立 C/GTK 回归入口，可与 Qt 同时构建，也可单独关闭。 |
| `qt/core.hpp` | 最薄的 C ABI 绑定层：`extern "C"` 引用 C 接口，以 `unique_ptr`/自定义 deleter 持有 project、asset、media、error，快照只读共享；不复制模型语义。 |
| `qt/editor.*`、`edit_commands.cpp`、`editor_sessions.*`；`editroom_qt_controller` | C++20 应用编排、命令事务、撤销/重做、标签生命周期、C 状态到 QML 的适配。当前直接使用 C ABI，并非另造一份 Qt 工程模型。 |
| `qt/preview.*`、`scrub_cache.*`、`export_queue.*`、`transcription.*`、`workspace.*` | 后台线程与任务、取消和陈旧结果拒绝、缓存与会话恢复；UI 线程不做耗时解码。 |
| `qt/qml/`；`editroom_qt` | Qt Quick 窗口、素材库、时间线、属性与导出交互。QML 通过 C++ 控制器提交命令，不独立改写 C 模型。`qt_add_qml_module` 编译并打包 `Editroom` 模块。 |
| `qt/mcp*` 与 `csrc/mcp*` | 工具契约和桥接，编辑提交到当前控制器的同一状态/历史。预览、导出读该状态的版本化快照，不能另持可变工程。 |
| `tests/`、`scripts/windows/`、`scripts/macos/`、`.github/workflows/` | 确定性核心回归、真实媒体与窗口回归、依赖/打包脚本、平台 CI。 |

现有根 `CMakeLists.txt` 统一声明上述目标；先保留布局，避免为整理目录改动数十个调用点。以后仅当库边界稳定时再拆 `qt/CMakeLists.txt`。现有 C 头文件使用 GLib 类型，属于项目内部 C ABI；公开稳定插件 ABI/布局版本化是后续事项，不能将 C++ 类型暴露到 C 调用方。

## 阶段与验收门

当前门仅针对 Windows。**owner 决定移出范围（2026-12-09）**：历史上的 macOS 构建、parity、发行、路径书签和 runner 容量事项保留为历史，不再复验或作为门禁；共享代码与平台抽象仍可移植，Swift 继续作 Windows 行为基准。

每阶段先通过 Windows UCRT64 配置、构建、CTest，再记录真实 Windows 窗口与媒体证据；不把“链接成功”当作功能达标。保留 Swift 与 GTK 源码基准；macOS Qt 构建不作为阶段门。

1. **Qt 构建和启动（本次门）**：UCRT64、C17 + C++20、Qt Quick/QML；新构建目录从源码生成 `editroom_qt.exe` 和 GTK 基准；Qt 独立配置 `ER_BUILD_GTK=OFF` 也可构建。原生 `windows` 平台实际创建并显示窗口，至少交付一帧，再自动退出 0；`offscreen` 仅是额外自动测试。GitHub Actions 配置提交但远端执行单列。当前完成证据见文末。
2. **工程互读与重定位**：使用 Swift 实际生成的旧 `.cutplay`、现行 `.room`、含全可选字段的样本，做 Swift → C/Qt → Swift 回读。验证 UUID、默认值、未知附加字段、字幕词典、Magic 历史、相对/绝对路径、目录搬迁、手动批量重定位；跨盘符、UNC 和中文空格路径明确测试。~~macOS 路径测试~~ **owner 决定移出范围（2026-12-09）**。不得仅凭 C 自己写自己读宣称 Swift 互通。
3. **素材与命令**：文件/目录/拖放导入，经 C ABI 放置、音画链接、切分、修剪、移动、覆盖、轨道锁定、波纹、剪贴板；一次交互一条撤销事务、失败整批回滚。Qt 与 MCP 可交叉编辑并撤销；保存重开后验证同一状态。
4. **长 GOP 与同步**：带音频的 4K、长 GOP、B 帧、VFR；重复快速 seek/拖动/松手精确定位、seek → play、双视频双音轨切点、循环和暂停续播。记录 P50/P95 定位延迟、画面回调/节奏、掉帧/内存；默认离线内容偏差 ≤ 半帧。屏幕实际呈现和物理设备音画偏差需要相应 Windows 硬件；代理仅允许作为实现策略，最终帧与原片一致。性能不能达标则报告实测数据并挂起优化，不将代理正确性算作实时性能通过。
5. **实际导出与完整桌面工作流**：H.264/AAC、HEVC、WAV、范围与画幅、队列/取消/原目标保护，解码回读验证帧数、切点、同步、混音。扩展属性、效果、字幕、Magic/MCP、设置与快捷键、恢复、Windows 文件关联与更新，逐项清掉功能清单未验项。HEVC 小尺寸/对齐、恒速与变速保音高、HDR 各自独立验收，不互相推断。

阶段 2–5 已有大量实现和历史本机证据，仍必须按 Windows 门重新审计。尤其 Magic、场景索引、快捷键重绑、完整 HDR、复杂 4K60 实时播放尚未完成；不能因已有阶段通过宣布完整替代 Swift。macOS 已按 2026-12-09 owner 决定移出范围。

## Windows 工具链与依赖

### 本机定位与安装

本机 SDK 不在仓库 `qt/`（那是应用源码），实际位置为 `C:\msys64\ucrt64`。Git Bash 默认 `MINGW64` 且 PATH 没有 cmake，不代表未安装。先检查仓库脚本、`build/windows-deps/prefix` 与本机 UCRT64，不能混用 winget FFmpeg 或 MSVC Qt DLL。

从 Windows/Git Bash 进入现有工具链：

```bash
MSYSTEM=UCRT64 MSYS2_PATH_TYPE=inherit /c/msys64/usr/bin/bash.exe -lc \
  'cd /c/Users/Firefly/Documents/Projects/Editroom; cmake --version; qtpaths6 --qt-version'
```

新机器用 MSYS2 官方安装器，再在 **UCRT64** 中安装（滚动安装不等于版本锁）：

```bash
pacman -Syu
pacman -S --needed mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,pkgconf,qt6-base,qt6-declarative,pango,json-glib,gdk-pixbuf2,libarchive,mlt,ffmpeg,fftw,libebur128,sdl2-compat,gtk4}
```

若升级提示重启 MSYS2，重开 UCRT64 再完成升级。应用最低 Qt 版本保留为 **6.5**（使用 `loadFromModule`），CMake 最低 3.20，C++ 标准固定 20；已实测版本不是最低支持版本全矩阵认证。

### 版本锁定与可复现性

本次已安装版本和完整包集分别记录在 [阶段 1 版本锁](qt-port-stage1-packages.txt) 和本地 `build/qt-port-stage1-packages.txt`。主要直接依赖：Qt Base/Declarative **6.12.1-1**、GCC **16.2.0-7**、CMake **4.5.1-1**、Ninja **1.13.2-1**、MLT **7.42.0-3**、FFmpeg **9.1-1**。其余版本及现有 pacman 缓存包 SHA-256 随版本锁保存。

开发锁是本机已验证输入的清单，不自动改写系统包；全新机器想精确复现，应保存锁内包和传递依赖的 `.pkg.tar.zst`/签名，验证哈希及 MSYS2 签名后在独立 MSYS2 根目录 `pacman -U` 安装完整兼容集合，不能在现有机器做部分降级。旧包是否仍可取得、完整传递依赖归档尚待完成；当前 Actions `update: true` 仍是滚动开发矩阵，**不是完全锁定构建**。

发布媒体依赖已有 `scripts/windows/build-media-deps.sh`：固定 FFmpeg **9.1**、MLT **7.42.0**、Kvazaar **2.3.2** 源码 SHA-256，NVCodec **n13.0.19.0** 及 AMF **1.5.2** 头文件的固定来源/哈希。复用仓库 `build/windows-deps/prefix` 的独立 LGPL 构建，不把 MSYS2 开发媒体 DLL 当成 MIT 路线发行包。脚本锁定与源码归档需随包一起保留；Qt 与其他运行库仍须独立锁定。

```bash
bash scripts/windows/build-media-deps.sh build/windows-deps
prefix="$PWD/build/windows-deps/prefix"
export PATH="$prefix/bin:$PATH"
export PKG_CONFIG_PATH="$(cygpath -am "$prefix")/lib/pkgconfig"
cmake -S . -B build/qt-release -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DER_BUILD_QT=ON -DER_BUILD_GTK=OFF -DER_WINDOWS_RELEASE=ON
cmake --build build/qt-release --parallel 6
ctest --test-dir build/qt-release --output-on-failure --no-tests=error
```

`melt -query consumers/transitions` 已确认开发环境有 `avformat`、`sdl2_audio`、`affine`。扫描可选 ladspa、qt6、resample、rnnoise、rtaudio、rubberband、sox 模块时存在缺 DLL 警告；未证明这些能力可用，也不因此否定基础 Qt 窗口启动。相关媒体功能进入验收前需按模块依赖树核对。无需为阶段 1 盲装所有可选插件。

## 本地验证与证据规则

```bash
# 以下命令在 UCRT64 仓库根目录运行。
cmake -S . -B build/qt-port-stage1 -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DER_BUILD_QT=ON -DER_BUILD_GTK=ON
cmake --build build/qt-port-stage1 --parallel 6
QT_QPA_PLATFORM=windows build/qt-port-stage1/editroom_qt.exe --smoke-test
QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software \
  ctest --test-dir build/qt-port-stage1 --no-tests=error --output-on-failure
```

启动烟测不启用恢复和 MCP，也不写真实用户工程（Qt 自身仍可能维护渲染缓存）；等待 `QQuickWindow::frameSwapped` 后输出平台、可见/暴露状态、尺寸和输入/播放结果，十秒超时，适合自动验证。它不是完整桌面交互验收。另以 `ER_BUILD_GTK=OFF` 新目录构建 `editroom_qt`，并以 `ER_BUILD_QT=OFF` 验证 C/GTK 基准独立可用。

测试输出、CMakeCache、构建日志放 `build/`，不提交临时工程、媒体缓存、个人配置或打包二进制。提交的验收摘要记录机器、命令、退出码、范围和局限，不把以前 ZIP 的验证用于证明新源码。

## CI、打包与平台推进

- `.github/workflows/windows-ci.yml` 已有两个独立 Windows UCRT64 job：C17/GTK 与 Qt Quick；从源码配置、构建、运行 CTest。Qt job 使用 offscreen/software，另外保留原生窗口 smoke 的本机证据；不要把 CI 无界面通过写成用户设备播放实测。
- `.github/workflows/windows-release.yml` 已有独立 LGPL 媒体构建、双前端测试和便携包/源码包/校验清单，`scripts/windows/verify-qt-archive.ps1` 可验证最终 ZIP。后续在 owner 授权 push 后关联 Actions run URL、提交 SHA、最终资产 SHA-256；当前未触发，远端成功尚未知。
- 后续 CI 加依赖包归档/哈希检查、失败日志与测试证据上传、固定环境矩阵；正式发行使用同一份已验证产物，不在发布步骤重新编译。
- 干净 Windows 11 VM（无 MSYS2/Qt/FFmpeg/开发 PATH）验收实际导入、双轨剪切、拖动、保存重开、导出与更新；系统 PATH 隔离或新解压路径仅是部分部署验证，不能代替 VM。
- `.github/workflows/macos-ci.yml` 已按 **owner 决定移出范围（2026-12-09）** 改为仅手动触发，`scripts/macos/` 及既往实现和证据保留但不继续修复/验收。Windows C/GTK 与 Qt 源码 job 继续作为当前门禁；不改上游 Swift release 流程。

## 风险、待验证和 owner 决策

- [ ] **阶段 3 撤销语义与历史上限（owner 已决策，阶段 4 worker_done 后派单）**：owner 决定（2026-12-09）两项均对齐 Swift：素材库导入/重定位移出剪辑撤销，相关测试更新为 Swift 语义；历史上限从 Qt 64 步对齐至 Swift 200 步，并配套快照内存预算策略。实施时评估快照实际内存占用，用测量数据决定超预算后的降级或存储优化，不预设未验证的方案。任务与阶段 4 验证并行不做、不打断当前验收；阶段 4 worker_done 后由 owner 正式派单，与 i18n 和 MCP 补全一并排入后续队列。双源音流目前只放置一条链接音频，不宣称支持源流选择/全部流展开。现状证据见 [阶段 3 验收](qt-edit-parity.md)。
- [ ] **文件兼容**：构造夹具已通过真实 Foundation Codable 与 Qt 双向逐字段回读，覆盖 UUID 字典、magicHistory 及离线跨盘符/UNC 回退；真实 Swift GUI 夹具、全可选字段组合、未知字段完整保留、真实跨卷/SMB 仍待补验。~~macOS 安全书签仍待补验~~ **owner 决定移出范围（2026-12-09）**。禁止另造 Qt 格式。
- [ ] **共享状态与线程**：所有 UI/MCP 修改到单一可变工程；任务快照、版本戳、取消、析构顺序与关闭标签的设备释放持续压力测试，避免 UAF 与陈旧结果覆盖。
- [ ] **真实媒体能力**：长 GOP/VFR/4K60 的屏幕帧节奏和物理声卡同步；变速保音高块接缝、反向、HEVC 尺寸/驱动差异、HDR 混合与效果、相机 Log 原片。性能不足必须如实记录。
- [ ] **跨平台替代**：Windows 无 Apple Speech/Vision/Foundation Models，离线 Whisper 是现有转写适配，不等价于完整 Apple 场景搜索、Voice Isolation 或 Magic Local；后端选择、模型体积与分发许可需 owner 决策。
- [ ] **Qt/媒体许可**：发行前按实际 DLL、QML 模块、插件核对 Qt Core/Gui/Qml/Quick/QuickControls2/Concurrent/Network 和各传递依赖，动态替换能力、许可证文本、对应源码与构建材料、用户重新链接权利；不能把 MIT 仓库许可推及 Qt/MLT/FFmpeg。避免 GPL-only Qt 模块；媒体独立 LGPL 配方禁用 GPL/nonfree，核对最终 buildconf 与 MLT 插件而非只看开关。
- [ ] **发行信任与平台**：更新源授权、签名和哈希信任链、Windows 代码签名、GitHub Release 权限需 owner 决策；本次不提交密钥，不对外发布。~~macOS 签名/公证~~ **owner 决定移出范围（2026-12-09）**。
- [ ] **可复现/干净系统**：完整 MSYS2 锁定包集及源码归档、最终 Qt 发布包、Windows 无工具链 VM 待单独验收；Windows 源码 Actions 已多次通过，不等同于发行包验收。~~真实 macOS 验收~~ **owner 决定移出范围（2026-12-09）**。

## 本次阶段 1 结果

本次在 Windows x64（系统 build `10.0.26300.9974`）使用上述锁定的现有 UCRT64 开发依赖完成：

| 验证 | 本次结果与证据 |
| --- | --- |
| 新目录 Qt + GTK 全量构建 | `build/qt-port-stage1`，269 个 Ninja 步骤完成，退出 0；`configure.log`、`build.log`。 |
| 原生窗口启动 | `QT_QPA_PLATFORM=windows ... --smoke-test`，退出 0；`native-window.log`。 |
| 原生 CTest + GPU | `QT_QPA_PLATFORM=windows QSG_INFO=1 QT_FORCE_STDERR_LOGGING=1 ctest --test-dir build/qt-port-stage1 -R '^editroom_qt_window_smoke$' -V`，1/1 通过；`native-ctest.log` 确认 D3D11 / NVIDIA GeForce RTX 5060 Laptop GPU，未使用 offscreen/software。 |
| 自动回归 | offscreen/software 下 **44/44 通过，148.54 秒**；`ctest.log`、`Testing/Temporary/LastTest.log`。涵盖 C 核心、GTK/MCP、Qt 窗口/集成/导出/拖动/素材与会话等；未配置可选 Whisper 三个参数，因此不包含真实 Whisper 转写两项回归，也未启用可选 4K60 诊断。 |
| Qt 单独构建/原生启动 | 全新 `build/qt-port-only`，`ER_BUILD_QT=ON ER_BUILD_GTK=OFF BUILD_TESTING=OFF`，构建及启动均退出 0；对应 configure/build/native-window 日志。 |
| GTK 独立构建 | 全新 `build/qt-port-gtk`，`ER_BUILD_QT=OFF ER_BUILD_GTK=ON BUILD_TESTING=OFF`，构建退出 0；本项不声称新做 GTK 原生鼠标交互验收。 |
| 基准保留 | `git diff --name-only HEAD -- Editroom Editroom.xcodeproj README.md Vendor` 无输出，Swift/Xcode/上游 FFmpeg 均未修改。既有 GTK 实现按 owner 授权接手归档，没有删除基准入口。 |

关键原生输出：

```text
Qt smoke passed: platform=windows visible= true exposed= true size= QSize(1280, 800) frameSwapped= true inputsOpened= true playback= false
```

联合构建的 `editroom_qt.exe` SHA-256 为 `0ad9455a7c84a0451f11717a7c96eb450633ca8f143cbe1471c309664f9ee448`；Qt-only 构建为 `51b8046771675f6f8342e71ae34f8873e9d8be4ef652bd11b048f611bc1cb5b1`。这是本地开发 EXE 标识，不是签名发布包或可复现二进制承诺。

本次没有下载额外 SDK；没有重新发明已经存在的 UI；CMake 使用 `qt_standard_project_setup(REQUIRES 6.5)` 和明确 C++20，将 QML 输出目录对齐 `Editroom` URI，并保留 C-only 目标不依赖 Qt 自动生成器。启动烟测新增首帧及平台日志和 CTest 入口，使阶段 1 不再仅凭进程存在判断成功。

提交整理按“现行 C/GTK + Qt + 回归基线”“平台 CI/打包脚本”“迁移计划与阶段 1 证据”分主题；既有实现已经耦合成完整前端，不能编造其历史或声称本次从零实现了全部功能。构建产物、原有 `Testing/` 与 `format-check-test-*` 临时目录留在本地，不纳入提交。本次只完成阶段 1 重新验收，不代表全部功能迁移完成。

本次已整理的实现提交为 `2ff651f`（C17、Qt Quick 及共享媒体回归基线）与 `bbf9a63`（Windows/macOS CI 和便携发行流程）；随后文档提交收录本计划、版本锁、原有完整功能清单及协作方向。基线提交较大是因为 owner 要求接手并保留整套遗留未提交实现，不是重新编造独立阶段 2–5 的开发历史。平台 shell 脚本通过 `bash -n`，但不等于打包及远端工作流执行通过。

阶段 2 使用明确标注的构造夹具，新增 Qt 公共控制器读写及四类重定位 CTest，本机联合完整 49/49 通过（174.60 秒）；提交 `e2df731` 的 [Windows 源码 Actions](https://github.com/Sakura520222/Editroom/actions/runs/48084731260) 两 job 全绿。[Intel macOS 互读 job](https://github.com/Sakura520222/Editroom/actions/runs/48084731284/job/147542037118) 使用 Swift 6.1.2 实际编译 Foundation 参考程序，两种后缀的 Swift → Qt → Swift 及 Qt → Swift 逐字段比较通过，项目 CTest 6/6（53.76 秒）。Apple Silicon job 因无 runner 未开始构建而取消，整个 macOS run 不算全绿，保留“待 runner 容量”，不反复消耗重试。逐字段矩阵、来源、限制和链接见 [阶段 2 工程兼容验收](qt-project-compatibility.md)。真实 Swift GUI 夹具、干净 Windows VM、许可证发布核对及完整 macOS 验收仍未完成。

阶段 3 提交 `0f9a4d0` 新增真实编码媒体的 Qt/MCP 混合编辑链，本机完整 **50/50 CTest（177.78 秒）**，Windows [48092217752](https://github.com/Sakura520222/Editroom/actions/runs/48092217752) 双 job 全绿。已完成三档盘点和 Swift 44 项 MCP 工具运行时差集，保留三个缺失工具；库撤销与历史深度属于本节待 owner 决策，不以通过测试掩盖差异。Whisper 转写留字幕阶段。阶段 4 长 GOP / 4K60 证据见 [阶段 4 验收](qt-stage4-long-gop.md)，性能未达实时则明确挂起优化。

owner 排期：阶段 4 worker_done 后由 owner 正式派单：**撤销语义与历史上限对齐 Swift**（素材库导入/重定位不进入剪辑撤销；历史 200 步并评估快照内存，设置实测预算并按超预算测量选择降级或优化策略）、**Qt Linguist i18n**（C++ `tr()` / QML `qsTr()` 全界面覆盖、zh-CN/en-US `.ts`、CMake lupdate/lrelease、设置语言切换、布局切换验证），以及 **补齐 MCP** `analyze_media`、`auto_edit`、`set_effects`（对照 Swift 44 项全集并为三工具增行为验收测试，保留 Qt 扩展 `cancel_export`）。撤销决策已记录但这些工作都尚未在本阶段实现或勾选。
