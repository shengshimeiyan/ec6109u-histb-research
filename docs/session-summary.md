# EC6109-U 7.4 主线内核：本次工作成果总结

> 一句话：从「U 盘经常识别不了」一路做到 **HDMI 出画面**，
> 期间启用 GPU、温度传感器，并定位了多个上游补丁的错误。

## 一、最终系统状态

    内核       Linux 7.4.0-rc4 (aarch64)
    系统       Debian 11.11 bullseye
    eMMC       50MHz SDR high-speed（稳定）
    fb0        /dev/fb0 → simpledrmdrmfb，1920x1080 ARGB8888
    fbcon      240x67 字符控制台，HDMI 上显示发行版横幅与 login 提示符
    GPU        /dev/dri/renderD128 (lima / Mali-450)
    温度       /sys/class/thermal/thermal_zone0/temp（空闲 ~68°C，满载 ~99°C）
    失败服务   0
    错误       data timeout 0 / USB -71 0

## 二、解决的四件事

### 1. USB U 盘识别不稳（最初的诉求）

**症状**：两个物理口插 U 盘都时好时坏，有时完全无事件，有时
`error -71` / `unable to enumerate`。

**三个独立根因**（缺一不可）：

| 根因                            | 详情                                                                                                                        |
| ------------------------------- | --------------------------------------------------------------------------------------------------------------------------- |
| PHY 表填了 **MV300** 的芯片参数 | 注释自己写着「别用 MV300 的值」，但表里就是 MV300 的 `0x6c/0x18/0xd7/0x1e/0x6e`。换成 MV200 真值 `0x1c/0x14/0x1b/0x07/0x92` |
| `HST_PHY` 时钟被 DTS 挤掉       | 板级 DTS 把 ehci 的 `HST_PHY` 换成冗余的 `48M`，导致 CRG46 bit4 无人使能                                                    |
| `hisi-femac` 日志刷屏           | **80 行/秒**，30 秒冲满 dmesg，把 USB 日志全冲掉——这才是长期定位不了的真正原因                                              |

**结果**：12/12 插拔全成功，枚举 1.24s，零错误（4.4 原厂基线是 15/15、1.1s）。

### 2. GPU（Mali-450）启用

之前记录「内核树无 Mali 驱动」是**错的**——lima 一直在树里，只是
`CONFIG_DRM_LIMA` 没开，SoC 的 gpu 节点也一直在 dtsi 里（逐字来自上游
未合并的 Yang Xiwen 补丁）。

改动只有两处：`CONFIG_DRM_LIMA=y` + `&gpu { status = "okay"; }`。

**验证**：EGL surfaceless 渲染三角形，读回中心像素
`RGBA = 64 191 127 255`，与 `vec4(0.25,0.75,0.5,1)` 量化值逐字节相符。

### 3. 温度传感器启用

应用 hisi-thermal 驱动，`CONFIG_HI3798_THERMAL=y`（必须 `=y`，
这个 rootfs 没有 `/lib/modules`）。

**两个坑**：
- 根节点 `#address-cells=<2>`，`reg` 必须写 4 个 cell
- **上游补丁的基址 `0x8a23000` 是错的**（少了高位 `f`），
  实测 `/proc/iomem` 确认应为 `0xf8a23000`

**验证**：空闲 68°C → 满载 99°C → 停载回落到 92°C，读数真实随负载变化。

### 4. HDMI 输出（最大突破）

**思路转换**：VDP 寄存器写入被硬件丢弃（TrustZone 门控），所以 VDP
驱动无法 probe。但 **simple-framebuffer 根本不碰寄存器**——只往
bootloader 已设为扫描源的那块内存写像素，硬件会自己读走显示。

**参数从 U-Boot 读**（`md.l`），三条独立证据自洽：

    G0_ADDR   = 0x3f69d000          ← 与 bootloader 保留块日志完全吻合
    G0_STRIDE = 480 × 16 = 7680     ← = 1920 × 4
    G0_CTRL   = 0x68                ← VDP_GFX_IFMT_ARGB_8888

**三个必须同时满足的条件**：

| # | 坑                                                                    | 修复                                       |
| - | --------------------------------------------------------------------- | ------------------------------------------ |
| 1 | `simplefb_get_memory_of()` 要求 `memory-region`，只写 `reg` 返回 NULL | 加 `memory-region = <&framebuffer_region>` |
| 2 | 内核 SWIOTLB 占用 `0x3aa80000-0x3fbfffff`，帧缓冲横跨其尾部           | 加 `reserved-memory` + `no-map`            |
| 3 | **`CONFIG_FB_DEVICE` 没开**，fb 字符设备（主设备号 29）未注册         | `CONFIG_FB_DEVICE=y`                       |

**验证**：整屏写红 → 红；写绿 → 绿；写蓝 → 蓝。肉眼确认三次。

**追加：fbcon 控制台上屏**

内核的 `CONFIG_FRAMEBUFFER_CONSOLE=y` 与 `CONFIG_VT_CONSOLE=y` 本来就开着，
只需在 bootargs 里多给一个 console：

    console=ttyAMA0,115200   # 串口，保留调试能力
    console=tty0             # 帧缓冲控制台，文字画到 HDMI

两个 console 同时生效，互不影响。启动日志确认：

    printk: legacy console [tty0] enabled
    Console: switching to colour frame buffer device 240x67

`240x67` 正是 1920x1080 配 8x16 字体的字符网格（1920/8=240，1080/16≈67），
`stty -F /dev/tty0 size` 读出 `67 240` 与之吻合。

HDMI 上实际显示：

    Debian GNU/Linux 11 histb-nas tty1
    histb-nas login:

即发行版横幅与 tty1 的 getty 登录提示符。至此 HDMI 不只是"能刷颜色"，
而是可用的文字控制台。接 USB 键盘即可在电视上直接登录，不依赖串口或 SSH。

**两个使用注意**（实测踩到）：

1. **控制台只有 ASCII 字形**。内核内置 VGA 8x16 字体不含 CJK，中文会
   显示成方块。测试或输出日志时用英文；要中文需装 `unifont` 等 CJK
   点阵字体并用 `setfont` 加载，或在用户态自己往 `/dev/fb0` 渲染。

2. **往 `/dev/tty0` 写文字会接在 getty 提示符后面**。因为那是输出方向，
   光标停在 `login: ` 行尾。这不是把文字当成了输入（getty 仍等真实键盘），
   但为了看清内容，测试前应先清屏：

       printf '\033[2J\033[H' > /dev/tty0

### 5. GPU → fb0 通路（图形链路闭环）

前面两步各自通了：GPU 能渲染（`renderD128`）、屏幕能显示（`fb0` 可写），
但两者还没连起来。`tools/gpu2fb.c` 把这条链路补齐：

    EGL surfaceless 上下文
      → GPU 渲染全屏四边形（着色器画图案）
      → glReadPixels 读回 RGBA
      → 逐行翻转（GL 原点左下，fb 原点左上）+ RGBA→BGRA
      → 写入 /dev/fb0 mmap
      → HDMI 显示

**验证**：三个模式都跑通，且采样像素值与着色器逻辑吻合：

    rings     彩色同心环（色相随时间旋转）
    gradient  横向渐变：G 通道随 y 变化（B99 Gbf/G80/G40 R80）
    checker   橙灰棋盘

`GL_RENDERER: Mali450` 确认是 GPU 在执行，不是软件渲染。

**性能**：约 1 秒/帧。拆解过：逐字节 RGBA→BGRA 转换只占 15ms，
真正的开销在 `glReadPixels`（强制 GPU 同步 + 传输 8MB）和
每次运行的 EGL 上下文创建。静态显示够用，视频/动画不够。

要流畅有两条路，都还没做：

- 用 `EGL_KHR_image_base` 把 fb 内存做成 EGLImage，GPU 直接渲染进去，
  跳过 glReadPixels（可行，但 EGL 用法复杂）
- 走 DRM dumb buffer + KMS 直接渲染到扫描缓冲（更正统，但 simpledrm
  是无 KMS 的，`card0` 不支持 modeset，走不通）

**至此图形链路完整**：GPU 算 → 内存 → 屏幕，全程不碰 VDP 寄存器。

## 三、试过但放弃的

### eMMC DDR52

找到厂商 3.3V 分支的正确相位（`<45 45>` + `mmc-ddr-3_3v`），确实能启用，
读速从 45.7 → **83 MB/s（+82%）**，但：

- 出现间歇性 `Data timeout, state 3`
- 同镜像有一次启动失败
- 写速两边都是 13 MB/s（eMMC 自身瓶颈，与总线无关）

对 NAS 来说可靠性优先，**已回滚 SDR**。

### 视频硬解（VDEC）

U-Boot 里 `md.l 0xf8c30000` 读出**全 0**，确认 VDH 硬件块不响应
（不是驱动配置问题）。疑 TrustZone 安全态门控，Linux 侧无解。

### GPU 提频

`/sys/class/devfreq/f9200000.gpu/` 不存在（无 OPP 表），固定 200MHz。
提到 600MHz 需 vdd-gpu 调压，主线无该驱动。U-Boot 读到
`0xf8a23020 = 0x008900dd`，尚待解码成实际电压。

## 四、方法论上的教训

1. **照抄上游补丁也要交叉验证**：PHY 的 MV300 值、温度传感器的基址
   少了 `f`，都是上游补丁本身的错误。
2. **日志刷屏是排查的头号敌人**：`hisi-femac` 80 行/秒把 dmesg 冲满，
   比任何 bug 都更难定位——因为看不到任何证据。
3. **换个思路比死磕更有效**：VDP 寄存器写不进去是硬件限制，
   但往显存写像素有效，simple-framebuffer 就绕过去了。
4. **串口是决定性工具**：HDMI 的五个未知参数里有三个只能从 U-Boot 读
   （`/dev/mem` 读不了 MMIO），串口打通后一次就全拿到了。

## 五、仓库文件索引

| 文件                                  | 内容                                       |
| ------------------------------------- | ------------------------------------------ |
| `docs/mainline-bringup-log.md`        | 主日志，第 16-19 节记录 USB/GPU/温度/DDR52 |
| `docs/simple-framebuffer-research.md` | HDMI 输出完整实施记录                      |
| `docs/usb-fix.md`                     | USB 三项修复详述                           |
| `patches/0003-*.patch`                | PHY MV200 真值                             |
| `patches/0004-*.patch`                | femac 计数器重同步 + 死循环                |
| `patches/0005-*.patch`                | hisi-thermal 驱动                          |
| `files/ec6109u-mainline.dts`          | 板级 DTS（当前运行版）                     |
| `files/config-7.4.0-rc4-fb0`          | 当前运行的内核配置                         |
| `tools/lima-test.c`                   | GPU 渲染验证程序                           |
| `tools/uboot_md.py`                   | 串口读 U-Boot 寄存器                       |

## 六、回滚镜像

均在 `/home/guigui/rollback-44/`：

| 文件                                   | 说明                               |
| -------------------------------------- | ---------------------------------- |
| `p6_7.4_GPU_thermal_fb0_SDR_final.bin` | **当前运行版**（GPU+温度+fb0+SDR） |
| `p6_7.4_GPU_thermal_SDR.bin`           | 无 fb0 版                          |
| `p6_7.4_thermal_SDR_stable.bin`        | 仅温度传感器                       |
| `p6_4.4_backup.bin`                    | 原厂 4.4 BSP                       |

恢复方法：

    dd if=<镜像> of=/dev/mmcblk0p6 bs=1M conv=fsync

## 七、后续可做

- **vdd-gpu 解码**：解出 `0x008900dd` 的实际电压，为 GPU 提频铺路
- **DDR52 根治**：方向转为 SAP DLL 配置（CRG 0x39c）与驱动强度，而非相位
