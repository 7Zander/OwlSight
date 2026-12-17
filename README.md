# OwlSight

轻量的 Windows 图像与序列查看器，用于快速检阅各个通道、序列播放和 OpenColorIO 色彩管理。

![OwlSight 使用预览](assets/preview.webp)

[下载 v0.3.2](https://github.com/7Zander/OwlSight/releases/tag/v0.3.2) · [问题反馈](https://github.com/7Zander/OwlSight/issues)

## 功能

- EXR、JPG、JPEG 和 PNG 单帧与序列浏览、循环播放、逐帧和拖动定位。
- 直接打开序列中的一帧时，优先载入该帧，后台识别同目录的序列文件。
- 浏览大型多图层 EXR 时，按需读取选中的图层和通道。
- 图层与 RGBA 分量切换、静态通道网格、缩放和平移。
- 多档预览分辨率、自动或手动缓存。
- sRGB、Raw、范围映射、曝光及 OCIO 显示变换。
- 自动检查新版本，确认后下载、校验并启动安装。

## 使用

运行 `OwlSight-0.3.2-Setup-x64.exe`。默认安装到 `%LocalAppData%/Programs/OwlSight`，也可自定义目录。安装时可勾选 EXR 默认打开方式，并在 Windows 设置中完成确认。

将任意编号帧或序列文件夹拖入窗口，也可以按 Ctrl+O 选择图片。打开 shot.1002.png 后，程序会识别同目录、帧号前后内容相同且扩展名一致的其他帧。扩展名忽略大小写，.jpg 与 .jpeg 分开识别。帧号可在文件名的开头、中间或末尾，例如 shot_0001_.png、镜头 (0001).jpg、0001_Beauty.jpeg。除帧号以外的部分保持一致，缺帧会跳过。混合目录中优先 EXR 序列，再按帧数选择。拖入指定的一帧可以选中它所在的序列。普通照片建议使用基础 sRGB，透明 PNG 可以单独查看 Alpha。右键菜单提供通道、色彩和缓存设置。

| 按键 | 操作 |
| --- | --- |
| Space | 播放 / 暂停 |
| ← / → | 逐帧浏览 |
| S | 切换图层 |
| A | 单图 / 静态通道网格 |
| 1 / 2 / 3 / 4 | 完整、1/2、1/3、1/4 分辨率 |

设置保存在程序旁的 `settings/`；日志仅在手动开启记录后写入 `logs/`。当前不支持 Deep EXR 和子采样通道。

升级保留设置与日志。旧安装包缓存在 `%LocalAppData%/OwlSight/installers/`，供手动回退；不提供自动崩溃回退。首次从便携版换到新目录时，可复制原 `settings/` 以沿用设置。

## 构建

需要 Windows x64、PowerShell、Node.js、Git，以及支持 7z 的 `tar.exe`。在仓库根目录执行：

```powershell
powershell -ExecutionPolicy Bypass -File app/scripts/build-native.ps1 -PrepareQt
powershell -ExecutionPolicy Bypass -File app/scripts/prepare-installer-tools.ps1
powershell -ExecutionPolicy Bypass -File app/scripts/package-native.ps1
```

脚本准备固定版本依赖并核对归档摘要。构建产物位于 `build/`，程序包位于 `dist/v0.3.2/build-0044/`。

## 许可

[GPL-3.0-or-later](LICENSE)。第三方组件与许可见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。
