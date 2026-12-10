# Windows 发行包：许可证与对应源码

本说明随运行包位于 `licenses/README.md`，随源码包位于 `Media-sources/README.md`。这是分发材料清单，不是对任意修改版或未来依赖版本的法律结论。重新发版必须以本次包内清单和文件为准，不可沿用旧 ZIP 的审查结果。

## 应用、媒体与界面

| 部分 | 发行路线 | 包内材料与重建入口 |
| --- | --- | --- |
| Editroom C17 / C++20 / QML | MIT | 根目录 `LICENSE.txt`；`BUILD-REVISION.txt` 记录源码提交；源码 ZIP 的 `Editroom-source.zip` 保存对应仓库源码 |
| Qt Base、Qt Declarative | 共享库，LGPLv3 路线；第三方代码按各自通知 | `licenses/msys2/qt6-*`；匹配版本完整源码、MSYS2 配方及补丁在源码 ZIP 的 `Qt-sources`，附校验值 |
| Qt 中文翻译目录 | 保留原始许可通知；正式发布前 owner 复核差异 | MSYS2 元数据为 `GPL-3.0-only WITH Qt-GPL-exception-1.0 AND BSD-3-Clause`，上游 `licenseRule.json` 的默认模块规则另列 LGPL-3.0-only 选项；`licenses/qt-translations/` 保留规则和 README，源码 ZIP 含精确版本全集。不把目录未经复核地概括为 LGPL |
| FFmpeg 9.1 | 共享库，LGPLv2.1-or-later；关闭 GPL、version3、nonfree 与自动探测 | `FFmpeg-LGPLv2.1.txt`、`ffmpeg-runtime.txt`；源码 ZIP 的原始 tar、`ffmpeg-buildconf.txt`、构建脚本和编码器/import 清单 |
| MLT 7.42.0 | 共享库，LGPL 路线；不分发 GPL 可选模块及 FFTW filters | `MLT-COPYING.txt`、`MLT-LOCAL-CHANGES.txt`；源码 ZIP 附原始源码、SDL2 帧所有权与原生格式缩放补丁、补丁哈希和 `mlt-buildconf.txt` |
| Kvazaar 2.3.2 | 共享 HEVC 编码库，BSD-3-Clause | `Kvazaar-LICENSE.txt`，原始源码 tar 与构建配置 |
| libtiff 4.7.2 | MIT；独立共享构建关闭 JBIG | `libtiff-LICENSE.md`；源码、`tiff-buildconf.txt`、import 清单和 `build-tiff.sh`。系统 GdkPixbuf 使用该 ABI 兼容 DLL，避免引入 GPL JBIG-KIT |
| libfacedetection | 静态合入应用，BSD-3-Clause | `libfacedetection-BSD-3-Clause.txt`、`libfacedetection-SOURCE.md`；Qt 源码 ZIP 附 `Vendor/libfacedetection` 的固定提交和模型源码 |
| NVENC / AMF 接口头文件 | 各自 MIT/BSD 类通知；无显卡驱动运行库 | `NVCodec-Headers-NOTICES.txt`、`AMF-LICENSE.txt`、`hardware-encoder-sources.txt`、固定源码与每文件哈希 |
| GdkPixbuf、GLib、Pango、Cairo 等及 C++ 运行库 | 各自 LGPL、MIT、BSD、FTL、GCC Runtime Library Exception 等 | `msys2-runtime-packages.tsv` 精确列包版本、原始许可字段、对应源码 URL；`licenses/msys2/` 放实际通知；源码 ZIP 的 `MSYS2-sources/` 放对应源包 |

MLT 上游出处为 [v7.42.0](https://github.com/mltframework/mlt/tree/v7.42.0)；只部署 `core`、`avformat`、`gdk`、`plus`、`sdl2`、`xml`。本地 `mlt-7.42.0-sdl2-audio-frame-ownership.patch` 仅在音频 consumer 将帧所有权交给视频队列后清空局部指针，避免停止时视频线程已释放帧后再次释放。`mlt-7.42.0-native-preview-scaling.patch` 在惰性解码确定 progressive 后跳过不必要的 YUV422 转换，并让 swscale 缩小原生平面后再转换为调用方格式；真正隔行画面仍执行去隔行。这两个补丁均为本仓库修复，不声称已被上游合并。此说明适用于重新构建的新候选，不能把新增补丁追认为旧 ZIP 的内容。

应用 SDR H.264 使用 `h264_mf`（系统 Media Foundation），SDR HEVC 使用 BSD 的 `libkvazaar`，HLG 受限路径动态探测 `hevc_nvenc` / `hevc_amf`；音频使用 FFmpeg AAC 或 WAV PCM。FFmpeg 的 MP4/MOV/WAV 等封装器与完整编码器清单分别在源码 ZIP 的 `ffmpeg-muxers.txt`、`ffmpeg-encoders.txt`，编译选项在 `ffmpeg-buildconf.txt`。清单中存在其他内建编码器不表示应用 UI 支持全部导出格式；本构建 `--disable-gpl --disable-version3 --disable-nonfree --disable-autodetect`，GPL H.264/HEVC 编码器不进入运行 ZIP。

Qt 运行时使用 Base 的 Core、Gui、Network、Concurrent、OpenGL 等，以及 Declarative 的 Qml、Quick、Quick Controls、Layouts、Dialogs 等实际被部署的模块/插件。部署工具、Qt Tools、QML 调试插件不随应用分发。不能仅凭一个 MSYS2 包的合并许可字段认定其中每个 DLL 都是 GPL 或 LGPL；GPL 工具、文档和可选模块需与实际分发文件区分。包内保留所有适用第三方通知，不删除 LGPL/GPL 双许可中的 GPL 文本。

`licenses/qt-third-party/` 从匹配 Qt 源码的 `qt_attribution.json` 收集版权、许可证文本及用途说明。该目录保留完整源码通知的超集（含未部署的平台/示例/测试/构建工具），不把这个超集误写为 Windows 应用全部依赖。

## 可替换共享库与用户权利

关闭 Editroom 后，可以用 ABI 兼容的自建共享库替换 `bin` 内 Qt/媒体 DLL，以及与其匹配的平台插件、QML 模块和 `lib/mlt` 模块。Qt 的 `qt.conf` 使用相对路径，不锁定安装盘符；应用不签名锁定库文件、不要求许可证密钥，也不禁止为调试修改版共享库而进行的逆向工程。修改版必须自担兼容性并保留适用许可证/通知。

重建使用 `scripts/windows/build-media-deps.sh`、`build-mlt.sh`、`build-tiff.sh` 与源包中的 MSYS2 配方；应用构建/打包步骤见仓库 `scripts/windows/README.md`。Qt 的 MSYS2 源包包含上游源码 tar 和打包补丁，打包时核对 Qt 上游 tar 的 SHA-256 与 `.SRCINFO` 一致。其余对应源包经 HTTPS 从清单中的固定版本地址取得，`SHA256SUMS.txt` 记录本次归档身份；这不是声称所有库可逐位重现。

## 明确排除与限制

- 不分发 `libx264`、`libx265`、`libjbig`、MSYS POSIX runtime、GPL ICNS loader、FFTW filters 或其他 MLT GPL 模块。编译期工具不等于随包运行库。
- `ER_TEST_FIXTURE_FFMPEG` 可使用开发环境的 GPL FFmpeg 合成长 GOP / B 帧夹具；它不链接到应用、不进入 ZIP，不能替代 `FFMPEG_PROGRAM` 的发行版验证。实际应用、导出与便携测试仍使用独立发行库。
- Windows Media Foundation 来自系统，显卡驱动及 NVENC/AMF 运行库由用户系统提供，不复制进包。Windows N 需 Media Feature Pack；硬件不可用或不支持请求尺寸时明确失败。
- 运行 ZIP 不分发 Whisper CLI、识别模型、个人素材、Apple 框架或 macOS Mach-O FFmpeg。应用源码快照保留仓库上游基准内容，不作为 Windows 可执行依赖。NASA 测试图仅用于暂存验收，不进入运行 ZIP；来源见仓库测试夹具说明。
- 包版本、二进制、动态加载或源码 URL 有任何变化，都必须重新检查依赖树和对应材料。发行前 owner 仍需核对许可证交付、签名/SmartScreen、干净 Windows 与适用地区编解码专利要求。

参考：[Qt 许可](https://doc.qt.io/qt-6/licensing.html)、[Qt LGPL 义务](https://www.qt.io/licensing/open-source-lgpl-obligations)、[FFmpeg 法律说明](https://ffmpeg.org/legal.html)、[MLT](https://www.mltframework.org/)、[MSYS2 源码包](https://www.msys2.org/docs/packaging/)。
