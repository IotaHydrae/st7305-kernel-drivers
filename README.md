# 适用于 ST7305 反射式 TFT 的内核 DRM 驱动

[English](README.en.md)

| 硬件信息 |                                                                                                                                                                                                                            |
| -------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| 开发板   | Luckfox Pico Mini                                                                                                                                                                                                          |
| 内核版本 | 5.10.160                                                                                                                                                                                                                   |
| 发行版   | Buildroot 2023.02.6                                                                                                                                                                                                        |
| 显示屏   | [YDP154H008-V3](https://yuyinglcd.com/products/1/17/500) 1.54" Mono 200x200                                                                                                                                                |
| -        | [YDP213H001-V3](https://yuyinglcd.com/products/1/17/260) 2.13" Mono 122x250                                                                                                                                                |
| -        | [YDP290H001-V3](https://yuyinglcd.com/products/1/17/261) 2.90" Mono 168x384                                                                                                                                                |
| -        | [W290HC019MONO-12Z](https://item.taobao.com/item.htm?id=871831722804&mi_id=0000vBUbFkosMzENLINW0DNEpDu1mdlByTlb9U8Knb0Kg2E&skuId=5706172761739&spm=tbpc.boughtlist.suborder_itemtitle.1.16b02e8dATbioT) 2.90" Mono 168x384 |
| -        | [W420HC018MONO-12Z](https://item.taobao.com/item.htm?id=871831722804&mi_id=0000vBUbFkosMzENLINW0DNEpJD3qW3wnoilcGBA0fK5Eus&skuId=5724504589973&spm=tbpc.boughtlist.suborder_itemtitle.1.6f4d2e8dbWO3RS) 4.20" Mono 300x400 |
| 驱动IC   | ST7305                                                                                                                                                                                                                     |
| -        | -                                                                                                                                                                                                                          |
| 显示屏   | [YDP420H001-V3](https://yuyinglcd.com/products/1/17/262) 4.20" Mono 300x400                                                                                                                                                |
| 驱动IC   | ST7306                                                                                                                                                                                                                     |

![console](./assets/ydp154h008_v3_console.jpg)![bmo](./assets/ydp154h008_v3_bmo.jpg)![stress](./assets/ydp213h001_v3_stress.jpg)
![widgets](./assets/ydp290h001_v3_widgets.jpg)![console](./assets/ydp420h001_v3_console.jpg)![widgets](./assets/ydp420h001_v3_widgets.jpg)

https://github.com/user-attachments/assets/9526318e-5c00-406e-a91f-2dd308e9b231

## FIXME: 仍然存在的问题

- [ ] YDP154H008-V3 需要加载两次驱动屏幕才能显示内容（加载、卸载、加载）
- [ ] YDP213H001-V3 屏幕在驱动加载几秒钟后冻结

## TODOs: 待办事项

- [x] 支持 TE 引脚，防止画面撕裂
- [ ] 添加电源管理接口 system & runtime
- [ ] 优化 "fb_dirty" 格式转换以及像素刷新逻辑
- [ ] 支持更多参数设置,例如刷新率等
- [ ] 支持屏幕旋转

## 快速上手

以下步骤假设您使用的是 YDP290H001-V3 显示屏。

| 屏幕引脚定义 | Luckfox Pico 的引脚     |
| ------------ | ----------------------- |
| GND          | GND                     |
| VCC          | 3.3V                    |
| SCL          | SPI0_CLK_M0 - GPIO1_C1  |
| SDA          | SPI0_MOSI_M1 - GPIO1_C2 |
| RES          | GPIO1_C3                |
| DC           | GPIO1_C4                |
| CS           | SPI0_CS0_M0 - GPIO1_C0  |
| (TE)         | GPIO1_C5                |

### 1. 部署 Luckfox Pico SDK

强烈建议您在继续操作之前查看 [SDK 编译指南](https://wiki.luckfox.com/zh/Luckfox-Pico-Plus-Mini/SDK-Image-Compilation)。

```bash
mkdir -p ~/luckfox && cd ~/luckfox
git clone https://gitee.com/LuckfoxTECH/luckfox-pico.git pico
cd pico
```

根据 luckfox pico wiki 的说明，您需要安装以下软件包：

```bash
sudo apt-get install -y git ssh make gcc gcc-multilib g++-multilib module-assistant expect g++ gawk texinfo libssl-dev bison flex fakeroot cmake unzip gperf autoconf device-tree-compiler libncurses5-dev pkg-config bc python-is-python3 passwd openssl openssh-server openssh-client vim file cpio rsync curl
```

然后按照以下步骤配置 SDK：

```bash
❯ ./build.sh lunch
You're building on Linux
  Lunch menu...pick the Luckfox Pico hardware version:
  选择 Luckfox Pico 硬件版本:
                [0] RV1103_Luckfox_Pico
                [1] RV1103_Luckfox_Pico_Mini
                [2] RV1103_Luckfox_Pico_Plus
                [3] RV1103_Luckfox_Pico_WebBee
                [4] RV1106_Luckfox_Pico_Pro_Max
                [5] RV1106_Luckfox_Pico_Ultra
                [6] RV1106_Luckfox_Pico_Ultra_W
                [7] RV1106_Luckfox_Pico_Pi
                [8] RV1106_Luckfox_Pico_Pi_W
                [9] RV1106_Luckfox_Pico_86Panel
                [10] RV1106_Luckfox_Pico_86Panel_W
                [11] RV1106_Luckfox_Pico_Zero
                [12] custom
Which would you like? [0~12][default:0]: 1
  Lunch menu...pick the boot medium:
  选择启动媒介:
                [0] SD_CARD
                [1] SPI_NAND
Which would you like? [0~1][default:0]: 0
  Lunch menu...pick the system version:
  选择系统版本:
                [0] Buildroot
Which would you like? [0][default:0]: 0
[build.sh:info] Lunching for Default BoardConfig_IPC/BoardConfig-SD_CARD-Buildroot-RV1103_Luckfox_Pico_Mini-IPC.mk boards...
[build.sh:info] switching to board: /home/developer/luckfox/pico/project/cfg/BoardConfig_IPC/BoardConfig-SD_CARD-Buildroot-RV1103_Luckfox_Pico_Mini-IPC.mk
[build.sh:info] Running build_select_board succeeded.
```

至少编译一次内核和驱动程序：

```bash
./build.sh kernel
./build.sh driver
```

### 2. 替换内核 DTS

请先克隆此仓库

```bash
cd ~/luckfox
git clone https://github.com/IotaHydrae/st7305-kernel-drivers.git
cd st7305-kernel-drivers
```

如果您使用的是其他显示器，请先修改 dts 文件（`rv1103g-luckfox-pico-mini.dts`）中的兼容字符串。

```c
	tft: st7305@0 {
		...

		// compatible = "osptek,ydp154h008-v3";
		// compatible = "osptek,ydp213h001-v3";
		compatible = "osptek,ydp290h001-v3";
		// compatible = "osptek,ydp420h001-v3";

		...
	};
```

另外，如果您需要帧缓冲区控制台功能，则需要确保保留此 DTS 节点：

```c
chosen {
		bootargs = "earlycon=uart8250,mmio32,0xff4c0000 console=tty0 console=ttyFIQ0 root=/dev/mmcblk1p7 rootwait snd_soc_core.prealloc_buffer_size_kbytes=16 coherent_pool=0";
	};
```

将 dts 文件复制到 Luckfox Pico SDK

```bash
cp rv1103g-luckfox-pico-mini.dts ~/luckfox/pico/sysdrv/source/kernel/arch/arm/boot/dts/rv1103g-luckfox-pico-mini.dts
```

### 3. 构建并刷写新的内核镜像到 Luckfox Pico

返回 Luckfox Pico SDK 并构建新的内核镜像

```bash
cd ~/luckfox/pico
./build.sh kernel
```

运行以下命令重新刷写新的内核镜像文件 `output/image/boot.img`：

```bash
adb push output/image/boot.img /tmp
adb shell 'dd if=/tmp/boot.img of=/dev/mmcblk1p4 bs=1M'
adb reboot
```

### 4. 构建并测试 st7305 驱动程序

W420 的移动竖条、灰阶抖动和文字对照工具见 [屏幕目视测试](tests/README.md)。

```bash
cd ~/luckfox/st7305-kernel-drivers
make && adb push st7305_tinydrm.ko /tmp
adb shell 'insmod /tmp/st7305_tinydrm.ko'
```

#### 4.1 驱动运行时可调整的参数

---

##### **dither_type**

浏览网页、读文档和使用桌面软件时，可以在板端启用 `5`（桌面模式）。

```bash
echo 5 > /sys/bus/spi/devices/spi0.0/config/dither_type
```

桌面模式使用固定在面板坐标上的 16×16 有序抖动。灰度 0–34 保持纯黑，241–255 保持纯白。
灰度 240 的水平或竖直细线每 16 个像素保留一个黑点，让浅灰控件在白底上仍有轮廓。
该模式提供 17 档黑白点覆盖率，细腻渐变可能出现色带。显示照片和渐变时可选 `3`（32×32 蓝噪声）。

其他选项为 `0`（关闭，默认）、`1`（Bayer 4×4）、`2`（Bayer 16×16）和 `4`（Atkinson）。
Atkinson 每次更新都重新计算整屏以保持误差扩散一致。其他模式在 W420 上支持局部刷新。
写入设置会请求 DRM 重绘当前画面。若未绑定帧缓冲区，新设置在下次刷新时生效。
若 DRM 提交失败，写入会返回错误，设置仍保留供下次刷新使用。

---

#### 4.2 Cross compile fbv to preview bmp files on framebuffer

```bash
git clone https://github.com/smokku/fbv.git && cd fbv

# assuming this is your luckfox pico sdk path
export CC=/home/developer/luckfox/pico/tools/linux/toolchain/arm-rockchip830-linux-uclibcgnueabihf/bin/arm-rockchip830-linux-uclibcgnueabihf-gcc

vi Makefile
# Replace the fllowing line
# CC     = gcc
# With the following line
# CC     ?= gcc
# Save and exit

./configure --without-libungif --without-libpng --without-libjpeg
make

file fbv
# If everything goes well, you should see the following output
# fbv: ELF 32-bit LSB executable, ARM, EABI5 version 1 (SYSV), dynamically linked, interpreter /lib/ld-uClibc.so.0, with debug_info, not stripped

# Push files to the device
adb push fbv /tmp
adb push ~/Pictures/test.bmp /tmp

# go to the device and run the following command
cd /tmp
./fbv -f test.bmp
```

#### 4.3 运行 lvgl 演示

```bash
git clone https://github.com/lvgl/lv_port_linux.git && cd lv_port_linux
```

modify the `main.c` file according to the fllowing:

```diff
diff --git a/main.c b/main.c
index 5b997f6..bbc49ad 100644
--- a/main.c
+++ b/main.c
@@ -54,6 +54,9 @@ static void lv_linux_disp_init(void)
     const char *device = getenv_default("LV_LINUX_FBDEV_DEVICE", "/dev/fb0");
     lv_display_t * disp = lv_linux_fbdev_create();

+    lv_theme_t *theme = lv_theme_mono_init(disp, 0, &lv_font_montserrat_12);
+    lv_display_set_theme(disp, theme);
+
 #if LV_USE_EVDEV
     lv_linux_init_input_pointer(disp);
 #endif
```

then build the lvgl demo
```bash
export CC=/home/developer/luckfox/pico/tools/linux/toolchain/arm-rockchip830-linux-uclibcgnueabihf/bin/arm-rockchip830-linux-uclibcgnueabihf-gcc
export CXX=/home/developer/luckfox/pico/tools/linux/toolchain/arm-rockchip830-linux-uclibcgnueabihf/bin/arm-rockchip830-linux-uclibcgnueabihf-g++

mkdir -p build && cd build
cmake .. -G Ninja

ninja && adb push ../bin/lvglsim /tmp
```

Go to the device (e.g. via `adb shell`) and run the following command

```bash
cd /tmp
./lvglsim
```

## 可选：通过 SPI ID 注册面板

不使用面板设备树节点时，可参考 [Pico Mini 板级 SPI 示例](examples/README.md)。

## Some useful tricks for debugging

Automatically mount debugfs on startup
```bash
vi /etc/fstab
# append the following line to the end of the file
debugfs         /sys/kernel/debug       debugfs defaults        0       0
```

cat gpio debugfs to see the current state of the gpio pins
```bash
cat /sys/kernel/debug/gpio
```

View Interruption Information
```bash
cat /proc/interrupts | grep te
# 61:      68330  rockchip_gpio_irq  21 Edge      st7305-te
cat /sys/kernel/irq/61/per_cpu_count
```

## 参考

1. [kernel 5.10.160 source](https://elixir.bootlin.com/linux/v5.10.160/source)
2. [Luckfox Pico Wiki - Pinout](https://wiki.luckfox.com/zh/Luckfox-Pico-Plus-Mini/Pinout)
3. [ST7305 datasheet](https://admin.osptek.com/uploads/ST_7305_V0_2_d0b99d9cdb.pdf)
4. [DuRuofu's st7305 drivers for esp32](https://github.com/DuRuofu/esp-idf-st7305-Ink-screen)

## 使用到的转接板

- [适用于鱼鹰光电等 ST7305 反射式 TFT 的转接板](https://oshwhub.com/embeddedboys/shi-yong-yu-st7305-fan-she-shi-tft-de-zhuan-jie-ban)
- [Luckfox Pico Mini 2.9寸反射式TFT测试板](https://oshwhub.com/embeddedboys/luckfox-pico-mini-2-9-cun-fan-she-shi-tft-ce-shi-ban)
- [树莓派 TFT 接口 HAT](https://oshwhub.com/embeddedboys/shu-mei-pai-tft-jie-kou-hat)
