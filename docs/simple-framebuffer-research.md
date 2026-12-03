# simple-framebuffer 可行性研究（EC6109-U / Hi3798MV200）

> 状态：**研究阶段，未实施、未刷机、未改设备**。
> 目的：评估能否绕过 VDP 寄存器写入被丢弃的问题，让 HDMI 出画面。

## 核心思路

VDP 显示控制器在本内核下**寄存器写入被硬件丢弃**（见 mainline-bringup-log
第 13 节），所以主线 VDP 驱动无法 probe，画面只能沿用 bootloader 遗留帧。

但 `simple-framebuffer` 是**另一条完全不同的路**：

1. 它**完全不碰 VDP 寄存器**，不 probe 任何显示驱动。
2. 它假设"firmware/bootloader 已经把显示硬件配置成从某块内存扫描输出"。
3. 内核只需把那块物理内存声明成 `simple-framebuffer` 节点，就能挂上
   `/dev/fb0`（`CONFIG_DRM_SIMPLEDRM` + `CONFIG_DRM_FBDEV_EMULATION`）。
4. 往那块内存写像素 = 直接改屏幕内容（VDP 的 DMA 会自己读走）。

关键前提：**bootloader 的 VDP 扫描输出循环在内核启动后依然存活**。
本板符合这个前提的证据：仓库记录"画面只能沿用 bootloader 遗留帧",
说明那帧确实还在被扫描输出。

## 绑定要求（来自内核文档 Documentation/devicetree/bindings/display/simple-framebuffer.yaml）

节点必须是 `chosen` 的子节点，命名 `framebuffer@<address>`。必需属性：

| 属性               | 含义                   |
| ------------------ | ---------------------- |
| `compatible`       | `"simple-framebuffer"` |
| `reg`              | 帧缓冲的物理地址和大小 |
| `width` / `height` | 像素宽高               |
| `stride`           | 每行字节数             |
| `format`           | 像素格式（见下）       |

支持的格式（枚举值）：
    a1r5g5b5, a2r10g10b10, a8b8g8r8, a8r8g8b8, r5g6b5, r5g5b5a1,
    r8g8b8, x1r5g5b5, x2r10g10b10, x8r8g8b8, x8b8g8r8

示例结构：

    / {
    	chosen {
    		framebuffer@<物理地址> {
    			compatible = "simple-framebuffer";
    			reg = <0x0 <物理地址> 0x0 <大小>>;   /* 根节点 cells=<2 2> */
    			width = <1920>;
    			height = <1080>;
    			stride = <7680>;
    			format = "a8r8g8b8";
    		};
    	};
    };

注意：本板 DTS 根节点 `#address-cells=<2> / #size-cells=<2>`，
`reg` 必须写 4 个 cell（见温度传感器那次踩坑）。

## 需要的内核配置

当前内核（`.config`）状态：

    # CONFIG_DRM_SIMPLEDRM is not set        ← 需要开
    # CONFIG_DRM_FBDEV_EMULATION is not set  ← 需要开（才有 /dev/fb0）
    CONFIG_DRM=y                             ← 已开
    CONFIG_CMA=y (64MB)                      ← 已开，足够

驱动源码在 `drivers/gpu/drm/sysfb/simpledrm.c`（7.4 把 simpledrm 从
`drm/tiny/` 搬到了 `drm/sysfb/`）。Kconfig 项 `DRM_SIMPLEDRM`，
依赖 DRM + MMU，会自动 select `DRM_SYSFB_HELPER` / `DRM_GEM_SHMEM_HELPER`
/ `DRM_KMS_HELPER` / `APERTURE_HELPERS` 等，都已经满足。

## 实测结果（U-Boot `md.l`，2026-12-03）

串口打通后从 `fastboot#` 读到了全部所需值，**五个未知参数已全部确定**：

| 参数           | 值               | 依据                                           |
| -------------- | ---------------- | ---------------------------------------------- |
| 帧缓冲物理地址 | **`0x3f69d000`** | `md.l 0xf8cc7010` → `G0_ADDR`                  |
| stride         | **7680 字节/行** | `md.l 0xf8cc701c` → 480，单位 16 字节          |
| 分辨率         | **1920 x 1080**  | stride 反推 + 保留区大小交叉验证               |
| 像素格式       | **ARGB8888**     | `G0_CTRL ifmt = 0x68 = VDP_GFX_IFMT_ARGB_8888` |
| GFX 层状态     | **已启用**       | `surface_en=1`, `mute_en=0`                    |

原始读数：

    fastboot# md.l 0xf8cc7010 1
    f8cc7010: 3f69d000                          <- 帧缓冲地址

    fastboot# md.l 0xf8cc701c 1
    f8cc701c: 000001e0                          <- stride = 480 (x16 = 7680)

    fastboot# md.l 0xf8cc7000 16
    f8cc7000: cc008368                          <- G0_CTRL, surface_en=1, ifmt=0x68
    f8cc7010: 3f69d000                          <- G0_ADDR
    f8cc701c: 000001e0                          <- G0_STRIDE

    fastboot# md.l 0xf8cc0000 8
    f8cc0000: 8380000b 03000177                  <- VOCTRL，与仓库记录一致

### 数学自洽性验证（三重交叉）

1. **stride 单位**：寄存器值 480。若按字节解释只有 120 像素宽，不合理；
   按 16 字节解释 `480 × 16 = 7680` 字节/行，正好等于 `1920 × 4`（ARGB8888）。

2. **保留区大小**：bootloader 启动日志列出的保留块里有一项
   `0x3F69D000  0x7EA000`，与 `G0_ADDR` 读到的地址**完全一致**。
   而 `0x7EA000 = 8298496` 字节，`1920×4×1080 = 8294400` 字节，
   余量 4096 字节（一页）。

3. **格式**：`G0_CTRL.ifmt = 0x68`，厂商枚举
   `vdp_ip_define.h:707` 明确写着 `VDP_GFX_IFMT_ARGB_8888 = 0x68`。

三条独立证据互相吻合，可以确信参数正确。

### 内存布局

    帧缓冲起始 : 0x3f69d000
    帧缓冲结束 : 0x3fe86000   (0x3f69d000 + 0x7e9000)
    保留块结束 : 0x3fe87000   (0x3f69d000 + 0x7ea000)
    余量       : 0x1000 (4 KiB)

帧缓冲完全落在 bootloader 保留块内，不会与内核内存冲突。

### 顺带读到的其他寄存器

    vdd-gpu 0xf8a23020 = 0x008900dd    <- 需 PWM 调压器定义才能解码成电压
    CRG 0xd4           = 0x00000010    <- GPU 时钟 bit4 置位
    CRG 0x70           = 0x00000002    <- CRG30
    VDH 0xf8c30000     = 全 0          <- 确认 VDEC 硬件不响应（与第 14 节一致）

### 由此得出的 DTS 节点（待实施）

    chosen {
        framebuffer@3f69d000 {
            compatible = "simple-framebuffer";
            reg = <0x0 0x3f69d000 0x0 0x7e9000>;
            width = <1920>;
            height = <1080>;
            stride = <7680>;
            format = "a8r8g8b8";
        };
    };

`reg` 写 4 个 cell 是因为根节点 `#address-cells=<2> / #size-cells=<2>`。

## 五个未知参数（必须实测）

| 参数                      | 从哪来                         | 能否静态得到                  |
| ------------------------- | ------------------------------ | ----------------------------- |
| 帧缓冲物理地址            | VDP `G0_ADDR` 寄存器           | ❌ 只能从 U-Boot 读           |
| stride                    | VDP `G0_STRIDE` 寄存器         | ❌ 只能从 U-Boot 读           |
| width / height            | VDP 显示窗口 / HDMI 时序寄存器 | ⚠️ 可从 logo.img 猜，但不可靠 |
| format                    | VDP GFX 数据格式寄存器         | ⚠️ 可从厂商 hifb 猜，不可靠   |
| bootloader VDP 是否仍存活 | 实测（改完看画面是否变化）     | ❌                            |

### 已经静态找到的寄存器偏移

从厂商 4.4 源码 `msp/drv/vo/vdp_v4_0/hal/98mv200/inc/vdp_reg.h`：

| 寄存器      | 偏移（相对 VDP 基址） | 绝对地址     |
| ----------- | --------------------- | ------------ |
| `G0_ADDR`   | `0x7010`              | `0xf8cc7010` |
| `G0_STRIDE` | `0x701c`              | `0xf8cc701c` |

VDP 基址 `0xf8cc0000` 来自 `vdp_fpga_define.h` 的 `DISP_BASE_ADDRESS`。
厂商函数 `VDP_GFX_SetLayerAddr()` 就是往这两个寄存器写帧缓冲地址和 stride：

    G0_ADDR.u32 = u32LAddr;
    VDP_RegWrite(&pVdpReg->G0_ADDR.u32, G0_ADDR.u32);
    G0_STRIDE.bits.surface_stride = u32Stride;
    VDP_RegWrite(&pVdpReg->G0_STRIDE.u32, G0_STRIDE.u32);

### 为什么必须走 U-Boot

运行中的 Linux 读不了这些寄存器：

    $ dd if=/dev/mem bs=4 count=1 skip=$((0xf8cc7010/4))
    dd: error reading '/dev/mem': Bad address

这与仓库早先的结论一致（`/dev/mem` 读不了 MMIO）。厂商 busybox 的 dd
还是 32 位偏移，4GB 以上地址会溢出；就算用正确工具，MMIO 也读不到。
所以只能在 U-Boot 阶段用 `md.l` 读。

## 需要的 U-Boot 命令

断电时连发 Ctrl+C 抢 `fastboot#` 提示符，然后：

    fastboot# md.l 0xf8cc7010 1     ← G0_ADDR，帧缓冲物理地址
    fastboot# md.l 0xf8cc701c 1     ← G0_STRIDE，行跨度
    fastboot# md.l 0xf8cc0000 8     ← VDP 窗口头，看有没有格式/使能信息

如果有余力，还可以读显示时序寄存器来确认 width/height（需要从
`vdp_reg.h` 里找对应偏移，如 `VOCTRL` 已知在 `0xf8cc0000` 附近，
vendor fastboot 读出 `0x8380000b`）。

已知参考值（仓库记录）：`VOCTRL = 0x8380000b`（vendor fastboot 与
修复 CRG54 bit30 后的主线一致）。

## 分辨率和格式的合理猜测（仅作验证起点，需实测确认）

- 这块板是 4GB eMMC 的 IPTV 盒子，HDMI 输出通常是 **1920x1080** 或
  **1280x720**。
- 格式：HiSilicon VDP 图形层常用 **ARGB8888**，与 simplefb 的
  `"a8r8g8b8"` 或 `"x8r8g8b8"` 对应。
- `stride` 若 1920 宽 × 4 字节/像素 = 7680 字节；1280 宽 = 5120 字节。
  从 `G0_STRIDE` 读回的值可以反推真实宽度。

但**全部是猜测**，必须以寄存器读回值为准。

## 风险与限制

1. **bootloader VDP 可能被内核启动过程复位**：
   bootargs 带 `clk_ignore_unused`，理论上保留了时钟，但没有任何代码
   明确保证 VDP 扫描循环存活。如果内核早期把 VDP 复位了，画面会丢，
   且我们无法恢复（写不进寄存器）。
2. **内存重叠**：帧缓冲所在内存是 bootloader 预留的，Linux 可能把它
   当普通内存使用（覆盖画面）。需要在 DTS 里用 `reserved-memory`
   或确保 CMA 不覆盖该区域。
3. **像素格式猜错**：会显示错色/花屏，但如果地址对，至少能看到变化。
4. **simplefb 与 lima 无直接关系**：simplefb 提供的是 `/dev/fb0`，
   lima 提供的是 `/dev/dri/renderD128`。要"GPU 渲染上屏"需要应用把
   renderD 的渲染结果 memcpy 到 fb0（离屏渲染 → framebuffer）。
   仅开 simplefb 只能让 boot logo / fbcon 文字上屏。

## 实施步骤（未来执行，本次不做）

1. 接好 USB-TTL（CH340 已在 `/dev/ttyUSB0`，但当前收不到数据，
   需排查 TX/RX 交叉与共地），用 Ctrl+C 抢 U-Boot 提示符。
2. 读 `G0_ADDR` / `G0_STRIDE` / VDP 窗口头，记录物理地址、stride、
   尽可能推出分辨率与格式。
3. 在板级 DTS 的 `chosen` 下加 `framebuffer@<addr>` 节点，
   用 `reserved-memory` 保护该区域。
4. 打开 `CONFIG_DRM_SIMPLEDRM=y` + `CONFIG_DRM_FBDEV_EMULATION=y`。
5. 重编镜像，但**先在备用环境验证**（或保留回滚镜像），
   刷入后看 `/dev/fb0` 是否出现、HDMI 画面是否变化。
6. 若成功：可进一步跑 fbcon（控制台上屏）或把 lima 渲染结果刷到 fb0。

## 当前结论

**可行，但卡在串口。** 静态研究已把寄存器偏移、内核配置、DTS 绑定、
风险点全部厘清，剩下的五个未知参数中三个必须靠 U-Boot 串口 `md.l` 读。
在串口打通之前，不宜猜参数盲改——猜错地址可能踩坏内存，猜错格式会
花屏，而且都无法验证。

## 相关文件

| 用途                | 路径                                                                                                             |
| ------------------- | ---------------------------------------------------------------------------------------------------------------- |
| simplefb 绑定文档   | `mainline-work/kernel-tree/Documentation/devicetree/bindings/display/simple-framebuffer.yaml`                    |
| simpledrm 驱动      | `mainline-work/kernel-tree/drivers/gpu/drm/sysfb/simpledrm.c`                                                    |
| VDP 寄存器定义      | `ec6109u/histb-sdk/source/msp/drv/vo/vdp_v4_0/hal/98mv200/inc/vdp_reg.h`（`G0_ADDR` 0x7010, `G0_STRIDE` 0x701c） |
| 厂商 GFX 设置函数   | `.../vdp_v4_0/hal/98mv200/vdp_hal_gfx.c:VDP_GFX_SetLayerAddr()`                                                  |
| VDP 基址            | `.../vdp_fpga_define.h`：`DISP_BASE_ADDRESS 0xf8cc0000`                                                          |
| U-Boot 读寄存器脚本 | `/home/guigui/uboot_md.py`（当前缺 `md.l 0xf8cc7010` 等命令，需扩展）                                            |

---

## 实施结果：成功出画面（2026-12-03）

## 结论

**HDMI 输出打通了。** 往 `/dev/fb0` 写纯红色，显示器整屏变红；
写纯绿色，整屏变绿。这是本项目第一次让 7.4 主线内核在 HDMI 上真正
输出可控画面。

关键意义：**完全不需要写 VDP 寄存器**，绕开了 TrustZone 门控。

## 三个必须同时满足的条件（缺一不可）

实施过程中连续踩了三个坑，每一个都让 probe 失败或设备节点不出现：

### 坑 1：必须用 `memory-region`，只写 `reg` 无效

第一次只写了 `chosen` 下的 `framebuffer@...` 节点带 `reg`，probe 报：

    simple-framebuffer ...: probe with driver simple-framebuffer failed with error -22

原因在 `simpledrm.c:simplefb_get_memory_of()`：

    err = of_reserved_mem_region_to_resource(of_node, 0, &r);
    if (err)
            return NULL;

它要求节点有一个 `memory-region` 属性指向 `reserved-memory` 下的节点。
拿不到就返回 NULL，后续 `platform_get_resource()` 也失败，最终 -EINVAL。

而且内核会直接告诉你：

    [drm] preferring "memory-region" over "reg" property

修法：framebuffer 节点里加 `memory-region = <&framebuffer_region>;`。

### 坑 2：帧缓冲被内核 SWIOTLB 占用，需要 `reserved-memory`

即使加了 `memory-region` 还不够，因为那块物理内存在内核启动时已经被
划进保留区了：

    /sys/kernel/debug/memblock/reserved:
      3: 0x3aa80000..0x3fbfffff   RSV_KERN

来源是 software IO TLB：

    software IO TLB: mapped [mem 0x3aa80000-0x3ab80000] (1MB)

而帧缓冲 `0x3f69d000-0x3fe85fff` 正好横跨这个区间的尾部。

修法：在根节点加 `reserved-memory` 节点，用 `no-map` 把 bootloader
本来就预留的那 8MB 明确划走：

    reserved-memory {
            #address-cells = <2>;
            #size-cells = <2>;
            ranges;
    
            framebuffer_region: framebuffer@3f69d000 {
                    reg = <0x0 0x3f69d000 0x0 0x7ea000>;
                    no-map;
            };
    };

依据是 bootloader 启动日志里的保留块清单本来就有
`0x3F69D000  0x7EA000` 这一条。

生效后 `/proc/iomem` 显示：

    3f69d000-3fe86fff : reserved

### 坑 3：`CONFIG_FB_DEVICE` 没开，`/dev/fb0` 不会出现

这个坑最隐蔽。simpledrm 已经 probe 成功，dmesg 明确写着：

    [drm] Initialized simpledrm 1.0.0 for chosen:framebuffer@3f69d000 on minor 0
    [drm] fb0: simpledrmdrmfb frame buffer device

但 `/dev/fb*` 就是没有。判据是 `/proc/devices` 里**没有主设备号 29
（fb）这一行**，`/proc/fb` 也是空的。

原因：`CONFIG_DRM_FBDEV_EMULATION=y` 只提供 DRM 内部的 fbdev 模拟层，
真正注册 framebuffer 字符设备需要 `CONFIG_FB_DEVICE`：

    CONFIG_FB_CORE=y
    # CONFIG_FB_DEVICE is not set     <- 缺这个

打开后：

    /dev/fb0                       crw------- 29, 0
    /proc/fb                       0 simpledrmdrmfb
    /proc/devices                  29 fb

## 最终可用的 DTS 片段

    / {
            chosen {
                    framebuffer@3f69d000 {
                            compatible = "simple-framebuffer";
                            memory-region = <&framebuffer_region>;
                            reg = <0x0 0x3f69d000 0x0 0x7e9000>;
                            width = <1920>;
                            height = <1080>;
                            stride = <7680>;
                            format = "a8r8g8b8";
                    };
            };
    
            reserved-memory {
                    #address-cells = <2>;
                    #size-cells = <2>;
                    ranges;
    
                    framebuffer_region: framebuffer@3f69d000 {
                            reg = <0x0 0x3f69d000 0x0 0x7ea000>;
                            no-map;
                    };
            };
    };

## 需要的配置

    CONFIG_DRM=y
    CONFIG_DRM_SIMPLEDRM=y
    CONFIG_DRM_FBDEV_EMULATION=y
    CONFIG_FB_CORE=y
    CONFIG_FB_DEVICE=y          <- 关键，缺它没有 /dev/fb0

## 实测验证

参数（全部来自 sysfs，与 U-Boot 读到的完全一致）：

    /dev/fb0                crw------- 29, 0
    /proc/fb                0 simpledrmdrmfb
    virtual_size            1920,1080
    stride                  7680
    bits_per_pixel          32

写像素验证（ARGB8888 小端，内存字节序 B G R A）：

    perl -e 'print "\x00\x00\xff\xff" x 2073600' > /dev/fb0   # 纯红
    perl -e 'print "\x00\xff\x00\xff" x 2073600' > /dev/fb0   # 纯绿

两次都是**整屏变色**，肉眼确认。写入 8294400 字节（1920×1080×4），
读回逐字节一致。

## 现在能做什么

- `/dev/fb0` 可写，任何能写 framebuffer 的程序都能上屏
- fbcon 可以跑（`/sys/class/graphics/fbcon` 已存在）
- 可以显示文字、图片、自定义图形
- **配合 lima**：GPU 渲染到 renderD128 的离屏缓冲，再 memcpy 到 fb0，
  就能做 GPU 加速的图形输出（lima 已实测可用）

## 仍然存在的限制

- 这是**帧缓冲级**的输出，不是完整的 KMS/DRM 显示驱动：
  没有热插拔检测、不能改分辨率、没有 page flip、没有硬件光标
- VDP 寄存器依然写不进去，所以不能改显示时序/色彩空间/缩放
- 分辨率固定 1920x1080，由 bootloader 决定
- 若 bootloader 在某个环节复位了 VDP，画面会丢失且无法恢复

## 遗留问题：DTS 里残留 DDR52 配置

实施过程中发现当前 DTS 还带着之前 DDR52 实验的配置：

    clk-phase-mmc-ddr52 = <45 45>;
    mmc-ddr-3_3v;

导致 eMMC 跑在 DDR52 而非稳定版 SDR。之前实测 DDR52 有间歇性
`Data timeout, state 3`（见第 19 节），可靠性不如 SDR。
**需要把这两行移除，恢复 SDR。**
