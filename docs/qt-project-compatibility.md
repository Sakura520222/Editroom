# 阶段 2 工程兼容验收（2026-12-08）

**范围更新（2026-12-09）**：macOS 构建、parity、书签及 runner 容量工作按 owner 决定移出范围；下文保留历史事实，不再继续 macOS 侧验证。Swift 源码仍为 Windows 行为基准，文件格式不变。

## 样本与证据边界

当前未取得可确认由 Swift GUI 保存的真实用户工程，也没有本机 Swift 编译器。`tests/project_compatibility.py` 的 `.cutplay`（旧字段集合）和 `.room`（丰富字段集合）均为**构造夹具**，不冒充应用产物。两个后缀共用 `SavedDocument.version = 1`，不引入新格式。

`tests/qt_project_roundtrip.cpp` 实际调用 `EditorController::openProject` / `saveProject`，经 C ABI 读写；Python 只负责构造输入和逐字段断言。`tests/swift_project_reference.py` 从未修改的 Swift 基准抽取存储声明、嵌套类型、默认值及自定义解码器，使用 Foundation `JSONDecoder` / `JSONEncoder`；不重新实现 Codable 规则，也不把 C 自写自读算作 Swift 互通。参考程序不包含 Swift UI、媒体重定位或安全书签解析，因此只证明存储层兼容。

## 字段矩阵

以下“Qt 通过”指本机 5/5 CTest（7.17 秒）；“Swift 通过”指提交 `e2df731` 在 Intel macOS [互读 job](https://github.com/Sakura520222/Editroom/actions/runs/48084731284/job/147542037118) 中实际编译并执行 Foundation 参考程序，两种后缀均完成逐字段比较。项目测试合计 6/6 通过（53.76 秒），其中 Swift 参考测试 17.04 秒；不是仅生成源码或由 Qt 成功推断。

| 字段 | 构造覆盖与断言 | Qt 结果 | Swift 参考 |
| --- | --- | --- | --- |
| `version`、`width/height/fps/settingsLocked/hdr` | 版本 1、1920×1080/30、锁定/HDR 存在及省略 | 通过 | 通过 |
| `videoTracks/audioTracks` | UUID、kind；省略默认项，增益、solo、locked、duckUnder、duckDB；默认 duckDB=-12 | 通过 | 通过 |
| `clips` 基础 | UUID、trackID、kind、start/duration/sourceStart/speed/gainDB、淡变与曲线 | 通过 | 通过 |
| `color/text` | RGBA、Unicode 标题、字体、字重、字号、位置；非标题片段附加文字保留 | 通过 | 通过 |
| `grade`、`transform`、`mask` | 稀疏调色默认补齐、缩放/位移、inOut 时间点与缓动、圆角旋转羽化反选/阴影 | 通过 | 通过 |
| `assets` | UUID、路径、name/kind/duration/width/height/fps/hasAudio | 通过 | 通过 |
| `bookmark/playablePath` | Base64 Data 原样保留、离线转换路径保留；省略不凭空创建 | 通过 | 通过；不验证书签有效性 |
| `exportName/exportDir/inPoint/outPoint/markers` | 中文名称、绝对目录、区间、标记 UUID/名称/颜色/时间 | 通过 | 通过 |
| `magicHistory` | text/tab/date（Foundation 默认参考日期秒数） | 通过 | 通过 |
| `captions/captionFixes` | 样式默认值；UUID 字典使用 Codable 的交错键值数组，不误写 JSON 对象 | 通过 | 通过 |
| `folders/hiddenMedia` | UUID、离线目录、Data 书签、隐藏子路径 | 通过 | 通过 |
| 其余效果与历史字段 | 既有专项回归保留；本轮未宣称覆盖全部可选字段组合 | 待真实样本补全 | 待补全 |

比较规则：Qt 路径校验每个输入字段并允许序列化器补默认字段；保存后再次打开保存，确认稳定。Swift 存在时先对构造输入做 Foundation 解码/编码，再经 Qt → Foundation，比较所有 Swift 默认展开后的基准字段；另独立解码 Qt 直接保存的文件。禁止仅比较“进程退出 0”。

## 自动化重定位矩阵

| CTest | 输入和验证 | 不包含的验证 |
| --- | --- | --- |
| `editroom_project_drive` | 离线 `Z:/...` + `relativePath` 回退本地 Unicode 文件；保存 `.cutplay`、再开 `.room`；目标消失后保留原离线路径 | 真实第二物理卷读写、跨卷另存 |
| `editroom_project_unc` | 离线 `//editroom-offline.invalid/share/...` + 相对回退，同上 | SMB 连接、凭据、服务器权限与监控 |
| `editroom_project_relative` | `path` 自身为相对路径，无 `relativePath`；解析到工程目录并保存重开 | macOS 书签重定位 |
| `editroom_project_optional` | 不存在的相对路径，缺 bookmark/playablePath/HDR/标记等可选项；默认轨道值、保留离线路径 | 所有字段任意删除；Swift 非可选字段不能随意省略 |

路径用短占位字节文件，只验证路径解析，不代表媒体解码通过。真实音视频另由既有集成测试承担。

## 命令与远端状态

```bash
cmake --build build/qt-port-stage1 --target editroom_qt_project_roundtrip
ctest --test-dir build/qt-port-stage1 -R '^editroom_project_' --output-on-failure
```

Qt 测试需要 Python 3，Windows CI 显式安装 UCRT64 Python。检测到 `swiftc` 才注册 `editroom_project_swift_reference`；macOS 独立互读 job 显式传入 `xcrun --find swiftc`，避免静默跳过。

- 首次 Windows Actions 已成功：[48072016896](https://github.com/Sakura520222/Editroom/actions/runs/48072016896)，提交 `1a85f7777583b0b47e4f0baff085c8b281a1ce17`，C/GTK 与 Qt 两 job 均绿。
- 首次 Apple Silicon Actions [48072016497](https://github.com/Sakura520222/Editroom/actions/runs/48072016497) 未开始构建：注释为 `The job was not acquired by Runner of type hosted even after multiple attempts`，并提示 arm64 runner 容量不足。不是编译失败，也不是 macOS 验收通过。
- 阶段 2 提交 `4fb89f59ac619b30dd2503b3c21c826b90e6ec17` 已 push 至 `origin/main`；Windows Actions [48077848914](https://github.com/Sakura520222/Editroom/actions/runs/48077848914) **全绿**，C/GTK job 3 分 38 秒，Qt job 6 分 13 秒。Qt 独立集成测试 1/1 与其余 46/46 均通过，包含本轮新增 5 项。
- 同一提交本机 UCRT64 Qt/GTK 联合增量构建通过，完整 **49/49 CTest 通过，174.60 秒**（offscreen/software；未配置可选真实 Whisper，不含 Swift）；日志为 `build/qt-port-stage1/Testing/Temporary/LastTest.log`。
- 修复提交 `d38b9e2dfa40a76a72bc8dd89a76c8a9bca2693d` 已 push；Windows Actions [48081309459](https://github.com/Sakura520222/Editroom/actions/runs/48081309459) 再次全绿，C/GTK 3 分 29 秒、Qt 5 分 15 秒。
- SDK 修复提交 `e2df7314293b61a708a3a4e4c7509861fecfb5f3` 已 push；Windows Actions [48084731260](https://github.com/Sakura520222/Editroom/actions/runs/48084731260) 全绿，C/GTK 3 分 31 秒、Qt 7 分 44 秒。
- macOS [48077847128](https://github.com/Sakura520222/Editroom/actions/runs/48077847128) 的 Intel 互读任务在配置时未找到拆分的 Qt QML（尚未执行 Swift），补入 `QT_ADDITIONAL_PACKAGES_PREFIX_PATH` 并优先使用 Homebrew 合并前缀；Apple Silicon 再次未取得 runner。
- macOS [48081309298](https://github.com/Sakura520222/Editroom/actions/runs/48081309298/job/147529797735) 已完成 Qt 编译及普通工程互读/四类路径 **5/5 通过**；第六项 Swift 参考编译报 `unable to load standard library for target 'x86_64-apple-macosx15.0'`，不计为 Swift 格式验证通过。
- 提交 `e2df731` 从 `xcrun --sdk macosx --show-sdk-path` 显式传入 SDK 后，macOS [Intel 互读 job 147542037118](https://github.com/Sakura520222/Editroom/actions/runs/48084731284/job/147542037118) **成功**（8 分 15 秒）：Xcode 16.4、macOS 15.5 SDK、Apple Swift 6.1.2，真实编译参考程序并执行两种后缀的 Foundation 编解码和字段断言，**6/6 CTest，53.76 秒**。日志明确输出两行 `PASS constructed .cutplay/.room: ... Swift -> Qt -> Swift and Qt -> Swift`；本机保留下载日志 `build/swift-ci-passed.log`。
- 同一 macOS run 的 Apple Silicon job 147542037880 等待 15 分 1 秒后 `cancelled`，没有任何构建步骤；整个 run 因此为 failure，**不能写为 macOS 全绿**。按协调者确认保留为“待 runner 容量”，不反复重试或启用付费 runner；完整 arm64 构建/部署验证仍未完成。

真实 Swift GUI 产物、全可选字段组合、macOS 实际书签、真实跨卷及 SMB、干净系统和正式发行仍为遗留风险；不扩大本轮勾选范围。
