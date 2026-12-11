# Windows 构建与发版

Windows 新构建默认启用 Qt 主应用、关闭 GTK。普通开发可使用 MSYS2 UCRT64 的媒体开发包及本仓库补丁 MLT；发行必须使用下文的独立依赖构建。`Windows Qt and C reference build` 分别构建 Qt 与显式启用的 C/GTK 基准并执行 CTest。

## Qt 6 构建与测试

Qt Quick 前端使用同一个 C17 核心。UCRT64 的 `mingw-w64-ucrt-x86_64-qt6-base` 提供 Qt Test 和 Windows 平台插件，`mingw-w64-ucrt-x86_64-qt6-declarative` 提供 Qt Quick、Qt Quick Controls 和 QML。Qt 构建还使用 `pango`、`json-glib`、`gdk-pixbuf2`、`mlt`、`ffmpeg`、`fftw` 和 `libebur128` 的 UCRT64 包。其中 `gdk-pixbuf2` 用于 MLT 的图片素材链路，`mingw-w64-ucrt-x86_64-sdl2-compat` 为拖动试听提供 `SDL2::SDL2`。[MSYS2 Qt 6 基础包](https://packages.msys2.org/packages/mingw-w64-ucrt-x86_64-qt6-base) [MSYS2 Qt Declarative](https://packages.msys2.org/packages/mingw-w64-ucrt-x86_64-qt6-declarative)

Qt 的 Windows 更新安装夹具测试使用 UCRT64 的 `libarchive` 包，解包、替换、启动与回滚均在测试自建的临时目录内执行。Windows 应用的运行时依赖以打包脚本生成的 DLL 清单为准。

Windows Qt 构建另外需要 `mingw-w64-ucrt-x86_64-cppwinrt` 头文件。素材场景索引使用系统自带的 Windows ML 和随包模型。[模型来源与覆盖范围](../../Vendor/yolox/README.editroom.md)

```bash
cmake -S . -B build/qt -G Ninja -DCMAKE_BUILD_TYPE=Release -DER_BUILD_QT=ON -DER_BUILD_GTK=OFF
cmake --build build/qt
QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software \
    ctest --test-dir build/qt --no-tests=error --output-on-failure
```

可选的离线转写测试需要本机 `whisper-cli`、`ggml-tiny.en-q5_1.bin` 和带延时的英语音轨夹具。可用 [夹具脚本](../../tests/make-speech-fixture.ps1) 生成 MP4，并在配置时将三个绝对路径依次传给 `ER_TEST_WHISPER_CLI`、`ER_TEST_WHISPER_MODEL` 和 `ER_TEST_SPEECH_FIXTURE`。正常打包不携带识别程序或模型。[whisper.cpp b5907](https://github.com/ggml-org/whisper.cpp/releases/tag/b5907) [Whisper 模型](https://huggingface.co/ggerganov/whisper.cpp)

在 UCRT64 中可用部署工具扫描项目的 QML 源目录，审查 Qt DLL、插件和 QML 模块清单。

```bash
windeployqt6 --qtpaths "$(cygpath -am /ucrt64/bin/qtpaths6.exe)" --release \
    --no-patchqt --no-translations --no-system-dxc-compiler --dry-run --list mapping \
    --qmldir qt/qml \
    build/qt/editroom_qt.exe
```

打包时需要核对应用、Qt 插件和 MLT 模块的完整 DLL 依赖树。实测 UCRT64 Qt 6.12.1 的部署工具省略了 `libgcc_s_seh-1.dll`、`libstdc++-6.dll` 和 `libwinpthread-1.dll`。补齐后，Qt Quick 探测程序从含中文和空格的目录加载 `platforms/qwindows.dll`，在仅含 Windows 系统目录的 `PATH` 下成功创建包含 Qt Quick Controls、Layouts 和 Dialogs 的 QML 窗口。应用包验证也要清除 `QT_PLUGIN_PATH`、`QT_QPA_PLATFORM_PLUGIN_PATH` 和 `QML_IMPORT_PATH`，通过原生 Windows 平台插件实际启动。[Qt Windows 部署说明](https://doc.qt.io/qt-6/windows-deployment.html)

Qt 便携包使用可替换的共享 DLL。发版附上 LGPLv3 和适用的第三方许可证文本，按最终分发的 DLL、插件及版本附上对应源码与构建材料；不能复用旧版本审查结论。打包从实际部署文件的包归属生成清单，并校验对应 Qt 上游源码 tar 的 SHA-256。当前版本与审查入口见 [Windows 许可证](../../docs/windows-licenses.md)。[Qt 许可说明](https://doc.qt.io/qt-6/licensing.html) [Qt LGPL 分发义务](https://www.qt.io/development/open-source-lgpl-obligations)

构建下文的发版媒体依赖并设置 `PATH` 与 `PKG_CONFIG_PATH` 后，可以在同一 UCRT64 环境生成本地 Qt 便携包。打包会验证 Qt 项目导入、编辑、代理拖动与精确松手、播放、变速曲线保音高、导出及原生窗口启动。试听测试会比对实际导出的 WAV 混音，并用 SDL 磁盘音频后端回读双声道输出。测试程序只在打包验证时使用。产物附带 Qt 和媒体源码。

```bash
cmake -S . -B build/qt-release -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DER_BUILD_QT=ON -DER_BUILD_GTK=OFF -DER_WINDOWS_RELEASE=ON
cmake --build build/qt-release
QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software \
    ctest --test-dir build/qt-release --no-tests=error --output-on-failure
bash scripts/windows/package-windows.sh build/qt-release build/windows-deps dist-qt local qt
```

最终 ZIP 可用 PowerShell 7 的 `scripts/windows/verify-qt-archive.ps1` 从全新目录复验。脚本核对清单和 EXE 哈希，在系统 `PATH` 下运行格式检查、实际窗口播放、效果/分析/自动剪辑，再用最终 ZIP 验证临时更新。目录已存在时拒绝覆盖。可同时传入 `-SpeechCli`、`-SpeechModel`、`-SpeechFixture`，使用构建目录的语音验收程序验证 MCP 字幕；如验收程序来自启用了语音测试的另一个同源构建，可用 `-SpeechTestRunner` 指定。这些外部文件不进入发行包。本机系统 PATH 隔离验证不等同于干净 Windows 系统验收。

```powershell
pwsh -File scripts/windows/verify-qt-archive.ps1 `
    -Archive dist-qt/Editroom-local-windows-qt-x64.zip `
    -BuildDirectory build/qt-release -OutputDirectory build/qt-archive-verify
```

已解压的 Qt 便携版可以在 PowerShell 运行根目录的 `editroom-open-with.ps1`，将 Editroom 加入当前账户的 `.room` 和 `.cutplay`「打开方式」。使用 `-Unregister` 移除该便携目录的注册。也可直接把工程路径传给 `bin/editroom_qt.exe`。运行中的同一工作区接收再次打开的文件。[Windows 打开方式文档](https://learn.microsoft.com/en-us/windows/win32/shell/how-to-include-an-application-on-the-open-with-dialog-box)

## 4K60 双轨诊断

使用已经构建的发版媒体依赖。诊断生成双视频、双音轨工程，保存预览和 `metrics.json`，并检查同画幅导出的解码结果。此目标可选，常规 CTest 和便携包不包含它。

```bash
prefix="$PWD/build/windows-deps/prefix"
export PATH="$prefix/bin:$PATH"
export PKG_CONFIG_PATH="$(cygpath -am "$prefix")/lib/pkgconfig"
cmake -S . -B build/4k60 -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DER_BUILD_QT=ON -DER_BUILD_GTK=OFF -DER_WINDOWS_RELEASE=ON \
    -DER_BUILD_4K60_DIAGNOSTIC=ON
cmake --build build/4k60 --target editroom_qt_4k60
QT_QPA_PLATFORM=offscreen SDL_AUDIODRIVER=dummy \
    build/4k60/editroom_qt_4k60.exe "$prefix/bin/ffmpeg.exe" "$prefix/bin/ffprobe.exe" \
    "$PWD/build/4k60-run"
```

对照测试使用新的空输出目录，并加上 `--fixtures "$PWD/build/4k60-run"` 复用同样的两段输入。原片播放对照加上 `--original-playback`，预合成对照加上 `--rendered-playback`。报告包含实际预览尺寸、代理与预合成画面数、两处视觉提示、播放时钟、内存和离线导出回读结果。

## Windows 标签发版

`Windows release package` 从固定源码构建共享版 FFmpeg、MLT、Kvazaar 及关闭 JBIG 的 libtiff，编译并测试 GTK 和 Qt 两个前端。打包禁止系统 FFmpeg/MLT/libtiff 和 GPL JBIG 进入运行目录。在含中文和空格的便携目录中清除 MSYS2 的 `PATH`，分别验证启动、预览和导出，Qt 另验证效果、分析及自动剪辑并从最终 ZIP 重验。手动运行时可以从 Actions 下载构建产物。推送 `v<主版本>.<次版本>.<补丁版本>` 标签后，验证通过的构建会创建 GitHub Release 草稿。带 `-beta` 等后缀的标签会创建预发布草稿。草稿附带 Qt 主应用和 GTK 基准运行 ZIP、对应源码 ZIP 和涵盖四个 ZIP 的 SHA-256 清单；owner 完成干净系统验收前不自动发布。

在 **MSYS2 UCRT64** 中可以复现打包。安装包列表见 Windows 发版工作流。

```bash
bash scripts/windows/build-media-deps.sh build/windows-deps
prefix="$PWD/build/windows-deps/prefix"
export PATH="$prefix/bin:$PATH"
export PKG_CONFIG_PATH="$(cygpath -am "$prefix")/lib/pkgconfig"
cmake -S . -B build/release -G Ninja -DCMAKE_BUILD_TYPE=Release -DER_WINDOWS_RELEASE=ON \
    -DER_BUILD_QT=ON -DER_BUILD_GTK=ON -DFFMPEG_PROGRAM="$(cygpath -am "$prefix")/bin/ffmpeg.exe" \
    -DER_TEST_FIXTURE_FFMPEG="$(cygpath -am /ucrt64/bin/ffmpeg.exe)"
cmake --build build/release
ctest --test-dir build/release --no-tests=error --output-on-failure
bash scripts/windows/package-windows.sh build/release build/windows-deps dist/qt local
bash scripts/windows/package-windows.sh build/release build/windows-deps dist/gtk local gtk
```

Qt 主包解压后运行 `Editroom/Editroom.exe` 或 `Editroom/bin/editroom_qt.exe`；GTK 基准 ZIP 保留 `Editroom/bin/editroom.exe`。默认打包目标为 Qt，显式 `gtk` 才打参考包。SDR H.264 使用 Windows Media Foundation，SDR HEVC 使用 Kvazaar。Windows N 版需要安装 Media Feature Pack 才能使用 H.264 编码。`cmake --install` 仅安装应用目标与翻译，不等于完整运行库部署，最终发行必须用打包脚本。

便携包不自动修改开始菜单。可在包根 PowerShell 执行 `.\editroom-shortcut.ps1` 创建当前用户 `Editroom.lnk`，它直接指向 Qt EXE，不需管理员；用 `-Remove` 撤销，`-WhatIf` 预览。已有其他安装的同名快捷方式会被拒绝覆盖，移动便携目录前先移除旧快捷方式。Windows 发行另提供离线 NSIS 安装器。

`python scripts/windows/verify-release-artifacts.py dist/qt dist/gtk` 独立验证四个最终 ZIP 的 SHA-256、CRC、文件清单、对应源码覆盖与禁入运行库；工作流在上传产物前执行。编码器全集见源码 ZIP 的 `ffmpeg-encoders.txt`，封装器全集见 `ffmpeg-muxers.txt`；程序可用导出格式仍由应用支持范围决定。

打包要求工作树的应用与脚本均已提交（忽略的 `build/` 不受影响），源码 ZIP 内含该提交的应用源码和全部运行依赖源包。`ER_TEST_FIXTURE_FFMPEG` 只用于生成 GPL 编码器的长 GOP/B 帧测试夹具，不分发、不替代独立 LGPL 运行库。打包时生成文件级 `FILE-SHA256SUMS.txt`，源码中记录媒体、Qt/MSYS2 包及补丁哈希；每次发版仍需核对当时的系统依赖版本与源包。

Windows 的 HLG 导出先在请求尺寸和帧率上探测 NVENC，再探测 AMF。两者使用显卡驱动提供的运行库，当作可选功能动态加载。当前验证环境可使用两条路径输出 10 位 HLG。导出会先回读并检查 Main10、位深、画幅、帧率和色彩信息，再替换目标文件。源码包附对应的固定版本接口头文件、校验值和许可证。[NVIDIA 接口头文件](https://github.com/FFmpeg/nv-codec-headers/tree/n13.0.19.0) [AMD AMF 接口头文件](https://github.com/GPUOpen-LibrariesAndSDKs/AMF/tree/v1.5.2)

参考 [MSYS2 GitHub Action](https://github.com/msys2/setup-msys2)、[GitHub Release 管理](https://docs.github.com/en/repositories/releasing-projects-on-github/managing-releases-in-a-repository) 和 [FFmpeg 分发说明](https://ffmpeg.org/legal.html)。

Qt 发行包根目录的 `Editroom.exe` 是无控制台的图形启动器，`bin/editroom_qt.exe` 也可直接打开。命令行诊断入口是 `bin/editroom_cli.exe`。已有 `bin/editroom_qt.exe --mcp` 配置继续支持重定向的标准输入输出。无控制台的界面诊断写到当前用户的 Editroom 应用数据目录下的 `logs/editroom.log`。

使用 `package-windows.sh <应用构建> <媒体构建> <输出目录> v1.0.0 qt --package-only` 可仅打包，原调用仍执行原来的包内验收。离线安装器沿用同一便携 ZIP 的文件。运行 `python scripts/windows/build-installer.py --help` 查看 NSIS 编译器、许可和对应源包参数。安装支持浏览或填写目录，默认创建桌面快捷方式，在组件页可关闭。卸载只移除自己的发行文件及仍指向本安装的快捷方式，保留工作区和用户数据。运行 `python scripts/windows/make-icon.py` 可从已有品牌源图再生 Windows 图标。
