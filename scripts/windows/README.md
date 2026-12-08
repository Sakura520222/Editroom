# Windows 构建与发版

普通构建使用 MSYS2 UCRT64 的 GTK 4、MLT 和 FFmpeg 开发包。`Windows C build` 会构建 C17 目标并执行 CTest。

## Qt 6 构建与测试

Qt Quick 前端使用同一个 C17 核心。UCRT64 的 `mingw-w64-ucrt-x86_64-qt6-base` 提供 Qt Test 和 Windows 平台插件，`mingw-w64-ucrt-x86_64-qt6-declarative` 提供 Qt Quick、Qt Quick Controls 和 QML。Qt 构建还使用 `pango`、`json-glib`、`gdk-pixbuf2`、`mlt`、`ffmpeg`、`fftw` 和 `libebur128` 的 UCRT64 包。其中 `gdk-pixbuf2` 用于 MLT 的图片素材链路，`mingw-w64-ucrt-x86_64-sdl2-compat` 为拖动试听提供 `SDL2::SDL2`。[MSYS2 Qt 6 基础包](https://packages.msys2.org/packages/mingw-w64-ucrt-x86_64-qt6-base) [MSYS2 Qt Declarative](https://packages.msys2.org/packages/mingw-w64-ucrt-x86_64-qt6-declarative)

Qt 的 Windows 更新安装夹具测试使用 UCRT64 的 `libarchive` 包，解包、替换、启动与回滚均在测试自建的临时目录内执行。Windows 应用的运行时依赖以打包脚本生成的 DLL 清单为准。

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

Qt 便携包使用可替换的共享 DLL。发版需附上 LGPLv3 和适用的第三方许可证文本，并按最终分发的 DLL、插件及版本附上对应源码与构建材料。已核对 MSYS2 的 Qt Base 和 Qt Declarative `6.12.1-1` 源码包，内含完整上游源码及对应构建配方，Qt Base 源码包还含 MSYS2 补丁。两份上游源码的 SHA-256 都与配方一致。[Qt 许可说明](https://doc.qt.io/qt-6/licensing.html) [Qt LGPL 分发义务](https://www.qt.io/development/open-source-lgpl-obligations)

构建下文的发版媒体依赖并设置 `PATH` 与 `PKG_CONFIG_PATH` 后，可以在同一 UCRT64 环境生成本地 Qt 便携包。打包会验证 Qt 项目导入、编辑、代理拖动与精确松手、播放、变速曲线保音高、导出及原生窗口启动。试听测试会比对实际导出的 WAV 混音，并用 SDL 磁盘音频后端回读双声道输出。测试程序只在打包验证时使用。产物附带 Qt 和媒体源码。

```bash
cmake -S . -B build/qt-release -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DER_BUILD_QT=ON -DER_BUILD_GTK=OFF -DER_WINDOWS_RELEASE=ON
cmake --build build/qt-release
QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software \
    ctest --test-dir build/qt-release --no-tests=error --output-on-failure
bash scripts/windows/package-windows.sh build/qt-release build/windows-deps dist-qt local qt
```

最终 ZIP 可用 PowerShell 7 的 `scripts/windows/verify-qt-archive.ps1` 从全新目录复验。脚本核对清单和 EXE 哈希，在系统 `PATH` 下运行格式检查与实际窗口播放，再用最终 ZIP 验证临时更新。目录已存在时拒绝覆盖。可同时传入 `-SpeechCli`、`-SpeechModel`、`-SpeechFixture`，使用构建目录的语音验收程序验证 MCP 字幕；如验收程序来自启用了语音测试的另一个同源构建，可用 `-SpeechTestRunner` 指定。这些外部文件不进入发行包。本机系统 PATH 隔离验证不等同于干净 Windows 系统验收。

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

`Windows release package` 从固定源码构建共享版 FFmpeg、MLT 和 Kvazaar，编译并测试 GTK 和 Qt 两个前端。在含中文和空格的便携目录中清除 MSYS2 的 `PATH`，分别验证启动、预览和导出。手动运行时可以从 Actions 下载构建产物。推送 `v<主版本>.<次版本>.<补丁版本>` 标签后，验证通过的构建会创建 GitHub Release 草稿。带 `-beta` 等后缀的标签会创建预发布草稿。草稿附带 GTK 和 Qt 预览版的运行 ZIP、对应源码 ZIP 和一份涵盖四个 ZIP 的 SHA-256 清单。

在 **MSYS2 UCRT64** 中可以复现打包。安装包列表见 Windows 发版工作流。

```bash
bash scripts/windows/build-media-deps.sh build/windows-deps
prefix="$PWD/build/windows-deps/prefix"
export PATH="$prefix/bin:$PATH"
export PKG_CONFIG_PATH="$(cygpath -am "$prefix")/lib/pkgconfig"
cmake -S . -B build/release -G Ninja -DCMAKE_BUILD_TYPE=Release -DER_WINDOWS_RELEASE=ON
cmake --build build/release
ctest --test-dir build/release --no-tests=error --output-on-failure
bash scripts/windows/package-windows.sh build/release build/windows-deps dist local
```

解压 Windows x64 ZIP 后运行 `Editroom/bin/editroom.exe`，Qt 版运行 `Editroom/bin/editroom_qt.exe`。SDR H.264 使用 Windows Media Foundation，SDR HEVC 使用 Kvazaar。Windows N 版需要安装 Media Feature Pack 才能使用 H.264 编码。

Windows 的 HLG 导出先在请求尺寸和帧率上探测 NVENC，再探测 AMF。两者使用显卡驱动提供的运行库，当作可选功能动态加载。当前验证环境可使用两条路径输出 10 位 HLG。导出会先回读并检查 Main10、位深、画幅、帧率和色彩信息，再替换目标文件。源码包附对应的固定版本接口头文件、校验值和许可证。[NVIDIA 接口头文件](https://github.com/FFmpeg/nv-codec-headers/tree/n13.0.19.0) [AMD AMF 接口头文件](https://github.com/GPUOpen-LibrariesAndSDKs/AMF/tree/v1.5.2)

参考 [MSYS2 GitHub Action](https://github.com/msys2/setup-msys2)、[GitHub Release 管理](https://docs.github.com/en/repositories/releasing-projects-on-github/managing-releases-in-a-repository) 和 [FFmpeg 分发说明](https://ffmpeg.org/legal.html)。
