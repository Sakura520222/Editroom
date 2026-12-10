# Qt MCP 自动剪辑

## 契约与 Swift 基准

`auto_edit` 无参数，等待后台分析和整次剪辑完成后返回当前工程 JSON，并附 `auto_edit_mode`（`build` / `improve`）、`changed` 和 `notes`。有效改变仅提交一个撤销步骤；失败、取消或结果过期不修改工程。通过 HTTP 和 `--mcp` stdio 桥接调用同一个实现。请求期间其他 MCP 查询仍可响应。

行为基准是未修改的 `Editroom/MCP/MCPTools.swift` 的 `auto_edit` → `MagicShow.start(... recipe: .plain)`：

| 分支 | Swift 锚点 | Qt 实现 |
| --- | --- | --- |
| 无视频/照片剪辑 | `AutoPlanner.decide`、`Choreographer.plan` | 分析在线库素材，按拍摄时间/库顺序选择不重叠的好片段；自然节奏或音乐整拍，末尾尽量落在整小节；曝光微调、少量叠化、片尾淡出、链接原声、音乐增益/淡变 |
| 已有视频/照片剪辑 | `LocalImprover.plan` | 保留主画面轨的剪辑身份；移除重叠重复片段、少量弱片段；长镜头取较佳部分并闭合空隙；按现有音乐节拍调整，清理重复标题/超出新结尾的叠层，统一已有 Look 和曝光，调整原声/音乐 |
| 事务 | `MagicShow` 最终提交 | 副本中完成规划，主线程校验后整体提交，UI 与 MCP 共用历史 |

上游工具描述仍写“替换时间线”，但 `MagicShow.start` 的实际代码在已有剪辑时走改善分支；Qt 跟随代码行为。`.plain` 不主动添加标题或 Look，不把旧描述里的 “titled” 变成捏造标题。Windows 不实现 macOS 的多游标动画、自然语言 LocalBrain 配方或 Apple Intelligence，工具不接受这些未实现参数。

## 安全边界与差异

- 后台只持有项目副本、源身份和取消令牌，不在工作线程访问 UI。一次仅运行一个自动剪辑；关闭 MCP 会话/服务释放挂起请求并取消后台任务。
- 提交前核对原编辑器仍存在、文档 token、修订号、无导入进行中、所用源文件身份仍匹配，并校验生成片段。并行编辑、换工程或改源时拒绝旧结果，不覆盖用户新编辑。
- 真实采样/节拍、缓存和 Windows 不提供的 Apple 美学/utility 分数见 [媒体分析](qt-media-analysis.md)。自动剪辑质量因此不能称逐像素或逐决策复刻 Swift。
- 已有反向、冻结帧和变速曲线不按恒速公式缩短其源区间；保留时长/映射，可整体闭合空隙。锁定轨不修改。无变化不占撤销步骤。
- 默认请求最多等待 240 秒；超时不提交结果。大库/超长片需在超时内完成，未实现逐素材进度 UI 或独立 `cancel_auto_edit` 工具。
- 改善不添加库里未使用的素材/歌曲，不启动联网下载或识别语言模型。自然语言配方、Magic 草稿/预演、场景索引、AgentConnect 仍在功能清单中单独标为未完成。

## 回归

`editroom_qt_mcp_auto_edit_test` 使用可重建的真实视频、照片和 120 BPM PCM，覆盖：确定性 plain 规划/改善、整拍与帧对齐、重复去除、锁定、取消、HTTP/stdio、单步撤销重做、保存 `.cutplay` 重读、实际 MP4 像素及音频回读、并发 busy、修订/文档冲突及 MCP 会话取消后的晚完成保护。

```bash
export MLT_REPOSITORY="$(cygpath -am "$PWD/build/qt-finish-media/prefix")/lib/mlt"
export MLT_DATA="$(cygpath -am "$PWD/build/qt-finish-media/prefix")/share/mlt"
ctest --test-dir build/qt-finish -R 'qt_mcp_auto_edit|qt_edit_parity' --output-on-failure
```

本机专项首次通过 8.90 秒；随后修复测试对并发 HTTP 到达顺序的假设，连跑五次通过。工具清单回归从未修改的 Swift 定义读取 44 个名称，Qt 现在全部提供，另保留 `cancel_export`；清单对齐不等于所有平台功能和所有参数组合已验收。
