# 华为悦盒 EC6109-U/M（Hi3798MV200）海纳思刷机研究

本仓库记录对华为悦盒 EC6109-U/M（Hi3798MV200 / 1G DDR3 / eMMC 4G / reg=mv2dma）刷入
海纳思（histb/ecoo.top）NAS 系统的完整逆向分析，重点是 **U 盘强刷包的板型适配原理**
与 **海思内核镜像格式**。

> 所有内容基于对官方刷机包的二进制逆向分析，仅用于技术研究与设备维护。

## 设备信息

| 项目        | 值                                        |
| ----------- | ----------------------------------------- |
| 机型        | 华为悦盒 EC6109-U/M                       |
| SoC         | HiSilicon Hi3798MV200（aarch64，4 核）    |
| 内存 / 存储 | 1GB DDR3-1866 / eMMC 4GB                  |
| 板型 reg    | `mv2dma`（DDR3-1866 1GB 16bitx2 2layers） |
| 短接点      | RN14 一端对地                             |

## 核心成果

### 1. U 盘强刷的 DDR 适配（最重要）

官方 `mv200-mv2dmb-usb-flash-64.zip` 是 **mv2dmb / DDR4-2133 2GB** 板型的包，
直接刷到 mv2dma 板会黑屏。根因在根目录 `fastboot.bin`（BootROM 从 U 盘加载的引导）：

- `fastboot.bin` 内部固化了一份 **DDR 初始化配置表**（偏移 `0x4a0` 起，约 2.9KB）
- 原包该表声明 `hi3798mv2dmb_..._DDR4-2133_2GB`，与 mv2dma 的 DDR3-1GB 不匹配
- BootROM 用它初始化内存失败 → 代码无法运行 → 黑屏

**修复方法**：只替换 DDR 配置表，保留 U 盘强刷代码全部不变（文件尺寸不变）。

验证：原包 DDR 表与 TTL 包中 `fastboot-hi3798mv2dmb` 仅差 2 字节，
证明两处 DDR 表格式通用；替换为 `fastboot-hi3798mv2dma-6109u` 的表即可适配。

### 2. U-Boot 的 `run` 命令机制

作者在海思 U-Boot 中定制了 `run` 命令函数，`bootcmd=run flashfastboot; ...` 是
作者自创指令，逐个 `fatload usb` 读 `mv200/` 下的镜像并 `mmc write` 写入 eMMC。
**不需要 `usb start`**（U-Boot 初始化阶段已扫描 USB）。

### 3. 海思内核镜像格式（部分解析）

`hi_kernel.bin` 结构：

```
0x0 - 0x70a8       海思外层头（magic 0xaa640001 + 签名/长度字段）
                    0x48 = uImage 偏移 (0x70a8)
                    0x50 = uImage 总长
                    0x70 = 文件总长
0x70a8             uImage header (magic 0x27051956)
                    load/ep = 0x2000000, comp=0(未压缩)
                    hcrc 算法 = crc32(hdr64 with hcrc field zeroed)
0x70e8             payload = stub(重定位代码) + arm64 Image + DTB
                    DTB magic 0xd00dfeed，末尾 14314 字节
```

uImage header 的 CRC 算法（关键，算错会导致卡在刷机界面）：
```python
h = bytearray(header64); h[4:8] = b'\0\0\0\0'
hcrc = zlib.crc32(h) & 0xffffffff
```

> 注意：原内核 payload 内含海思自定义的解压/重定位 stub（多层），
> 且 stub 参数区在运行时由 BootROM 填充（文件内为 `0xffee` 填充），
> 因此**手工重建格式风险极高**。用裸 Image 直接替换 payload 即使 CRC 正确也无法启动。

### 4. 无线驱动的尝试与教训

- 系统自带 `/lib/modules/4.4.35_ecoo_81082668/` 下的 `.ko` **全是 32 位 ARMv7**，
  无法在 64 位内核加载（`Exec format error`）
- 用 aarch64 交叉编译器重新编译出 64 位模块（mt7601u/r8188eu/btusb），
  仅靠修改 `CONFIG_LOCALVERSION` 让 vermagic 匹配即可 insmod（内核未启用 MODVERSIONS）
- **但模块加载真硬件时内核 panic** —— 因为配置来自 defconfig 而非设备内核的精确 config，
  模块内部结构与实际内核不一致。惨痛教训：vermagic 匹配 ≠ ABI 匹配。
- 结论：要把驱动做进系统，必须**连内核一起替换**且配置完全一致；而 fnNAS 需要
  主线 6.x 内核，Hi3798MV200 无主线支持，此路不通。

### 5. 主线内核（Linux 7.4.0-rc4）移植状态

在原厂 `4.4.35_ecoo_8208266` 之外，本仓库同时记录了把 **mainline 7.4.0-rc4**
跑起来的过程与结论。特点：不依赖厂商闭源模块，全部走上游驱动。

**已可用**（详见 [`docs/mainline-bringup-log.md`](docs/mainline-bringup-log.md)）：

| 能力                | 状态                                                                                                          |
| ------------------- | ------------------------------------------------------------------------------------------------------------- |
| 启动                | ✅ 内核 3.4s + 用户态 3.5s，systemd 正常                                                                      |
| 有线网络            | ✅ `hisi-femac` + 内置 PHY                                                                                    |
| eMMC / TF 卡        | ✅ rootfs 挂在 eMMC，TF 卡可读写                                                                              |
| USB 三控制器        | ✅ xHCI / EHCI / OHCI 同时工作，两物理口互不影响                                                              |
| USB U 盘识别        | ✅ 两物理口插拔 12/12 全成功、零 `-71`，枚举 1.24s（见日志第 16 节）                                          |
| USB2 热插拔         | ✅ 根因已定位（PHY 参数 + HST_PHY 时钟），不再依赖 udev 规避                                                  |
| 无线（mt7601u）     | ✅ 含小米 `2717:4106` 这类非标准 VID                                                                          |
| 无线（RTL8710BU）   | ✅ TP-LINK 零 CD 模式 + 缺失固件均已处理                                                                      |
| 蓝牙（CSR）         | ✅ 可被发现/配对/绑定，附常驻配对代理                                                                         |
| 3D GPU              | ✅ lima / Mali-450，`/dev/dri/renderD128`，GLES2 渲染实测通过（见日志第 17 节）                               |
| 温度传感器          | ✅ `/sys/class/thermal/thermal_zone0/temp`，空闲 68°C / 满载 99°C（见日志第 18 节）                           |
| **HDMI 显示输出**   | ✅ **`/dev/fb0` 可用，1920x1080 ARGB8888，整屏写红/绿/蓝均正确上屏**（见 usb-fix 与 simple-framebuffer 文档） |
| **HDMI 文字控制台** | ✅ fbcon 240x67，HDMI 显示发行版横幅与 `histb-nas login:` 提示符（bootargs 加 `console=tty0`）                |
| **GPU → fb0 通路**  | ✅ GPU 渲染结果可上屏（`tools/gpu2fb.c`，`GL_RENDERER: Mali450`），图形链路闭环；约 1 秒/帧，静态显示够用     |
| 启动时间            | ✅ 从 180+ 秒降到约 7 秒（去掉原厂 dumplog）                                                                  |

**已知不可用**（有完整排查记录，非配置问题）：

| 项目         | 结论                                                                                                                                                                                                                   |
| ------------ | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| 视频硬解码   | 驱动可加载（V4L2 stateless、支持 H.264/HEVC/MPEG-2/4），已修正树里错误的 CRG30 注释（实际有 `vdh_cken` + 三个 `srst_req`），但 VDH 块寄存器始终读 0（U-Boot 里 `md.l 0xf8c30000` 也全为 0），疑为 TrustZone 安全态门控 |
| GPU 频率     | lima 固定跑 200MHz（无 GPU OPP 表）。提到 600MHz 需 vdd-gpu 调压，主线无该驱动；U-Boot 读到 `0xf8a23020 = 0x008900dd` 尚待解码                                                                                         |
| KMS 显示特性 | HDMI 走 simple-framebuffer（帧缓冲级），非完整 KMS 驱动：不能改分辨率、无 page flip、无热插拔检测、无硬件光标                                                                                                          |

配套文件：

- `files/config-7.4.0-rc4-final` —— 可复现的完整内核配置（USB 修复版）
- `files/config-7.4.0-rc4-lima` —— 开启 lima 后的内核配置（GPU 实测版）
- `files/config-7.4.0-rc4-thermal` —— 开启 lima + 温度传感器的内核配置
- `files/config-7.4.0-rc4-fb0` —— **当前运行版**：lima + 温度 + simple-framebuffer（`/dev/fb0`）
- `tools/lima-test.c` —— GPU 无窗口 EGL 渲染验证程序（`gcc -o lima-test lima-test.c -lEGL -lGLESv2`）
- `tools/gpu2fb.c` —— GPU 渲染结果写入 `/dev/fb0`（EGL surfaceless → glReadPixels → fb）
- `tools/uboot_md.py` —— 通过串口抢 U-Boot 提示符读 VDP/vdd-gpu 寄存器
- `docs/simple-framebuffer-research.md` —— **HDMI 输出完整实施记录**（参数来源与三个坑）
- `files/ec6109u-mainline.dts` —— 板级 DTS
- `files/kernel-mainline-7.4.0-rc4.bin` —— 可直接写入 p6 的内核镜像（22.6MB，md5 `1fd073ed0e029ed3b20e62ead80adb14`）
- `patches/` —— 相对上游的实质修改（VDP bit30 / VDEC CRG30 / USB2 PHY 参数 / femac 日志与死循环）

## 刷机步骤（已验证成功）

1. U 盘：USB2.0、≤8G（4G 最稳）、FAT32 单分区、簇大小 2048
2. 把修正包的全部内容拷到 U 盘根目录，保持 `mv200/` 结构
3. **接网线**（盒子网口 → 路由器 LAN 口），教程说否则 99% 找不到 IP
4. 短接 RN14 → 保持短接上电 → **5 秒后放开短接**
5. 全程黑屏正常，等 5-8 分钟，不要断电
6. 出现"我是小盒子也是大世界"屏后再静置 5-8 分钟初始化
7. 路由器里找 MAC `00:11:22:33:44:55` 对应的 IP（默认 DHCP），浏览器访问进管理页

## 目录结构

```
README.md                     本文件
docs/flash-analysis.md        刷机包逐文件分析
docs/kernel-format.md         内核镜像格式详细解析
docs/wireless.md              无线驱动探索记录
tools/patch_firmware.py       生成 DDR 适配版 U 盘刷机包
tools/uimage_crc.py           uImage header CRC 计算/校验
files/                        关键二进制（bootargs / 主线内核镜像 / config / DTS）
patches/                      相对上游内核的修改补丁
```

## 大文件说明

刷机包 ZIP（300MB+）、内核源码（877MB）、rootfs 镜像（1.1GB）超过 GitHub 单文件
100MB 限制，未包含在仓库中。可从官方渠道获取：

主线内核镜像（22.6MB）体积在限制之内，已包含在 `files/` 中。

- 官方固件：https://www.ecoo.top/download
- 适配表：https://www.ecoo.top/histb.html
- U 盘刷机教程：https://doc.ecoo.top/docs/tutorial-basics/usb-flash
- HiTool 工具：https://www.ecoo.top/hitool.html
