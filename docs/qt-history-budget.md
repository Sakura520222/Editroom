# Qt 撤销边界与快照预算（2026-12-09）

## 范围与 Swift 对照

本任务只修复 Qt 素材库/剪辑历史边界与 200 步历史，不代表阶段 5 的导出、完整桌面工作流、i18n 或 MCP 补全全部验收。Swift、C/GTK 入口及上游自测不改。

| 操作 | Qt 当前行为 / Swift 锚点 |
| --- | --- |
| 文件、目录及异步目录发现导入 | 不增加 undo，不清除 redo；撤销早期剪辑仍保留后来素材。`EditorModel.importFiles`、`syncFolders` |
| 显式单文件 Locate / 重定位 | 成功后清空两栈；失败保持工程和历史。`EditorModel.relink` |
| 文件夹重定位、自动文件/目录改名 | 不进入历史；恢复快照时以当前库路径、元数据和同 ID 文件夹路径为准。Swift `relinkFolder`、`keepFolders` 本身不清栈，区别于单文件 `relink` |
| 项目内移除素材或目录 | 仍是一条剪辑事务；undo 恢复被移除素材及链接片段，同时合并后来导入项；redo 通过该步骤的 known-ID 集合只删除原先删掉的项。`undo` / `redo` / `restoring` |
| 重读已缩短素材 | 更新库元数据不进入历史，若发生片段裁尾，仅裁尾占一步；undo 恢复旧片段长度但保留新元数据。`reloadMedia` |
| 新剪辑、保存、新建/重开 | 有效新剪辑清 redo；保存不占步；新建/重开清两栈。无效命令不增加一步 |

素材库变化使旧保存 revision 失效，避免“撤销剪辑后仍有新素材却显示已保存”；纯剪辑保存后 undo/redo 回到保存 revision 可恢复 clean 状态。以上为源码锚点与 Qt 自动化对照，不宣称运行了 Swift UI。

上游自测锚点：`SelfTest.swift` 的 `RELINK`（相对路径与同目录批量找回）、`RELOAD`（身份保持、缩短裁尾及一次 undo）、`FOLDERS`（导入/发现/改名/隐藏与删除恢复）、`MEDIA DELETE`（所选项删除、一次 undo 恢复、redo 再删除）。本轮补库历史边界，不将这些 Swift 自测整套在 macOS 实际跑过作为证据；磁盘删除未使用素材的完整 `droppedFromDisk` 行为仍属于目录同步后续 parity，不由本任务的项目内删除测试冒充。

## 内存测量和预算选择

`tests/qt_history.cpp` 的确定性夹具为 10/100/1000 个片段，1/10/100 个素材、2 视频轨与 2 音轨，联动 A/V；素材只有模型元数据，不解码媒体。先分配释放一个深拷贝预热，再同时保留 100 份 `er_project_copy`，使用 Windows `K32GetProcessMemoryInfo` 的 `PrivateUsage` 前后差除以 100。这是进程私有提交量的增量估计，不是逐分配器精确计数，不是工作集，也不包含实际预览/MLT/FFmpeg 缓存。

预算实现 `qt/history.cpp` 按结构体、字符串、指针数组容量及分配开销计费，并计入 redo known-ID 集合；未知 JSON/字幕树按序列化长度乘四加头部计费。C 核心共享的 extra JSON 与字幕来源也按每份历史重复计费，刻意保守；这是预算 charge，不能写成真实物理占用。临时深拷贝、序列化缓冲、当前工程、剪贴板、预览及导出快照不计入历史保留预算，因此并非进程内存硬上限。

实测环境为 Windows 11 x64、Qt 6.12.1、UCRT64 Release，与阶段 4 同机；聚焦运行数据如下。新建模型与保存重开分别测量，重开后 core 的 extra JSON 保留整个原始对象且引用共享，所以 charge 明显大于实际每份深拷贝增量。

| 片段 / 素材 | 新建模型 100 份私有提交增量 | 平均每份 | 新建 charge / 份 | 重开 100 份私有提交增量 | 平均每份 | 重开 charge / 份 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 10 / 1 | 1,216,512 B | 11.88 KiB | 13,735 B | 995,328 B | 9.72 KiB | 89,021 B |
| 100 / 10 | 10,440,704 B | 101.96 KiB | 120,799 B | 10,727,424 B | 104.76 KiB | 787,871 B |
| 1000 / 100 | 107,233,280 B | 1.023 MiB | 1,191,529 B | 107,413,504 B | 1.024 MiB | 7,789,511 B |

小夹具的分配器复用使前后差波动，不能把每份平均值当作绝对大小。选择 **每个工程 undo+redo 合计最多 200 个快照，保留 charge 上限 256 MiB**：新建千片段工程约 1.02 MiB 实测 / 1.14 MiB charge，200 份约 227 MiB charge；重开千片段夹具约 7.43 MiB charge，200 次实际控制器编辑后保留 **34 步、264,843,374 B charge（252.57 MiB）**。该降级是明确取舍：先保守限制未知/字幕 JSON 保留风险，不对共享树做不可靠的去重归因。100 片段夹具的重开 charge 仍允许 200 步。多标签各自独立，非全进程共享额度。

超预算时释放最旧 undo，再释放离当前状态最远的 redo，直到步数及预算都满足；不改变当前工程，不落临时磁盘，不改保存格式。只有单份 charge 已超过 256 MiB 时，该步也不保留，编辑结果仍存在；提交时状态栏提示旧历史因预算释放。测试包含多步压力淘汰、undo/redo 后再计费、分支清 redo、新建清计费，以及单份超预算不留历史的边界。大工程少于 200 步属于明确的内存降级，不宣称永远能保留 200 步。若将来实测大型字幕/扩展工程需长期保留 200 步，再独立评估结构共享或增量历史；当前不引入未经验证的磁盘格式。

## 存储兼容性

`.room` / `.cutplay` 保存器未改：两者都不持久化 undo/redo。新增测试在有历史时保存，undo/redo 检查 dirty，再重开（两栈和 charge 为零）保存，断言整份 JSON 对象完全相同；同时复跑既有 interop / drive / UNC / relative / optional 兼容测试。没有新增文件版本或撤销字段。

## 验证

- 新增 `editroom_qt_history_test`：200 步边界、分支、预算和两种格式；内存数字输出为 `HISTORY_MEMORY`，不设置机器相关 RSS 硬阈值。
- `editroom_qt_media_edit_test`：补导入/redo 混用、目录删除后导入与恢复、失败重定位、重读缩短裁尾及元数据边界；更新原先依赖整份库回滚的断言。
- `editroom_qt_edit_parity_test`：删除旧 `KNOWN DIFFERENCE` 导入可撤销预期，改为 Swift 库保留断言；原六步真实媒体剪辑链仍保留。
- 实现提交 `0d55d43143e224b75dc3242912cb1d82c8cc6b63`，已 push main；最终 UCRT64 Qt/GTK 联合源码构建及 **53/53 CTest 通过，355.18 秒**。历史专项 10.93 秒（含千片段重开后 200 次实际控制器编辑）、素材工作流 7.77 秒、真实编码剪辑链 4.71 秒、MCP 工程 2.26 秒；五类工程兼容全部通过。日志：`build/qt-port-stage1/Testing/Temporary/LastTest.log`。上表取自这次最终全量，不混用聚焦运行数字。
- 压力夹具 2 MiB 未知 JSON 在保存重开后被保守重复计费：45 次编辑只保留 15 步、251,923,905 B charge；单份超预算的 34 MiB JSON 夹具确认编辑结果保留、历史归零。
- 首轮 52/53 中唯一失败为 MCP 导入旧断言“导入后可撤销”，按新边界更新后全量通过；没有降低剪辑、媒体、播放或导出阈值。
- Windows Actions [48236785579](https://github.com/Sakura520222/Editroom/actions/runs/48236785579)：C/GTK job 成功；Qt 窗口集成 1/1 成功，其余 49/50 成功，唯一失败为 `editroom_qt_scrubbing_test` 的 `0xc0000374` 堆损坏，不能标为双 job 全绿。后续提交 `acfef68` 修复 MLT 视频帧所有权，其 [48290816877](https://github.com/Sakura520222/Editroom/actions/runs/48290816877) 两 job 全绿，包含历史专项和额外 200 次启停压力；见 [MLT 生命周期报告](qt-mlt-lifecycle.md)。物理输出设备音画同步、i18n 和 MCP 缺失工具不在本任务验收。

复现命令（MSYS2 UCRT64 仓库根目录）：

```bash
cmake --build build/qt-port-stage1 -j 8
QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software QT_FORCE_STDERR_LOGGING=1 SDL_AUDIODRIVER=dummy \
  ctest --test-dir build/qt-port-stage1 --output-on-failure
QT_QPA_PLATFORM=offscreen QT_FORCE_STDERR_LOGGING=1 SDL_AUDIODRIVER=dummy \
  ctest --test-dir build/qt-port-stage1 -R '^editroom_qt_history_test$' -V
```

Git Bash 调用 MSYS2 时显式将 `C:/msys64/ucrt64/bin` 放在 PATH 首位，设置 `MSYSTEM=UCRT64`；本机编译临时目录设置为 `C:/Users/Firefly/AppData/Local/Temp/opencode`，避免环境继承的 Windows 目录不可写。
