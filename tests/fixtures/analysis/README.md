# 媒体分析测试图片

`nasa-astronaut.jpg` 为 NASA 宇航员 Eileen Collins 的照片，用于离线人脸检测正例，
不用于产品宣传，也不表示 NASA 或照片中的人物认可本项目。

- 原图：scikit-image `v0.24.0` 的 `skimage/data/astronaut.png`。
- 下载：https://raw.githubusercontent.com/scikit-image/scikit-image/v0.24.0/skimage/data/astronaut.png
- 来源及公有领域说明：https://scikit-image.org/docs/0.24.x/api/skimage.data.html#skimage.data.astronaut
- 上述说明记录原图来自 NASA Great Images，已进入公有领域，无已知版权限制。
- 测试副本：Pillow `Image.Resampling.LANCZOS` 缩为 320×320，JPEG quality=90。
- 副本 SHA-256：`97c4e6e576fc2a19f70674181d2f61a9363a926cd1c6cc005a663cf2260fe7d8`。

其他测试音频、视频、纯色图片在临时测试目录内合成，不依赖网络或私人素材。
