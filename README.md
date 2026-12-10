<p align="center"><img src="docs/icon.png" width="128" alt="Editroom icon"></p>

# Editroom

Windows 11 x64 桌面剪辑器。默认应用使用 Qt 6 Quick/QML 界面、C++20 应用层和 C17 工程核心，媒体链路由 MLT 与 FFmpeg 提供。开源，MIT 许可；共享运行库按各自许可证分发。

Windows 版支持联动剪辑、撤销重做、工程保存、调色与效果、字幕、混音、导出队列和 MCP。Qt 提供上游 44 个 MCP 工具及额外的 `cancel_export`，但不代表所有 Apple 专属行为已迁移。**4K60 实时性能、干净系统和物理音画同步仍有未验项**；详见 [功能对照](docs/c-port-parity.md)、[最终收尾报告](docs/qt-final-report.md) 与 [发行限制](docs/windows-release-notes.md)。

仓库保留 macOS Swift 源码、Xcode 工程、C/GTK 参考入口及上游自测，用于行为对照。macOS Qt 不在本次发行范围；下方上游功能介绍仅描述 Swift 版，不作为 Windows 的完整支持声明。

![Editroom](docs/screenshot.webp)

## Installation

Windows：从[本仓库 Releases](https://github.com/Sakura520222/Editroom/releases) 下载通过验收的 `Editroom-<版本>-windows-qt-x64.zip`，全部解压后运行 `Editroom.cmd` 或 `bin/editroom_qt.exe`。保留 `bin`、`lib`、`share` 的相对位置。发行包尚未签名，不要关闭 Windows 防护；Windows N 需 Media Feature Pack。对应源码 ZIP、许可证和 SHA-256 应与运行包一起提供；当前候选的远端发布是否完成以最终报告为准。

macOS Swift 参考版：从[上游 Releases](https://github.com/robbietilton/Editroom/releases/latest) 下载 DMG 后拖入 Applications。现有 Swift 发布入口保持不变。

## 上游 macOS Swift 功能参考

### Editing
- Sharp from edit to export in 4K, in realtime: no lag, buffering, or proxies
- Opens any format: iPhone, Canon, Sony, Nikon and Fuji footage, and files macOS can't open itself (MXF, MKV, WebM…)
- Markers and in/out points, to mark the moments that matter and work on or export just part of your edit
- Split, ripple delete, close gaps, detach audio, duplicate, freeze frame and reverse
- Text and solids, on as many video and audio tracks as you need
- Editable keyboard shortcuts

### Color
- Color grading: load your own LUTs or pick a look, then fine-tune exposure, contrast, white balance and saturation
- Copy a grade from one clip and paste it onto others

### Speed and transitions
- Speed ramps: slow down part of a clip, then ease back to normal speed
- Dissolve, dip to black or wipe between clips
- Fade picture and sound in and out, with a choice of curves

### Audio
- Cut to the beat: cuts land on the beat of your music automatically
- Solo, mute and set levels per track, with meters and waveforms
- Even out audio levels across clips

### Export
- Loudness targets: export at the right level for YouTube, podcasts or broadcast (-14 LUFS and others), no audio know-how needed
- Export any shape: turn one edit into vertical, square or portrait, and choose what stays in frame

### Find any moment
- Search for what's in a clip: people, places and things (beach, car, night, laughing, dog…)
- Every clip is transcribed, so you can search what was said

### Magic
Say what you want, and watch it get cut. Type a request like *"Make an intro montage from the best moments. Cut to the beat. Slow-mo on @birthday-party when cake is thrown"* and pick who does the work:

- **Claude** — uses your Claude plan, through the Claude app
- **ChatGPT** — uses your ChatGPT plan, through ChatGPT or Codex
- **Local** — runs entirely on your Mac with Apple's on-device model, with nothing sent anywhere

Mention a clip with `@` or point at the playhead with `@playhead`. Every Magic edit can be undone.

### Works with AI agents
- Claude and ChatGPT can edit an open project directly over MCP, with their own cursor on the timeline. Connect them in Settings › Magic; no API keys needed.

## Requirements

Windows 主应用：Windows 11 x64；源码构建使用 MSYS2 UCRT64 的 CMake、Ninja、GCC、Qt 6 和媒体依赖，完整步骤见 [Windows 构建与发版](scripts/windows/README.md)。Whisper CLI/模型需自行配置；Magic/provider、Apple Voice Isolation 和完整 HDR 路径见限制清单。

macOS Swift 参考版：

- macOS 14 or later on a Mac with Apple silicon
- Magic's Local option needs Apple Intelligence (macOS 26 or later)
- Magic's Claude and ChatGPT options need the Claude app, or ChatGPT / Codex, signed in to your plan
- Xcode 26 or later (to build from source)

## Building

Windows 在 MSYS2 UCRT64 中运行，新的构建目录默认启用 Qt、关闭 GTK：

```bash
bash scripts/windows/build-mlt.sh build/qt-media
prefix="$PWD/build/qt-media/prefix"
export PATH="$prefix/bin:$PATH"
export PKG_CONFIG_PATH="$(cygpath -am "$prefix")/lib/pkgconfig"
export MLT_REPOSITORY="$(cygpath -am "$prefix")/lib/mlt"
export MLT_DATA="$(cygpath -am "$prefix")/share/mlt"
cmake -S . -B build/qt -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/qt
ctest --test-dir build/qt --no-tests=error --output-on-failure
build/qt/editroom_qt.exe
```

GTK 基准显式使用 `-DER_BUILD_GTK=ON -DER_BUILD_QT=OFF`，运行 `editroom.exe`。Windows 发行必须按 [发行构建](scripts/windows/README.md) 使用独立 LGPL 媒体库，不可直接打包系统 FFmpeg/MLT。macOS Swift 保留 `Editroom.xcodeproj` 的 **Editroom** scheme。

## Releasing

Windows 使用 [tag 工作流](.github/workflows/windows-release.yml) 或 [本地复现命令](scripts/windows/README.md)，验证后生成 Qt 主应用与 GTK 参考 ZIP、对应源码和 SHA-256；tag 触发后只创建草稿，owner 完成干净系统验收后再发布。许可材料说明见 [Windows 许可证清单](docs/windows-licenses.md)。以下脚本仅用于原 macOS Swift 版：

`scripts/release.sh` builds a Release version, signs it with Developer ID, notarizes and staples it, and packages it into `dist/Editroom-<version>.dmg`. `scripts/publish.sh` then creates the GitHub Release and updates the Sparkle feed (`appcast.xml`).

They need, all kept outside this repository:

- a **Developer ID Application** certificate in the login keychain
- notarization credentials saved with `xcrun notarytool store-credentials "editroom-notary" …`
- the Sparkle signing key in the login keychain (`generate_keys --account editroom`)
- [`create-dmg`](https://github.com/create-dmg/create-dmg) (`brew install create-dmg`) and [`gh`](https://cli.github.com)

## License

MIT — see [LICENSE](LICENSE).

Windows 动态使用 Qt（LGPLv3）、FFmpeg（LGPLv2.1-or-later）、MLT、Kvazaar 和其他运行库；完整版本、许可及对应源码位于发行包的 `licenses/` 和匹配源码 ZIP。应用的 MIT 许可证不替代这些运行库许可证。

macOS Swift includes [FFmpeg](https://ffmpeg.org) 9.1, licensed under the GNU LGPL 2.1 or later, which it runs as a separate program to open formats macOS can't. See [Vendor/ffmpeg](Vendor/ffmpeg/README.md) for its source and build options. Updates are handled by [Sparkle](https://sparkle-project.org) (MIT).
