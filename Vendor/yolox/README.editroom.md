# Windows 素材场景索引

`yolox_nano.onnx` 来自 Megvii YOLOX `0.1.1rc0` 的原始发布资产。SHA-256 为 `c789161ed43c8269fcd4e67c67eeeb4e80c622da2eb296a20bc6007bd18a0b7d`，CMake 配置时校验。模型与上游源码使用 Apache-2.0。 [发布资产](https://github.com/Megvii-BaseDetection/YOLOX/releases/tag/0.1.1rc0) [上游模型与导出](https://github.com/Megvii-BaseDetection/YOLOX/tree/0.1.1rc0)

Windows 使用系统的 `Windows.AI.MachineLearning` 在 CPU 本地推理。UCRT64 构建需要 `mingw-w64-ucrt-x86_64-cppwinrt` 头文件。开发构建和便携包将模型放在 `share/editroom`。素材不会上传，索引在应用缓存目录的 `Scenes` 中生成，素材变更后按文件身份重新索引。 [Windows ML 桌面文档](https://learn.microsoft.com/en-us/windows/ai/windows-ml/get-started-desktop)

模型覆盖 COCO 的 80 个物体类别。照片记录零秒，视频使用 8 至 20 个采样位置。Qt 素材面板支持按名称或标签过滤，MCP `search_media` 的 `shows` 返回匹配标签和源文件时间，并支持与 `said` 求交集。场所、活动和情绪仍缺少与 Swift Vision、Apple Intelligence 相当的识别后端。
