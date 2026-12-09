# Qt 中英文界面验收（2026-12-09）

## 范围与行为

- 应用支持 `zh_CN` 和 `en_US`。首次使用随系统语言选择中文或英文；设置位于“工具 → 设置”，保存在 `interface/language`，**重启后应用**。不在同一个窗口里混用旧状态消息与新语言。
- `UiLanguage` 在创建控制器及 QML 引擎前安装翻译并设置默认 `QLocale`；QML 的 `uiLanguage` 使用同一语言。数字输入/显示随默认区域设置，不改变工程内数值或 `.room` / `.cutplay` 格式。
- C++ 界面摘要使用 `tr` / `QObject::tr`，QML 使用 `qsTr`。路径、素材名、字体名、语言代码、时间码、协议字段及第三方发布说明不翻译。MCP 协议工具名、schema 和面向 agent 的契约错误仍使用原英文。
- 原始 GError、SDL、文件写入、Whisper 进程与网络诊断写 Qt warning 日志；界面显示翻译后的操作摘要，已知 GIO 错误补充找不到文件、权限、空间、参数、忙碌、取消、超时等可翻译原因。HTTP 状态码仍保留在更新失败摘要中。
- 应用 `.qm` 嵌入 `:/i18n/`，也安装/打包到 `bin/translations/`。优先读外部目录，缺少时读嵌入资源。发行脚本另带 Qt 的 `qtbase_zh_CN.qm` 与 `qtdeclarative_zh_CN.qm`，后者覆盖 Qt Quick Controls 标准按钮；系统无独立 `qtquickcontrols2_zh_CN.qm`，不虚构该文件。

## 目录和维护

`qt/i18n/editroom_zh_CN.ts`、`editroom_en_US.ts` 由 Qt Linguist 维护；`zh_CN.tsv` 是审阅后的中文词汇表。`scripts/update-translations.py` 补全并检查两个目录，拒绝缺失或未完成翻译、占位符/文件过滤器不匹配以及错误的英文复数形式。本次检查每种语言 **697 条**、合计 **1394 条**；后续以检查脚本输出为准。数量只是已抽取条目，不等同所有运行状态都已人工走查。

```bash
# MSYS2 UCRT64；先按仓库构建说明配置好 Qt 和 patched MLT
cmake --build build/qt-finish --target Editroom_lupdate
python scripts/update-translations.py
python scripts/update-translations.py --check
cmake --build build/qt-finish -j 8
QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software SDL_AUDIODRIVER=dummy \
  ctest --test-dir build/qt-finish -R 'translation_catalogs|qt_i18n' --output-on-failure
```

正常构建执行 lrelease 并嵌入 `.qm`；lupdate 是显式维护步骤，正确目标为 `Editroom_lupdate`。Windows CI 在测试前刷新并检查目录，并上传 `windows-i18n-evidence`。

## 视觉与自动化证据

`tests/qt_i18n_probe.cpp` 在同一真实 QML 窗口中分别以 **1280×800、860×560** 验证主界面、设置、导出、导出队列、字幕、序列、更新、实色/标题属性页和文件打开失败。检查语言持久化与重启读取、初始状态和设置标题翻译、无换行文字的横向溢出，以及属性页的裁剪、滚动条可见/可交互/不覆盖表单、切页回顶部、页底可达。每种语言当前 **36 个截图状态**，清单及结果见 `build/qt-finish/i18n-evidence/{zh_CN,en_US}.json`；以 JSON 的截图清单为准，不把目录中早期留存图片计入本轮。

属性弹窗保留既有深色样式，挂到 `Overlay.overlay`，按整个窗口而非编辑工作区限制高度；小窗口有清晰分隔线、始终可见的溢出滚动条和上下方向提示。不使用会遮挡输入框的渐隐。已查看最终小窗口中文效果页底部及英文标题样式页截图；自动截图不是鼠标、键盘和系统对话框实测的替代。

验证版本边界：

- 最新错误摘要与第一版滚动断言的全量回归：**56/56，460.90 秒**，`build/qt-i18n-final-tests.log`。
- 增加滚动方向提示、去掉渐隐并修正弹窗高度后：**6/6，24.33 秒**，`build/qt-i18n-layout-tests.log`。覆盖两个语言探针、目录检查、窗口冒烟、更新与格式验证；这不是改动后的完整 56 项回归。
- 同一最终布局再加底层诊断不泄露的中英文断言后：**56/56，457.77 秒**，`build/qt-i18n-accept-tests.log`。之后的语音语言状态修复另行验证，不能把此日志算作其回归。
- 最终 i18n 及语音状态修复（含未知语言零退出码）：**58/58，469.79 秒**，`build/qt-i18n-speech-tests.log`；配置/构建日志分别为 `build/qt-i18n-speech-configure.log`、`build/qt-i18n-speech-build.log`。其中真实 `editroom_qt_transcription_test` 为 2.36 秒、`editroom_qt_mcp_transcription_test` 为 6.52 秒；后者验证中文摘要不会改变 `unsupported_language` 协议状态。此前未配置真实语音参数的 56 项不包含这两项。
- 后续任何测试和远端 Actions 结果应补充实际日志/链接，不能沿用仅覆盖 `acfef68` 的旧 Actions 声称本提交已远端验收。
- i18n 提交 `9b96312` 的 [Actions 48322667905](https://github.com/Sakura520222/Editroom/actions/runs/48322667905) 在翻译检查步骤失败：697 条/语言的 lupdate 检查已找到全部条目，但 Python 以 CP1252 输出中文时触发 `UnicodeEncodeError`，尚未进入 Qt 构建/测试。检查脚本现显式使用 UTF-8 标准输出，并用 `PYTHONIOENCODING=cp1252` 复现环境验证；修复后的远端结果另记。
- UTF-8 修复提交 `4659788` 的 [Actions 48325410018](https://github.com/Sakura520222/Editroom/actions/runs/48325410018) 两个 job 均为 success：C/GTK **24/24，49.52 秒**；Qt 集成 **1/1，15.43 秒**，其余 **53/53，363.80 秒**；另跑 200 次启停压力 **1/1，83.60 秒**。日志保存在 `build/qt-i18n-actions-48325410018.log`。远端没有配置本机真实 Whisper 的两项可选测试，也不覆盖后续未提交的媒体分析改动。

真实语音回归的可选配置（文件为本机既有测试材料，不随发行包分发）：

```bash
cmake -S . -B build/qt-finish \
  -DER_TEST_WHISPER_CLI="$PWD/build/whisper-fixture/whisper-b5907/Release/whisper-cli.exe" \
  -DER_TEST_WHISPER_MODEL="$PWD/build/whisper-fixture/ggml-tiny.en-q5_1.bin" \
  -DER_TEST_SPEECH_FIXTURE="$PWD/build/whisper-fixture/延时英语.mp4"
cmake --build build/qt-finish -j 8
QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software SDL_AUDIODRIVER=dummy \
  ctest --test-dir build/qt-finish --output-on-failure
```

运行前使用与应用相同的 patched MLT `PATH`、`MLT_REPOSITORY` 和 `MLT_DATA`。本机 58 项包括 C/GTK 基准及可选真实语音；CI 的独立 C/GTK 与 Qt job 数量不同，不把它们混计。

## 字符串与错误路径审计

- 审计 `qt/*.cpp` 中 `setStatus`、`m_status`、`error->message`、`errorString()`、`SDL_GetError()` 和错误消息助手的来源；底层诊断只在日志或面向 agent 的 MCP 回复中保留。编辑、工程读写/恢复、素材导入/修复、预览、音频设备、导出、更新和 Whisper 的用户提示使用翻译摘要。
- 审计 `qt/qml/*.qml` 的 `text`、`title`、`placeholderText`、`ToolTip.text` 等静态字符串。保留的原文是符号按钮、路径、素材/轨道名称、语言本名、`auto`/`en`/`zh` 等识别器代码和时间码，不把这些协议值翻译后传回后端。
- Whisper 的 `unsupported_language` 必须由原始进程诊断分类后保存为独立状态，不能再从中文或英文界面摘要反推。对于“未知语言打印 usage 但返回 0”的 whisper.cpp 版本也按失败处理；不将它误报为识别完成或吞成一般失败。
- MCP schema、工具名和协议返回结构不随 UI 语言改变；MCP 中复用界面服务的说明文字可能翻译，不依赖这些说明文字判断机器状态。

## 仍需 owner 实机验收

- Windows 系统文件/颜色对话框、Explorer 文件关联与前台激活，以及真实屏幕缩放/DPI、多显示器和屏幕阅读器。
- 真正通过 UI 改语言、退出再开；失败路径中的长路径、权限/空间不足与真实网络断开。自动化已检查目录和代表性状态，不宣称每条错误分支都人工触发过。
- 干净 Windows 的便携包/安装包及 Qt 系统翻译加载。当前打包脚本包含翻译文件，不等同产物和干净系统已验收。
- 物理设备音画同步与 4K60 实时性能不属于 i18n 验收。
