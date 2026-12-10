# Windows Qt 终点批次收尾报告

日期：2026-12-10。范围为 Windows 11 x64；macOS Qt 已按 owner 决定移出本批，Swift 与 GTK 代码/入口仍保留。

## 当前结论

`analyze_media`、`set_effects`、`auto_edit` 已实现并推送；Qt 公布上游 44 个 MCP 工具，额外保留 `cancel_export`。Windows 新构建和便携包默认指向 Qt。**这不是“全部 Swift 功能等价”或正式发行放行**：GitHub Actions 当前拒绝触发，干净 Windows、物理音画同步与下列功能缺口未验收。发行构建、包校验结果将在本批结束时写入本页，不用历史包或旧 CI 绿灯充数。

## 实现与提交

| 提交 | 内容 | 本批直接证据 |
| --- | --- | --- |
| `70856f3` | 真实媒体分析、节拍、BSD 人脸检测、只读后台 MCP 与缓存 | 分析专项各 20 次，共 60/60；`build/qt-analysis-final-repeat-tests.log` |
| `5ba514d` | MCP 效果、Hue/Saturation、Levels gamma、原子校验和共享渲染 | 7/7 相邻媒体回归；`build/qt-effects-neighbor-test.log` |
| `bab1d58` | plain 自动规划/已有剪辑改善、单步提交、冲突与取消 | 专项五次通过；聚焦 MCP/分析/Whisper 13/13，`build/qt-auto-edit-repeat.log`、`build/qt-auto-edit-final-neighbors.log` |
| `7805a7d` | 更新通用 MCP 离线工具显隐断言 | 独立发行全量 63/63 与 200 次启停通过，见下文 |
| `415f3b5` | Windows Qt 默认入口、独立 libtiff、许可证/源码材料与发行/验收脚本 | 联合编译、默认入口原生窗口启动、第一轮双包及最终 ZIP 复验通过 |
| `a2e8f9f` | 固定翻译文件行尾，兼容 Windows Git/MSYS2 Git 的干净工作树检查 | 第一轮四个 ZIP 与对应源码全部通过哈希/CRC 检查 |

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
| 长 GOP/4K | 条码帧、代理拖动、双轨切点、解码内容同步、导出回读 | 4K60 实时未达标；实际屏幕呈现/物理音频时钟不可由内容同步代替 |
| 颜色/HDR | SDR 调色和效果；有限同画幅正常速度 HLG 硬切/覆盖，硬件能力探测 | 完整 HDR 合成、混合色彩、Log 时间线链、原生 HDR 预览、字幕/效果/变速 HDR |
| 字幕/分析 | 外部 Whisper、改词、缓存、MCP 词级查询、真实人脸/节拍 | 自动/多语言准确度、场景索引；Windows 无 Apple 美学/utility 与 Voice Isolation |
| MCP/Magic | 44 工具名 + `cancel_export`，HTTP/stdio、共享历史、plain auto_edit | 完整参数组合、Magic 自然语言/provider、AgentConnect、草稿预演/多游标，不宣称已迁移 |
| UI/平台/发行 | Qt 窗口、双语、标签/恢复、拖放、可选打开方式脚本、共享库便携布局 | 原生文件/颜色对话框、多屏/DPI、辅助功能、Explorer 实机、签名、生产更新信任链与干净系统 |

旧的 [阶段 4 报告](qt-stage4-long-gop.md) 中内容正确性与性能明确分开。历史同步最大偏差 0.094/0.063 ms 是解码内容测量，不是实际 seek → play 输出时钟认证。

本次发行库重新测得 4K60 H.264 原始/代理播放约 8.83/18.44 fps，HEVC 约 7.56/15.81 fps；双轨约 3.66 fps、时间线速率 0.40–0.41 倍。H.264/HEVC 松手精确帧约 670/796 ms，画面身份与解码内容同步断言通过，**实时性能仍明确不合格**。本次指标在 `build/qt-final-release/stage4-{sd,uhd}/metrics.json`，SDL dummy/offscreen，不作硬件性能排行。

## 本地发行构建和产物

发行媒体：`build/windows-pipeline-hdr-deps/prefix`；应用：`build/qt-final-release`，`ER_WINDOWS_RELEASE=ON`、Qt/GTK 联合、Release 优化。FFmpeg 9.1、MLT 7.42.0（最小 SDL2 所有权补丁）、Kvazaar 2.3.2；libtiff 4.7.2 独立关闭 JBIG，避免系统 GdkPixbuf 间接引入 GPL JBIG-KIT。Qt Base `6.12.1-2`、Declarative/Translations `6.12.1-1`，实际依赖版本以包内 TSV 为准。

构建已通过；完整发行 **CTest 63/63 通过（437.13 秒）**，另做 **200 次播放/停止压力测试通过（86.15 秒）**。首轮 61/63 中两个通用 MCP 夹具的工具数量断言仍为 29、未包含新增 `set_effects`，更新为 30 并明确断言 `auto_edit` 在无后台通道的夹具隐藏后重跑全量。最终包验收执行中，不能在完成前写作通过。日志入口：

- `build/qt-final-release-configure.log`、`build/qt-final-release-build.log`、`build/qt-final-release-ctest2.log`、`build/qt-final-release-stress200.log`；首轮 `build/qt-final-release-ctest.log` 保留失败记录。
- `build/qt-final-media-build2.log`（FFmpeg 已重建；之后 libtiff 原站失败，由独立脚本补完）、`build/qt-final-tiff-build2.log`、`build/qt-final-mlt-build.log`。
- Windows 默认入口新目录 `build/qt-default-entry` 未显式传前端参数，缓存为 Qt ON、GTK OFF；应用编译及原生 Windows 平台 `--smoke-test` 通过，日志 `build/qt-default-entry-build2.log`、`build/qt-default-entry-smoke2.log`；`cmake --install` 的应用与翻译落位已通过。安装目标不是完整 DLL 部署，发行仍用打包脚本。首轮误将审查用 Qt 源码解压到仓库 `build/`，Qt 递归扫描碰到上游故意无效的测试 QML 而失败；已移到批准的临时目录，打包也固定在仓库外临时目录收集通知，未更改应用 QML 或跳过扫描。

待生成的本地候选放在 `build/qt-final-dist/qt` 与 `build/qt-final-dist/gtk`。本页末次更新必须列出实际文件名、SHA-256 和最终 ZIP 验证日志，不引用旧主题的产物。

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
```

`ER_TEST_FIXTURE_FFMPEG` 只用系统开发 FFmpeg 的 GPL 编码器合成 H.264/HEVC B 帧/长 GOP 夹具，不部署、不链接到应用。所有实际应用、导出和便携检查仍使用独立发行库。可选真实 Whisper 三个配置项见 [Windows 构建说明](../scripts/windows/README.md)，CLI/模型不进入发行包。

## CI 和 GitHub Release

本批手动 `gh workflow run windows-ci.yml --ref main` 返回 **HTTP 422: Actions has been disabled for this repository**，push 也未产生本次 run。已报告协调者，未改仓库设置。以下仅是历史绿灯，不是 `70856f3` / `5ba514d` / `bab1d58` 或发行材料提交的证据：

`windows-release.yml` 手动触发也返回相同 422。只读 API 同时显示 repository actions permissions `enabled=true`、两份 workflow `state=active`，因此不能推断只需打开某个 workflow 开关；owner 需检查账号/仓库/平台侧限制。没有创建 tag 或 GitHub Release。

- [48328923757](https://github.com/Sakura520222/Editroom/actions/runs/48328923757)，SHA `f3a0b37165a9d6ddeb4ca83631ff8541a110da54`，Windows C/GTK 与 Qt 双 job 通过。

tag `v*` 触发工作流已具备双前端构建、完整 CTest、200 次启停、便携测试、最终 ZIP 复验、源码归档、SHA-256 和 draft Release 附件；仅通过 `actionlint` 不能当作工作流运行成功。未获得本次双 job 与 Release 证据前不发布正式版；恢复 Actions 后由 owner 选择版本 tag 并运行，不能用手工上传本地 ZIP 冒充远端构建产物。

## 许可证、源码与入口

- 许可证专文：[windows-licenses.md](windows-licenses.md)；包内 `licenses/README.md`、`msys2-runtime-packages.tsv`、各许可原文。
- 对应源码 ZIP：应用提交源码、Qt 对应上游/配方/补丁、其余 MSYS2 运行依赖源包、FFmpeg/MLT/Kvazaar/libtiff/NVENC/AMF 固定源码与配置、MLT 补丁、BSD 人脸检测器。Qt 上游 tar 与 `.SRCINFO` 核对；其他归档哈希记录本次身份，不宣称逐位重现所有依赖。
- Qt 启动：根目录 `Editroom.cmd` → `bin/editroom_qt.exe`；命令行/MCP 可直接用 EXE。GTK 参考包保留 `bin/editroom.exe`；Swift 的 Xcode scheme、release/publish 脚本与代码未替换。
- 开始菜单采用便携包的显式 `editroom-shortcut.ps1`，当前用户快捷方式直接指向 Qt；不自动注册、不需管理员、拒绝覆盖别的安装，`-Remove` 可撤销。临时目录的创建/幂等/冲突/WhatIf/删除测试通过，真实开始菜单/Explorer 点击仍由 owner 实测；本批不提供 MSI。
- 运行 ZIP 附 `BUILD-REVISION.txt` 与文件级 `FILE-SHA256SUMS.txt`；同次运行/源码四个 ZIP 的 SHA-256 汇总独立保存。
- Qt 翻译目录的 MSYS2 许可元数据与上游默认 `licenseRule.json` 不同，二者和对应源码均原样附上；owner 正式发布前必须复核，不把翻译许可差异伪装成已解决的 LGPL 结论。

## owner：干净 Windows 11 x64 验收步骤（尚未执行）

1. 在无 MSYS2、Qt SDK、FFmpeg、GCC、Whisper 的新 Windows 11 x64 VM 或实机记录 OS、GPU/驱动、音频设备、显示缩放。仅下载本次运行 ZIP、对应源码与清单；用 `Get-FileHash -Algorithm SHA256` 核对。Windows N 单独验证 Media Feature Pack 缺失时的提示及安装后行为。
2. 解压到含中文和空格的用户可写目录，双击 `Editroom.cmd`。确认 Qt Windows 平台插件、QML 和中英翻译可用；不修改系统 PATH、不复制开发机 DLL、不关闭 SmartScreen。移动整个目录到另一位置后再次启动。
3. 通过系统文件对话框及 Explorer 拖放导入真实含音频 H.264/HEVC/VFR/长 GOP/4K 素材；双轨切分、首尾修剪、跨轨移动、撤销重做；系统颜色对话框、100/150/200% DPI、多显示器、键盘焦点和辅助功能逐项记录。
4. 保存 `.room` 与 `.cutplay`，退出重开；复制工程及素材到新目录/真实跨卷、测试离线提示和重定位。使用可选 `editroom-open-with.ps1` 添加当前用户打开方式，再从 Explorer 打开、验证激活/转发并用 `-Unregister` 移除；不抢占系统默认关联。
5. 开启 MCP，以真实客户端调用导入、效果、分析、auto_edit、历史和导出；在后台分析期间编辑/换工程/取消，确认不覆盖新编辑。外部 Whisper 另测未配置、配置后转写和字幕改词，不将模型纳入包。
6. 用物理扬声器/耳机检查快速 seek → play、暂停恢复、循环、反复启停、变速、切点、双轨混音与长片漂移，采样实际输出时钟和呈现，不只看播放头。记录 4K60 实际帧率/掉帧，未达标不得写实时通过。
7. 实际导出 MP4 H.264、HEVC、WAV、LUFS、范围及竖/方画幅，用独立播放器/探测器回读音画；硬件 HLG 只在支持设备检查 Main10/标签/尺寸，明确验证不支持时保留原目标和错误反馈。
8. 验证更新通知、跳过/稍后、损坏 ZIP/SHA-256 拒绝、用户取消、受限解包、替换失败回滚和重启恢复工程；生产更新信任链、代码签名及许可证交付由 owner 放行。

这些人工/设备步骤全部留给 owner，当前本机 PATH 隔离、offscreen、虚拟音频与临时更新夹具均不替代干净系统或生产验收。
