# Editroom 项目协作指南

## 项目方向

- 使用中文沟通，项目协作说明使用中文。代码标识符、命令和库名沿用各自的命名惯例。
- 以仓库里的 macOS Swift 版为行为基准迁移桌面剪辑器。应用层使用 C++20，负责业务编排、撤销重做、任务调度和生命周期。界面、时间线和交互使用 Qt 6 Quick/QML。
- 保留现有 C17 工程模型、数据结构和剪辑命令。C++ 通过 C ABI 调用核心，并用 RAII 管理资源。MLT 继续负责剪辑、混音和合成，FFmpeg 继续负责编解码。平台相关的文件、窗口和硬件接口留在对应实现中。
- 首发验证目标为 Windows 11 x64，随后用同一套 Qt 界面、C++ 应用层和 C 核心支持 macOS。迁移期间保留 C/GTK 入口、Swift 源码和上游自测作为回归基准。完整验收后，Qt 应用独立替代 Swift 版。

<!-- CODEGRAPH_START -->
## CodeGraph

仓库根目录存在 `.codegraph/` 时，理解或定位代码前优先使用 CodeGraph，再按需要搜索或直接读文件。

- 优先调用 `codegraph_explore` MCP 工具。查询中写出文件名或符号名，可直接获取带行号的源码及相关调用路径。工具处于延迟加载状态时，按名称查找并加载。
- MCP 工具不可用时，运行 `codegraph explore "符号名或问题"`。
- 根目录没有 `.codegraph/` 时跳过 CodeGraph。是否创建索引由用户决定。
<!-- CODEGRAPH_END -->

## Windows 开发环境

在 **MSYS2 UCRT64** 终端使用 GCC/G++ 和 CMake + Ninja 构建。Qt 目标使用 UCRT64 的 Qt 6 Quick 库。构建 C/GTK 基准时检查 GTK 4 和 Pango。编译、链接和运行使用同一套依赖。

```bash
echo "$MSYSTEM"
type -a gcc g++ cmake ninja pkg-config melt
pkg-config --modversion gtk4 pango mlt-framework-7 libavformat libavcodec
melt -query consumers
melt -query transitions
```

- `MSYSTEM` 应为 `UCRT64`。MLT 的基本剪辑链路依赖 `avformat`，播放原型可使用 `sdl2_audio`。
- `melt` 启动时会扫描可选插件。遇到 `failed to dlopen`，先核对报错模块及其依赖 DLL，再判断是否影响当前功能。`plus` 模块提供 `affine` 等功能，MSYS2 构建需要 `fftw` 和 `libebur128`。
- MSYS2 的预编译 MLT 和 FFmpeg 可用于本地开发验证。发布版沿用上游 MIT 路线时，应使用独立、可复现的 LGPL 媒体库构建，核对启用的模块和分发材料。参考 [仓库许可证](LICENSE) 和 [FFmpeg 分发说明](https://ffmpeg.org/legal.html)。
- 在首个 Qt 发行包前核对实际随包分发的 Qt 模块许可证、动态库和插件、许可证文件及对应源码交付要求。用 GitHub Actions 从源码验证构建、测试、打包和发版，并在无开发工具链的 Windows 环境实测发行包。参考 [Qt 模块许可](https://doc.qt.io/qt-6/licensing.html) 和 [Qt Windows 部署](https://doc.qt.io/qt-6/windows-deployment.html)。

## 迁移与验证

- 从独立 Qt 目标可编译启动开始，逐步接入工程读写、剪辑命令、素材导入、双轨剪切、拖动预览、保存重开和实际导出。工程模型持有编辑状态，Qt 界面、预览、导出和 MCP 共用该状态。验证 `.room`、`.cutplay` 和跨平台素材路径，并按[功能对照清单](docs/c-port-parity.md)验收完整上游功能。
- 在 [Swift 项目模型](Editroom/Model/Project.swift)、[播放引擎](Editroom/Engine/PlaybackEngine.swift)、[合成器](Editroom/Engine/TimelineCompositor.swift) 和 [上游自测](Editroom/App/SelfTest.swift) 中核对对应行为。
- 修改播放、剪辑或导出时，使用含音频的素材检查切点、音画同步和实际导出文件。涉及拖动定位或性能时，按功能使用可变帧率、长 GOP 或 4K 素材验证。报告区分编译通过、依赖可用和应用实测结果。
