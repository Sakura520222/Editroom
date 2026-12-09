# Windows MLT 播放停止生命周期修复

## 问题与最小修复

历史 Windows CI [48236785579](https://github.com/Sakura520222/Editroom/actions/runs/48236785579) 的 GTK job 成功，但 Qt 的 `editroom_qt_scrubbing_test` 因 `0xc0000374`（堆损坏）失败，不能视为双 job 通过。

MLT 7.42.0 的 `sdl2_audio` consumer 把帧放入 video queue 后，局部变量仍引用该帧。停止时 video thread 排空并释放队列，consumer 的停止清理路径又释放了局部帧。补丁在移交所有权后立即 `frame = NULL`，不加入延时，不改变 Editroom 的工程格式或应用播放时序。

- 原始源码：`https://codeload.github.com/mltframework/mlt/tar.gz/refs/tags/v7.42.0`
- 源码 SHA-256：`af769f988d13fba24404d280d4c435289772a25586468cf8cdc6f47a01e25ff7`
- 补丁：`patches/mlt-7.42.0-sdl2-audio-frame-ownership.patch`
- 共享构建入口：`scripts/windows/build-mlt.sh`；源码哈希核对、幂等补丁检查、禁用 GPL 模块与 FFTW filters。
- CI 和发行用同一构建入口；不能只在本机替换 DLL。

## 本机复现（MSYS2 UCRT64）

```bash
export PATH=/ucrt64/bin:$PATH
bash scripts/windows/build-mlt.sh build/qt-finish-media
prefix="$PWD/build/qt-finish-media/prefix"
export PATH="$prefix/bin:$PATH"
export PKG_CONFIG_PATH="$(cygpath -am "$prefix")/lib/pkgconfig"
export MLT_REPOSITORY="$(cygpath -am "$prefix")/lib/mlt"
export MLT_DATA="$(cygpath -am "$prefix")/share/mlt"
cmake -S . -B build/qt-finish -G Ninja -DCMAKE_BUILD_TYPE=Release -DER_BUILD_QT=ON -DER_BUILD_GTK=ON
cmake --build build/qt-finish -j 8
EDITROOM_PLAY_STOP_CYCLES=200 ctest --test-dir build/qt-finish -R '^editroom_qt_scrubbing_test$' --no-tests=error -V
ctest --test-dir build/qt-finish --no-tests=error --output-on-failure
```

2026-12-09 本机新构建结果：Qt/GTK 联合构建通过；连续 **200 次启停及拖动、松手精确帧、渲染预览、取消、循环、原文件替换**通过（79.65 秒）。日志 `build/qt-finish-stress.log`。同一目录重复执行 MLT 构建成功，确认不会再次应用补丁。完整回归 **53/53 通过**（193.21 秒，`build/qt-finish-tests.log`），包括 Qt/GTK MCP、含音频的预览和导出、长 GOP SD/UHD 内容检查。

这是软件生命周期和内容验证，使用 SDL dummy audio / Qt offscreen，**不证明物理音画同步、4K60 实时性能或干净系统发行包可用性**。远端 CI 和发行包验证需另列实际 run 与结果。

提交 `acfef68` 的 Windows Actions [48290816877](https://github.com/Sakura520222/Editroom/actions/runs/48290816877) **两 job 全绿**：C/GTK 24/24（49.47 秒）；Qt 窗口集成 1/1（15.16 秒）、其余 50/50（371.86 秒）及额外 200 次启停压力 1/1（83.95 秒）。两个 job 均实际从固定归档构建并加载补丁版 MLT。完整日志 `build/qt-mlt-ci.log`。

## 分发材料

运行包 `licenses/` 包含 MLT 原始许可、补丁与 `MLT-LOCAL-CHANGES.txt`。对应源码包含原始源码归档、`patches/`、补丁哈希、`scripts/windows/build-mlt.sh` 和 `build-media-deps.sh`、AMF 哈希清单及构建配置；保留脚本相对目录，解压后可从该源码包根目录执行构建命令。源码包随运行包一并交付，不仅提供上游链接。
