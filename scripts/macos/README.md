# macOS Qt 构建与验证

macOS CI 使用 GitHub 的 `macos-15` Apple Silicon 镜像，构建与 Windows 共享的 C17 核心和 Qt Quick 前端。[GitHub 托管运行器](https://docs.github.com/en/actions/reference/runners/github-hosted-runners)

在装有 Xcode 命令行工具和 Homebrew 的 macOS 终端运行以下命令。

```bash
brew install cmake ninja pkgconf qtbase qtdeclarative glib json-glib pango mlt ffmpeg sdl2-compat
bash scripts/macos/build-and-test.sh
```

脚本从同一 Homebrew 前缀解析 Qt、MLT、FFmpeg 和 C 库，打印依赖版本，检查 MLT 是否注册预览、合成和输出服务，以及 FFmpeg 是否提供导出所需的编码器。构建目录默认为 `build/macos-qt`，也可传入其他目录。

CTest 使用 Qt offscreen 平台和软件渲染，覆盖中文素材导入、联动剪辑、定位、播放、工程重开、MCP 和导出。随后脚本生成带音频的试片及 `formats.room`，用原生 Cocoa 平台打开实际 Qt 窗口并等待预览帧。Cocoa 阶段需要可用的 macOS 图形会话。

Homebrew MLT 使用 SDL2-compat。测试同时设置 SDL2 和 SDL3 的 dummy 音频环境变量。播放测试覆盖音频消费者驱动的时钟和帧交付，实际音频设备需要桌面实测。[Homebrew MLT 配方](https://github.com/Homebrew/homebrew-core/blob/HEAD/Formula/m/mlt.rb) [SDL3 音频驱动](https://wiki.libsdl.org/SDL3/SDL_HINT_AUDIO_DRIVER)

## 发布构建依赖

Homebrew FFmpeg 启用了 GPL 和 libx264／libx265，Homebrew MLT 构建也启用了 GPL 模块。它们用于开发及 CI。沿用 MIT 和 LGPL 分发时，需要独立固定 Qt、MLT 与 FFmpeg 的构建及源码，选择符合该分发路线的编码器和插件，并提供相应许可及对应源码。[Homebrew FFmpeg 配方](https://github.com/Homebrew/homebrew-core/blob/HEAD/Formula/f/ffmpeg.rb) [Homebrew MLT 配方](https://github.com/Homebrew/homebrew-core/blob/HEAD/Formula/m/mlt.rb) [FFmpeg 分发说明](https://ffmpeg.org/legal.html)

CI 还会制作开发验收用的应用包。需要 Xcode 命令行工具、Qt 部署工具和 Python 3。目标目录必须已存在，应用包路径须为空。

```bash
bash scripts/macos/package-qt.sh --development \
  build/macos-qt/editroom_qt.app 'build/Editroom QA.app' "$(brew --prefix mlt)"
```

脚本用 `macdeployqt` 收集 QML 依赖及 Qt 插件，再解析并改写媒体库、MLT 插件和 SDL 的 Mach-O 加载路径。MLT 模块和数据分别在 `Contents/PlugIns/mlt` 和 `Contents/Resources/mlt`。CI 会清除开发库路径，用包内程序执行媒体导出和 Cocoa 播放检查。使用独立构建的 MLT 7.42.0 时，启用 `RELOCATABLE`，并通过 `--macdeployqt` 和 `--library-dir` 指定同一套构建依赖。若 FFmpeg 没有 libx264 或 libx265，macOS 导出会寻找对应的 VideoToolbox 编码器。Main10 仍以设备探测和实际解码结果验收。[Qt macOS 部署说明](https://doc.qt.io/qt-6/macos-deployment.html) [MLT 模块加载实现](https://github.com/mltframework/mlt/blob/v7.42.0/src/framework/mlt_factory.c) [SDL2-compat 动态加载实现](https://github.com/libsdl-org/sdl2-compat/blob/release-2.32.74/src/sdl2_compat.c)

应用包使用本地临时签名。正式分发还需确定依赖构建和许可证材料，在无 Homebrew 的图形环境中验证，再做 Developer ID 签名和公证。
