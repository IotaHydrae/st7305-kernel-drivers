# W420 屏幕目视测试

这组工具针对 Luckfox Pico 上的 ST7305 W420（300×400、32 位 framebuffer）：

- `stripes`：播放移动的黑白竖条，用来目视检查画面撕裂。
- `generate-gray-cards.sh` 和 `show-gray-cards.sh`：轮流显示 Bayer 16×16 和蓝噪声灰阶图。
- `text-card`：生成四组文字对照图，分别是 Bayer、蓝噪声、Atkinson 和直接画单色文字。

这些是目视对比工具，不会自动判断显示效果。运行前请停止其他会写屏幕的程序。程序结束或收到 Ctrl+C / TERM 时会尝试恢复原画面；灰阶和文字对照还会恢复原来的抖动设置。突然断电或强制终止无法自动恢复。运行需要访问 framebuffer、DRM 和相应 sysfs 节点的权限。

在电脑上执行 `make -C tests check` 可检查抖动、旋转和打包。桌面模式的测试覆盖全部 256 级灰度、水平和竖直细线、两个方向的斜线以及跨越图案边界的局部刷新。

## 在电脑上编译和生成图片

需要 C 编译器、make、pkg-config、FreeType 开发文件、libdrm 头文件、ImageMagick 的 `convert` 和 DejaVu Sans 字体。在仓库根目录执行：

```sh
make -C tests
font=/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf
sh tests/generate-gray-cards.sh "$font" tests/build/gray
tests/build/text-card "$font" > tests/build/text.raw
```

生成的 PNG 可在电脑上预览；`.raw` 是屏幕使用的 300×400、每像素 4 字节数据。不同版本的字体或图像工具可能影响文字的外观。

## 编译 Pico 运行程序

下面以 Luckfox SDK 的工具链为例，在电脑上执行：

```sh
toolchain="$HOME/luckfox/pico/tools/linux/toolchain/arm-rockchip830-linux-uclibcgnueabihf"
make -C tests BUILD_DIR=build/arm \
  CC="$toolchain/bin/arm-rockchip830-linux-uclibcgnueabihf-gcc" \
  CFLAGS='-O2 -Wall -Wextra -static' \
  DRM_CFLAGS="-I$toolchain/arm-rockchip830-linux-uclibcgnueabihf/sysroot/usr/include/drm" \
  build/arm/stripes build/arm/dirtyfb
```

将程序和图片传到已连接的 Pico：

```sh
adb shell 'mkdir -p /tmp/st7305-tests/gray'
adb push tests/build/arm/stripes tests/build/arm/dirtyfb tests/show-gray-cards.sh /tmp/st7305-tests/
adb push tests/build/gray/A.raw tests/build/gray/B.raw /tmp/st7305-tests/gray/
adb push tests/build/text.raw /tmp/st7305-tests/
```

## 在 Pico 上运行

进入 `adb shell`，在设备上执行：

```sh
cd /tmp/st7305-tests
./stripes 120                         # 移动竖条，120 秒
sh show-gray-cards.sh gray ./dirtyfb 7 18  # 每张显示 7 秒，共 18 轮
sh show-gray-cards.sh --text text.raw ./dirtyfb 30  # 文字卡，30 秒
```

灰阶轮播需要驱动支持 `dither_type=2` 和 `3`。文字卡已经在电脑上变成黑白，显示时暂时关闭驱动抖动。`dirtyfb` 负责通知 DRM 刷新屏幕。默认使用 `/dev/fb0`、`/dev/dri/card0` 和 `spi0.0`；灰阶/文字脚本可分别通过 `FB_DEVICE`、`DRM_DEVICE`、`FB_SYSFS` 和 `DITHER_PATH` 环境变量指定其他路径。退出后如恢复失败，脚本会打印备份位置和原抖动模式。

## 对比日常应用界面

用浏览器、文件管理器或终端的原始彩色或灰度画面测试。上面的文字卡已经转成黑白，切换抖动模式不会改变它的显示效果。

```sh
mode=/sys/bus/spi/devices/spi0.0/config/dither_type
previous=$(cat "$mode")
echo 3 > "$mode"   # 观察蓝噪声下的同一画面
echo 5 > "$mode"   # 观察桌面模式
echo "$previous" > "$mode"   # 比较结束后恢复
```

逐条执行，比较中文小字的笔画、浅灰输入框的四条边、链接下划线和深色背景上的白字。滚动一行再回到原位，检查静止区域的点阵是否保持不变，光标移动后是否留下残点。

## 在 Pico 上检查多块局刷

该测试适用于绑定在 `spi0.0` 上的 W420，要求旋转角为 0，`dither_type` 为 `0` 或 `5`，驱动已分配用于比较前后两帧的页缓存。停止其他写屏程序后，在板端测试目录运行以下命令。

```sh
./dirtyfb /dev/dri/card0 --check-clips
```

程序用 `GETFB2` 核对当前 CRTC 的帧缓冲并映射 DRM 对象，临时修改共用一个打包字节的两个像素。测试覆盖 8、9、256 个稀疏矩形和 3 个重叠矩形，结束时恢复两个像素并通知整屏刷新。

在桌面模式 `5` 下，测试交替写入白色和灰度 128。这个灰度在两个测试点上应显示为黑色，在面板原点应显示为白色，因此还能检查局刷时抖动图案是否错误地从原点重新开始。测试程序保留当前模式。

程序检查 `spi0.0/statistics/bytes_tx` 的增量。只修改空隙里的像素时，提交周围矩形应传输 0 字节。接着修改并提交范围内的像素，再单独提交空隙里的像素，两次各应传输 79 字节（75 字节页数据加 4 字节命令及参数）。字节计数无法确认实际传输的页号和内容，屏幕显示仍需目视检查。
