# Windows Qt 终点批次收尾报告

日期：2026-12-10。范围为 Windows 11 x64；macOS Qt 已按 owner 决定移出本批，Swift 与 GTK 代码/入口仍保留。

## 当前结论

`analyze_media`、`set_effects`、`auto_edit` 已实现并推送；Qt 公布上游 44 个 MCP 工具，额外保留 `cancel_export`。Windows 新构建和便携包默认指向 Qt。此前 `9645c40` 独立候选的 **63/63 CTest、200 次启停、Qt/GTK 双包及最终 ZIP 功能/源码检查通过**；后续本地预览优化使用同一发行库路线，最终补丁的完整回归为 **64/64，484.31 秒**，详见 [性能补记](qt-preview-performance.md)。旧 ZIP 未重新生成，**不含新性能补丁**。**这不是“全部 Swift 功能等价”或正式发行放行**：GitHub Actions 当前拒绝触发，干净 Windows、物理音画同步与下列功能缺口未验收；不使用历史包或旧 CI 绿灯充数。

## 实现与提交

| 提交 | 内容 | 本批直接证据 |
| --- | --- | --- |
| `70856f3` | 真实媒体分析、节拍、BSD 人脸检测、只读后台 MCP 与缓存 | 分析专项各 20 次，共 60/60；`build/qt-analysis-final-repeat-tests.log` |
| `5ba514d` | MCP 效果、Hue/Saturation、Levels gamma、原子校验和共享渲染 | 7/7 相邻媒体回归；`build/qt-effects-neighbor-test.log` |
| `bab1d58` | plain 自动规划/已有剪辑改善、单步提交、冲突与取消 | 专项五次通过；聚焦 MCP/分析/Whisper 13/13，`build/qt-auto-edit-repeat.log`、`build/qt-auto-edit-final-neighbors.log` |
| `7805a7d` | 更新通用 MCP 离线工具显隐断言 | 独立发行全量 63/63 与 200 次启停通过，见下文 |
| `415f3b5` | Windows Qt 默认入口、独立 libtiff、许可证/源码材料与发行/验收脚本 | 联合编译、默认入口原生窗口启动、第一轮双包及最终 ZIP 复验通过 |
| `a2e8f9f` | 固定翻译文件行尾，兼容 Windows Git/MSYS2 Git 的干净工作树检查 | 第一轮四个 ZIP 与对应源码全部通过哈希/CRC 检查 |
| `9645c40` | 可选 Qt 开始菜单快捷方式、最终运行/源码 ZIP 检查器与封装器清单 | 快捷方式安全测试、四个 ZIP 哈希/CRC/源码覆盖及最终 Qt ZIP 功能复验全部通过 |

自动剪辑跟随 Swift 实际 `MagicShow.start(... recipe: .plain)`，不跟随过时的“总替换时间线”描述；无标题请求不虚构标题。细节见 [自动剪辑](qt-auto-edit.md)、[效果](qt-effects.md)、[分析](qt-media-analysis.md) 和 [工具对比矩阵](qt-edit-parity.md)。

## 功能对照清单如何阅读

[完整清单](c-port-parity.md) 保留历史实测与未勾选项。本次不把下列大项统一勾选：

以下是本批完成时的勾选数量，不是按功能权重计算的完成率；“Qt 迁移进度”与后续区域存在重叠，不能相加当作功能总数。

| 清单区域 | 已勾选 | 未勾选 |
| --- | ---: | ---: |
| Qt 迁移进度 | 44 | 2 |
| C/GTK 基准 | 10 | 0 |
| 工程与媒体库 | 6 | 4 |
| 编辑、时间线与播放 | 14 | 4 |
| 画面、字幕、音频和导出 | 6 | 5 |
| Magic 和 MCP | 0 | 5 |
| Windows 应用与发行 | 2 | 4 |

| 区域 | 当前可用与已覆盖 | 未完成/不等价边界 |
| --- | --- | --- |
| 工程/历史 | `.room` / `.cutplay`、相对/盘符/UNC 构造夹具、Swift Foundation 互读、200 步/256 MiB 历史预算 | 真实 Swift GUI 全字段工程、真实跨卷/SMB 权限与素材历史组合 |
| 编辑/媒体 | 联动分割修剪/移动删除、变速反向冻结、轨道、标题、音频、导出、MCP 共用工程 | 上游全部自测名称/边界并非一一移植，字体/CPU 效果与 Core Image 有差异 |
| 长 GOP/4K | 条码帧、代理拖动/播放、20 次松手 P95、双轨切点/掉帧/时间线速率、内容同步、导出回读、独立原生预览窗口交换/回读 | 4K60 双轨原片和窗口呈现仍未达标；完整编辑器/物理音频时钟不可由内容同步代替 |
| 颜色/HDR | SDR 调色和效果；有限同画幅正常速度 HLG 硬切/覆盖，硬件能力探测 | 完整 HDR 合成、混合色彩、Log 时间线链、原生 HDR 预览、字幕/效果/变速 HDR |
| 字幕/分析 | 外部 Whisper、改词、缓存、MCP 词级查询、真实人脸/节拍 | 自动/多语言准确度、场景索引；Windows 无 Apple 美学/utility 与 Voice Isolation |
| MCP/Magic | 44 工具名 + `cancel_export`，HTTP/stdio、共享历史、plain auto_edit | 完整参数组合、Magic 自然语言/provider、AgentConnect、草稿预演/多游标，不宣称已迁移 |
| UI/平台/发行 | Qt 窗口、双语、标签/恢复、拖放、可选打开方式脚本、共享库便携布局 | 原生文件/颜色对话框、多屏/DPI、辅助功能、Explorer 实机、签名、生产更新信任链与干净系统 |

旧的 [阶段 4 报告](qt-stage4-long-gop.md) 中内容正确性与性能明确分开。历史同步最大偏差 0.094/0.063 ms 是解码内容测量，不是实际 seek → play 输出时钟认证。

`9645c40` 旧候选发行库曾测得 4K60 H.264 原始/代理约 8.83/18.44 fps，HEVC 约 7.56/15.81 fps；双轨约 3.66 fps、时间线速率 0.40–0.41 倍，松手精确帧约 670/796 ms。这些是旧运行，不是新补丁结果；当时指标副本保留为 `build/qt-perf-round1/historical-{sd,uhd}.json`，`stage4-*/metrics.json` 是后续测试会覆盖的工作文件。

### 2026-12-10 本地预览性能补记

以 `432a8a3` 为基线，本轮只本地修改并提交，不推送、不改 Actions、不建 tag/Release。MLT 在惰性解码后确认 progressive，逐行源避免无用 YUV422 往返，swscale 先缩小原生平面再转 RGB；应用纯黑背景按请求尺寸生成。隔行仍转换并去隔行，不降精确帧要求、不改播放缓冲/队列。最终补丁完整 **64/64 CTest（484.31 秒）**通过，新增 20 组 8/16-bit planar、隔行和 GDK normalizer 回归。旧 `9645c40` ZIP 未重打包，**不含本轮性能补丁**。

独占串行对照里，H.264/HEVC UHD 原片 offscreen 从 8.17/8.41 提升到 25.74/28.94 fps；代理从 16.59/15.47 到 56.86/56.88 fps。原生窗口 frameSwapped 单轨约 28–30 fps，双轨原片未编辑/编辑后约 26.25/19.91 fps，仍未达实时。双轨编辑原片 offscreen 为 14.33 fps、时间线速率 0.753；全量 CTest 同路径时间线速率更低，为 0.263。松手延迟不稳定：串行 H.264 20 次 P95 261→288 ms，HEVC 246→166 ms；burst 松手仍约 675–812 ms。修复后的 **200 次播放/停止压力测试另通过（63.47 秒）**。画面内容、解码内容半帧同步（最大偏差 0.09375/0.0625 ms）及 PCM 混合（最大样本误差 1）断言通过，但不代表物理显示 scanout 或音频设备时钟验收。

只读检查未确认有可用的干净 Windows VM/Sandbox：虽报告 hypervisor 已存在，未找到常见 VM 工具/默认目录；Hyper-V CIM namespace 无效，WSL 仅列出停止的 Debian/WSL2。曾见一次 `vmwp`，后续未复现，不能当作可验收 Windows 客体。未安装、启动或改变系统配置；有限路径检查也不证明机器上没有其他 VM。性能口径、串行结果与缺失验收证据见[本地性能报告](qt-preview-performance.md)。

最终补丁的完整 **64/64 CTest（484.31 秒）**含重生成夹具、编辑/播放、双前端、MCP 和导出。该全套运行 UHD 单轨 H.264 原片/代理为 59.88/59.90 fps，HEVC 为 45.31/58.12 fps；双轨未编辑为 10.29/34.13 fps、编辑后为 10.58/37.38 fps，编辑后原片时间线速率仅 0.263 倍。20 次代理就绪后松手 P95 为 169.66/215.25 ms，但 burst 松手为 577.98/1316.29 ms。详见[性能报告](qt-preview-performance.md)，不把回调接近 60 fps 当作呈现通过。

## 本地发行构建和产物

发行媒体：`build/windows-pipeline-hdr-deps/prefix`；应用：`build/qt-final-release`，`ER_WINDOWS_RELEASE=ON`、Qt/GTK 联合、Release 优化。FFmpeg 9.1、MLT 7.42.0（旧 ZIP 仅 SDL2 所有权补丁；当前本地构建另含原生格式缩放补丁）、Kvazaar 2.3.2；libtiff 4.7.2 独立关闭 JBIG，避免系统 GdkPixbuf 间接引入 GPL JBIG-KIT。Qt Base `6.12.1-2`、Declarative/Translations `6.12.1-1`，实际依赖版本以包内 TSV 为准。

以下为旧 ZIP 对应构建证据：完整发行 **CTest 63/63（437.13 秒）**及 **200 次播放/停止（86.15 秒）**。首轮 61/63 中两个通用 MCP 夹具的工具数量断言仍为 29、未包含新增 `set_effects`，更新为 30 并明确断言 `auto_edit` 在无后台通道的夹具隐藏后重跑全量。直到 `432a8a3` 的后续提交仅调整入口脚本、发行材料、工作流和文档；旧包 EXE 与当时构建哈希一致，不能再与含性能补丁的当前构建混称。历史日志入口：

- `build/qt-final-release-configure.log`、`build/qt-final-release-build.log`、`build/qt-final-release-ctest2.log`、`build/qt-final-release-stress200.log`；首轮 `build/qt-final-release-ctest.log` 保留失败记录。
- `build/qt-final-media-build2.log`（FFmpeg 已重建；之后 libtiff 原站失败，由独立脚本补完）、`build/qt-final-tiff-build2.log`、`build/qt-final-mlt-build.log`。
- Windows 默认入口新目录 `build/qt-default-entry` 未显式传前端参数，缓存为 Qt ON、GTK OFF；应用编译及原生 Windows 平台 `--smoke-test` 通过，日志 `build/qt-default-entry-build2.log`、`build/qt-default-entry-smoke2.log`；`cmake --install` 的应用与翻译落位已通过。安装目标不是完整 DLL 部署，发行仍用打包脚本。首轮误将审查用 Qt 源码解压到仓库 `build/`，Qt 递归扫描碰到上游故意无效的测试 QML 而失败；已移到批准的临时目录，打包也固定在仓库外临时目录收集通知，未更改应用 QML 或跳过扫描。

此前已打包候选按 `9645c40` 生成，位于 `build/qt-final-dist-9645c40/{qt,gtk}`，不含本地后续预览优化；`build/qt-final-dist/{qt,gtk}` 是更早已验证但不含快捷方式/封装器清单的 `a2e8f9f` 中间候选。下文 ZIP 路径和哈希全部保持旧包原始身份，不是本轮新性能候选。

旧包应用 `bin/editroom_qt.exe`：6,900,694 字节，SHA-256 `523f364658751714bffe0634dc65a11cb88c151e59cbc3cb7e9898916bf57994`。源提交以包内 `BUILD-REVISION.txt` 为准；性能补记不回写已校验 ZIP。

### 旧候选本地产物（未含本轮性能修复）

共同源码提交：`9645c40ad85237f5a1805f9e59f38c945d12df2e`。以下路径相对于仓库；汇总清单 `build/qt-final-dist-9645c40/SHA256SUMS.txt` 使用 `qt/`、`gtk/` 前缀，各前端目录也保留自己的清单。

| 产物 | 实际路径 | 字节数 |
| --- | --- | ---: |
| Qt 主应用 | `build/qt-final-dist-9645c40/qt/Editroom-dev-9645c40-windows-qt-x64.zip` | 85,880,877 |
| Qt 对应源码 | `build/qt-final-dist-9645c40/qt/Editroom-dev-9645c40-qt-sources.zip` | 512,501,395 |
| GTK 参考应用 | `build/qt-final-dist-9645c40/gtk/Editroom-dev-9645c40-windows-x64.zip` | 55,722,725 |
| GTK 对应源码 | `build/qt-final-dist-9645c40/gtk/Editroom-dev-9645c40-media-sources.zip` | 434,921,623 |

```text
2267f1cfdd3fa4193a3d26301745d75ec654f46b33f85e6578cf947e9cd909a3  Qt 运行包
fabf7a7fb634ca977b5c56c27c33883246cdbb295bdc000808f297463e831003  Qt 源码包
01f5d879c66673f2797bf382a13d7622e3bbd4f0d8cbab3c9ad2047ffb386879  GTK 运行包
c3a2ad996bbacf570de36b691b8a71da867de549c92508b12ece73a83d176b6b  GTK 源码包
```

验证证据：

- `build/qt-final-package-qt3.log` / `build/qt-final-package-gtk2.log`：独立媒体库、中文空格暂存目录、系统 PATH 下的媒体/剪辑/导出验收通过；测试程序与临时 NASA 图未进入运行 ZIP。
- `build/qt-final-artifacts-check2.json`：四个 ZIP 的 CRC 和外层 SHA-256、Qt 2,110 / GTK 3,215 个文件级 SHA-256、源码清单及对应包覆盖通过；未发现 `libjbig`、x264/x265、MSYS runtime 或测试程序。Qt 清单含 56 个运行包、3 个 Qt 对应源包及 52 个其余唯一 MSYS2 源包；GTK 为 62 个运行包及 61 个唯一对应源包。两者均附 6 个固定媒体/接口源码归档及 MLT 补丁。
- `build/qt-final-archive-verification-9645c40/verification.log`：最终 Qt ZIP 全新解压，在系统 PATH 下通过格式检查、原生 Windows 窗口播放、MCP effects、auto_edit、核心/MCP analysis、真实 Whisper captions 与临时更新替换/启动；包内 EXE 哈希等于本次构建。
- 真实 Whisper 首词为源时间 1.384 秒，HTTP/stdio 字幕改词、隐藏、保存/移除、跨进程缓存与同大小同时间戳替换失效均通过；外部 CLI/模型未分发。auto_edit 复验包含实际画面和音频导出、单步撤销、文档/修订冲突与取消。
- `build/qt-final-shortcut-test.log`、`build/qt-final-shortcut-package-test.log`：源码脚本和最终包内脚本在临时目录创建/核对/撤销 Qt 快捷方式通过，未改用户真实开始菜单。`build/qt-final-verifier-checks.log`：损坏哈希和越界清单拒绝通过。`build/qt-final-translations-check.log`：1,394 条翻译占位符/过滤器/复数检查通过。

上述证据和媒体配置副本集中在 `build/qt-final-evidence/`，不是远端 artifact 或干净系统结果。归档内 `Editroom-source.zip` 的 Git 注释提交与 `BUILD-REVISION.txt` 一致；最终报告补记提交不改变运行/源码候选身份。

### 复现命令（MSYS2 UCRT64）

完整安装依赖列表见 [.github/workflows/windows-release.yml](../.github/workflows/windows-release.yml)。系统 NASM 必须可用；本机使用既有 `build/windows-pipeline-hdr-deps/local-tools/ucrt64/bin/nasm.exe`，未修改系统安装。

```bash
bash scripts/windows/build-media-deps.sh build/windows-deps
prefix="$PWD/build/windows-deps/prefix"
export PATH="$prefix/bin:$PATH"
export PKG_CONFIG_PATH="$(cygpath -am "$prefix")/lib/pkgconfig"
cmake -S . -B build/release -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DER_WINDOWS_RELEASE=ON -DER_BUILD_QT=ON -DER_BUILD_GTK=ON \
  -DFFMPEG_PROGRAM="$(cygpath -am "$prefix")/bin/ffmpeg.exe" \
  -DER_TEST_FIXTURE_FFMPEG="$(cygpath -am /ucrt64/bin/ffmpeg.exe)"
cmake --build build/release
ctest --test-dir build/release --no-tests=error --output-on-failure
EDITROOM_PLAY_STOP_CYCLES=200 ctest --test-dir build/release -R '^editroom_qt_scrubbing_test$' --output-on-failure
bash scripts/windows/package-windows.sh build/release build/windows-deps dist/qt local
bash scripts/windows/package-windows.sh build/release build/windows-deps dist/gtk local gtk
python scripts/windows/verify-release-artifacts.py dist/qt dist/gtk
```

本机实际打包使用 `build/qt-final-release`、`build/windows-pipeline-hdr-deps`、输出 `build/qt-final-dist-9645c40/qt` / `gtk`、标签 `dev-9645c40`。最终 Qt ZIP 复验命令（PowerShell 7，三个语音参数省略时不做真实 Whisper）：

```powershell
pwsh -File scripts/windows/verify-qt-archive.ps1 `
  -Archive build/qt-final-dist-9645c40/qt/Editroom-dev-9645c40-windows-qt-x64.zip `
  -BuildDirectory build/qt-final-release `
  -OutputDirectory build/qt-final-archive-verification-9645c40 `
  -SpeechCli build/whisper-fixture/whisper-b5907/Release/whisper-cli.exe `
  -SpeechModel build/whisper-fixture/ggml-tiny.en-q5_1.bin `
  -SpeechFixture 'build/whisper-fixture/延时英语.mp4'
```

`ER_TEST_FIXTURE_FFMPEG` 只用系统开发 FFmpeg 的 GPL 编码器合成 H.264/HEVC B 帧/长 GOP 夹具，不部署、不链接到应用。所有实际应用、导出和便携检查仍使用独立发行库。可选真实 Whisper 三个配置项见 [Windows 构建说明](../scripts/windows/README.md)，CLI/模型不进入发行包。

## 待 Actions 恢复后验证

本批手动 `gh workflow run windows-ci.yml --ref main` 返回 **HTTP 422: Actions has been disabled for this repository**，push 也未产生本次 run。已报告协调者，未改仓库设置。以下仅是历史绿灯，不是 `70856f3` / `5ba514d` / `bab1d58` 或发行材料提交的证据：

`windows-release.yml` 手动触发也返回相同 422。只读 API 同时显示 repository actions permissions `enabled=true`、两份 workflow `state=active`，因此不能推断只需打开某个 workflow 开关；owner 需检查账号/仓库/平台侧限制。没有创建 tag 或 GitHub Release。

- [48328923757](https://github.com/Sakura520222/Editroom/actions/runs/48328923757)，SHA `f3a0b37165a9d6ddeb4ca83631ff8541a110da54`，Windows C/GTK 与 Qt 双 job 通过。

tag `v*` 触发工作流已具备双前端构建、完整 CTest、200 次启停、便携测试、最终 ZIP 复验、源码归档、SHA-256 和 draft Release 附件；仅通过 `actionlint` 不能当作工作流运行成功。未获得本次双 job 与 Release 证据前不发布正式版；恢复 Actions 后由 owner 选择版本 tag 并运行，不能用手工上传本地 ZIP 冒充远端构建产物。

协调者已决定继续本地发行收尾，Actions 恢复由 owner 处理，不把远端阻塞当作取消本地交付。恢复后的明确待办：

- 对 `bab1d58` 及之后的最终 `main` 提交运行 `windows-ci.yml`，取得 C/GTK、Qt 两个 job 的新绿灯、源码 SHA、完整测试和 200 次启停证据；旧 run 不复用。
- 手动预演 `windows-release.yml` 后，用 owner 选定的 `v*` tag 验证远端独立媒体构建、双前端便携测试、最终运行/源码 ZIP 检查、最终 Qt ZIP 复验、artifact 与草稿附件；核对 tag SHA、包内 `BUILD-REVISION.txt` 和四个 ZIP 的 SHA-256。
- 将新 Actions run、artifact 和 draft Release 链接补入本报告，再由 owner 完成干净系统、设备及许可复核后决定发布。

`windows-ci.yml` 已有 `windows-ci-${{ github.ref }}` concurrency 组和 `cancel-in-progress: true`，取消同分支旧 run。路径过滤与 MLT 缓存属于可选节约措施，本批没有引入新的未验证缓存键/依赖复用风险。

## 许可证、源码与入口

- 许可证专文：[windows-licenses.md](windows-licenses.md)；包内 `licenses/README.md`、`msys2-runtime-packages.tsv`、各许可原文。
- 对应源码 ZIP：应用提交源码、Qt 对应上游/配方/补丁、其余 MSYS2 运行依赖源包、FFmpeg/MLT/Kvazaar/libtiff/NVENC/AMF 固定源码与配置、MLT 补丁、BSD 人脸检测器。Qt 上游 tar 与 `.SRCINFO` 核对；其他归档哈希记录本次身份，不宣称逐位重现所有依赖。
- Qt 启动：根目录 `Editroom.cmd` → `bin/editroom_qt.exe`；命令行/MCP 可直接用 EXE。GTK 参考包保留 `bin/editroom.exe`；Swift 的 Xcode scheme、release/publish 脚本与代码未替换。
- 开始菜单采用便携包的显式 `editroom-shortcut.ps1`，当前用户快捷方式直接指向 Qt；不自动注册、不需管理员、拒绝覆盖别的安装，`-Remove` 可撤销。临时目录的创建/幂等/冲突/WhatIf/删除测试通过，真实开始菜单/Explorer 点击仍由 owner 实测；本批不提供 MSI。
- Qt 实际插件包括 `platforms/qwindows.dll`、imageformats 的 GIF/ICO/JPEG、Schannel/certificate-only TLS、networkinformation 和 generic 插件；Quick Controls 样式随 QML 模块部署，含 Basic、Fusion、FluentWinUI3、Windows 等。应用不使用 Qt Widgets，不凭空要求 Widgets 的 `styles/` DLL；实际文件以 `FILE-SHA256SUMS.txt` 为准。
- 运行 ZIP 附 `BUILD-REVISION.txt` 与文件级 `FILE-SHA256SUMS.txt`；同次运行/源码四个 ZIP 的 SHA-256 汇总独立保存。
- Qt 翻译目录的 MSYS2 许可元数据与上游默认 `licenseRule.json` 不同，二者和对应源码均原样附上；owner 正式发布前必须复核，不把翻译许可差异伪装成已解决的 LGPL 结论。

## owner：干净 Windows 11 x64 验收步骤（尚未执行）

1. 在无 MSYS2、Qt SDK、FFmpeg、GCC、Whisper 的新 Windows 11 x64 VM 或实机记录 OS、GPU/驱动、音频设备、显示缩放。仅下载本次运行 ZIP、对应源码与清单；用 `Get-FileHash -Algorithm SHA256` 核对。Windows N 单独验证 Media Feature Pack 缺失时的提示及安装后行为。
2. 解压到含中文和空格的用户可写目录，双击 `Editroom.cmd`。确认 Qt Windows 平台插件、QML 和中英翻译可用；不修改系统 PATH、不复制开发机 DLL、不关闭 SmartScreen。可选运行 `editroom-shortcut.ps1`，从开始菜单实际打开 Qt 后用 `-Remove` 撤销；移动整个目录到另一位置后再次启动并按需重建快捷方式。
3. 通过系统文件对话框及 Explorer 拖放导入真实含音频 H.264/HEVC/VFR/长 GOP/4K 素材；双轨切分、首尾修剪、跨轨移动、撤销重做；系统颜色对话框、100/150/200% DPI、多显示器、键盘焦点和辅助功能逐项记录。
4. 保存 `.room` 与 `.cutplay`，退出重开；复制工程及素材到新目录/真实跨卷、测试离线提示和重定位。使用可选 `editroom-open-with.ps1` 添加当前用户打开方式，再从 Explorer 打开、验证激活/转发并用 `-Unregister` 移除；不抢占系统默认关联。
5. 开启 MCP，以真实客户端调用导入、效果、分析、auto_edit、历史和导出；在后台分析期间编辑/换工程/取消，确认不覆盖新编辑。外部 Whisper 另测未配置、配置后转写和字幕改词，不将模型纳入包。
6. 用物理扬声器/耳机检查快速 seek → play、暂停恢复、循环、反复启停、变速、切点、双轨混音与长片漂移，采样实际输出时钟和呈现，不只看播放头。记录 4K60 实际帧率/掉帧，未达标不得写实时通过。
7. 实际导出 MP4 H.264、HEVC、WAV、LUFS、范围及竖/方画幅，用独立播放器/探测器回读音画；硬件 HLG 只在支持设备检查 Main10/标签/尺寸，明确验证不支持时保留原目标和错误反馈。
8. 验证更新通知、跳过/稍后、损坏 ZIP/SHA-256 拒绝、用户取消、受限解包、替换失败回滚和重启恢复工程；生产更新信任链、代码签名及许可证交付由 owner 放行。

这些人工/设备步骤全部留给 owner，当前本机 PATH 隔离、offscreen、虚拟音频与临时更新夹具均不替代干净系统或生产验收。
