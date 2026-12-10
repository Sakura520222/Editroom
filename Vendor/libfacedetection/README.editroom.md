# libfacedetection（本地人脸分析）

- 上游：https://github.com/ShiqiYu/libfacedetection
- 固定提交：`acf7b254121927e7dced30e233a2e03119f28ea2`
- 许可证：BSD-3-Clause，原文见 `LICENSE` 及各源文件头。
- 原归档：`https://codeload.github.com/ShiqiYu/libfacedetection/tar.gz/acf7b254121927e7dced30e233a2e03119f28ea2`
- 归档 SHA-256：`40c3a642922a8d0220a68527772e3346fddcd3c5fa03b8a4613db93a4e22e9bf`

这里只保留运行所需的四个未修改源文件和上游许可证，不包含示例、测试图片或上游构建脚本。
Editroom 使用独立静态目标编译，不启用 AVX2/AVX512、OpenMP，也不增加 OpenCV 依赖；
`facedetection_export.h` 由 CMake 的 `GenerateExportHeader` 生成。
上游参数初始化使用全局状态，调用端用互斥锁保护检测，避免并行首次调用竞争。
输入为 BGR，小于画面面积 0.4% 的背景人脸不计数，与 Swift 的筛选边界一致。

未修改源文件 SHA-256：

```text
95b286c39b1444594e18672e6092321e39cc11f2f1daf994cadfd95af7c91dcc  LICENSE
896ad9cae317d1ebce947662ea44d7d1c3f12cd77606da977c0adea9c5625605  src/facedetectcnn.h
e86cbb3f4080762197d0a43b98f3534e08fe890a7eed5c5904e395b8bed4a55d  src/facedetectcnn.cpp
0c5689b7070c070429a2c45eb3ae7f02018e492db94b0a3eb660681e9ca0aee6  src/facedetectcnn-model.cpp
cf019963f413528540d6de741e72eea4f2f0b572ca85b22dd4baa8fc71b42bb6  src/facedetectcnn-data.cpp
```
