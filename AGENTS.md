# Editroom 项目协作指南

## 项目方向

- 使用中文沟通，项目协作说明使用中文。代码标识符、命令和库名沿用各自的命名惯例。
- 以仓库里的 macOS Swift 版为行为基准，用 C17 重写桌面剪辑器。首发验证目标是 Windows 11 x64，项目模型和媒体逻辑保持可移植，平台相关的文件、窗口和硬件接口留在对应实现中。
- Windows 构建环境使用 MSYS2 UCRT64 和 GCC。CMake + Ninja 管理构建，GTK 4 + Pango 实现桌面界面，MLT C API 管理剪辑、混音和合成，FFmpeg 提供编解码能力。
- 当前仓库仍是 Swift/Xcode 工程，C 版的构建入口尚未建立。新增 C 版功能时保留上游源码和自测，便于对照项目格式和编辑行为。

<!-- CODEGRAPH_START -->
## CodeGraph

仓库根目录存在 `.codegraph/` 时，理解或定位代码前优先使用 CodeGraph，再按需要搜索或直接读文件。

- 优先调用 `codegraph_explore` MCP 工具。查询中写出文件名或符号名，可直接获取带行号的源码及相关调用路径。工具处于延迟加载状态时，按名称查找并加载。
- MCP 工具不可用时，运行 `codegraph explore "符号名或问题"`。
- 根目录没有 `.codegraph/` 时跳过 CodeGraph。是否创建索引由用户决定。
<!-- CODEGRAPH_END -->

## Windows 开发环境

在 **MSYS2 UCRT64** 终端运行 Windows 构建和验证命令。使用 `/ucrt64/bin` 下的工具和对应开发库，保持编译、链接和运行使用同一套依赖。环境所需的检查命令如下。

```bash
echo "$MSYSTEM"
type -a gcc cmake ninja pkg-config melt
pkg-config --modversion gtk4 pango mlt-framework-7 libavformat libavcodec
melt -query consumers
melt -query transitions
```

- `MSYSTEM` 应为 `UCRT64`。MLT 的基本剪辑链路依赖 `avformat`，播放原型可使用 `sdl2_audio`。
- `melt` 启动时会扫描可选插件。遇到 `failed to dlopen`，先核对报错模块及其依赖 DLL，再判断是否影响当前功能。`plus` 模块提供 `affine` 等功能，MSYS2 构建需要 `fftw` 和 `libebur128`。
- MSYS2 的预编译 MLT 和 FFmpeg 可用于本地开发验证。发布版沿用上游 MIT 路线时，应使用独立、可复现的 LGPL 媒体库构建，核对启用的模块和分发材料。参考 [仓库许可证](LICENSE) 和 [FFmpeg 分发说明](https://ffmpeg.org/legal.html)。

## 迁移与验证

- 第一阶段跑通素材导入、双轨剪切、拖动预览、保存重开和 H.264/AAC MP4 导出。编辑状态由项目模型持有，预览和导出从同一份编辑状态生成。保存格式参考上游 `.room` 和 `.cutplay`，迁移时验证跨平台素材路径和相对路径重定位。
- 在 [Swift 项目模型](Editroom/Model/Project.swift)、[播放引擎](Editroom/Engine/PlaybackEngine.swift)、[合成器](Editroom/Engine/TimelineCompositor.swift) 和 [上游自测](Editroom/App/SelfTest.swift) 中核对对应行为。
- 修改播放、剪辑或导出时，使用含音频的素材检查切点、音画同步和实际导出文件。涉及拖动定位或性能时，按功能使用可变帧率、长 GOP 或 4K 素材验证。报告区分编译通过、依赖可用和应用实测结果。
