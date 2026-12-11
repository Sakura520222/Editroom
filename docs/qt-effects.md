# Qt MCP 效果与 Swift 兼容

## 契约

`set_effects` 在未锁定的视频或图片片段上设置 Hue/Saturation、Levels、蒙版和绿/蓝幕；纯色片段只支持蒙版。标题仍通过 `set_title_style` 管理。调用先校验全部嵌套字段并构造候选状态，再一次提交；无变化不添加历史，失败不部分修改。

- Hue/Saturation 保留 Master、Reds、Yellows、Greens、Cyans、Blues、Magentas 七个范围各自的值；范围不区分大小写，未知范围与 Swift 一样回退 Master。范围权重在中心 ±15° 内为 1，到 ±45° 线性减为 0；邻接范围相加后只变换一次。
- `on:false` 只关闭，保留参数；传入空对象重新开启。`false` 或 `{"remove":true}` 移除该效果，不影响其他效果。
- 数值按 `Editroom/MCP/MCPTools.swift` 的范围钳制。Qt 对错误类型、未知字段和非有限数值明确报错，而不是忽略。
- MCP `levels.midtones` 是 0–255 的输入中点位置。`.room` / `.cutplay` 的 `levels.midtones` **是 gamma**，省略时为 1；黑白点部分更新保留 gamma。文件格式未扩展。
- 只改黑白点时，交叉的白点按 Swift 修正为黑点 +1。交叉黑白点且同时传中点会令 Swift 的闭区间构造触发前置条件；Qt 明确拒绝这类输入并保持工程不变，不复刻进程崩溃。
- Windows 无 Apple Voice Isolation 音频单元。任何含 `voice_isolation` 的请求均明确失败，其他效果也不修改；普通降噪不作为等价替代。含该效果的工程仍明确拒绝加载。

例：

```json
{
  "clip_id": "来自 get_project 的片段 ID",
  "hue_saturation": {"range": "reds", "hue": 120},
  "levels": {"black": 16, "white": 240, "midtones": 70},
  "mask": {"width": 0.8, "height": 0.8, "corners": 25, "shadow": 30}
}
```

## 实际渲染

预览、MCP `get_frame` 和导出共用 `csrc/media.c` 的 MLT 图：色键/蒙版后运行 grade，再运行 Hue/Saturation → Levels。调整预生成与 Swift 相同的 32³ LUT，帧上复用既有三线性插值；禁用或中性效果不挂载滤镜，alpha 保留。阴影使用调整后画面的 alpha，不将调整应用到下层画面。

Windows 的 SDR 工程先把 HLG、PQ 和有明确标记的 Apple Log 归入 Rec.709，再使用原有色阶、调色和字幕链。HLG 工程在 16 位 HLG RGBA 图层上应用调色和色阶，在 Rec.2020 线性光中合成字幕、标题、纯色、遮罩、色键、淡变和叠化。最终编码收取有限范围 BT.2020 HLG 10 位图像。片段变换、投影、冻结、不同画幅、旋转源及导出取景仍有明确限制。真实 Swift/Core Image 像素对照待实测。

## 回归入口

```bash
cmake --build build/qt-finish -j 4
ctest --test-dir build/qt-finish --output-on-failure -R 'mcp_effects|fade_test|color_grade|edit_parity|mcp_edits|mcp_images|mcp_export'
```

- `tests/qt_mcp_effects.cpp`：真实 Qt 控制器与 HTTP/stdio MCP、独立范围更新/开关/移除/钳制、多效果单步撤销重做、无变化历史、原子失败、Voice Isolation 拒绝、Swift gamma 文件往返、`.room` / `.cutplay` 重开、Qt 与 MCP 预览像素、实际导出解码像素及保留 440 Hz 音频。
- `tests/fades.c`：HSL 而非 luma 的去饱和、邻接范围相加、gamma 明暗/黑白点、grade → Levels 顺序、禁用/中性不改像素，以及绿/蓝幕叠加 Hue/Saturation/Levels 的预览与实际导出。

本页描述实现与回归覆盖，不将测试入口的存在当成通过结果；实际运行结果记录在收尾报告。
