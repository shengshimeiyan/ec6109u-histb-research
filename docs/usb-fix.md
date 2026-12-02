# EC6109-U (Hi3798MV200) 7.4 主线内核 USB 修复

实测通过：**12/12 插拔全成功，零 USB 错误**，两个物理口都覆盖。

## 三个独立问题

| # | 问题                                 | 症状                               | 影响                            |
| - | ------------------------------------ | ---------------------------------- | ------------------------------- |
| 1 | USB2 PHY 表填了 **MV300** 的芯片参数 | `error -71`、`unable to enumerate` | USB2 口的 U 盘/WiFi 时好时坏    |
| 2 | `HST_PHY` 时钟被 DTS 覆盖挤掉        | CRG46 bit4 无人使能                | PHY 缺参考时钟                  |
| 3 | `hisi-femac` 日志无限刷屏            | 80 行/秒                           | dmesg 30 秒被冲满，USB 日志全丢 |

问题 3 是**排查障碍本身** —— 没有它，问题 1、2 的日志根本留不下来。

---

## 问题 1：PHY 表用了 MV300 的值

### 文件
`drivers/phy/hisilicon/phy-hisi-inno-usb2.c`

### 错误值
    static const struct hisi_inno_phy_setup_step hisi_inno_phy_mmio_setup[] = {
    	{ 0x02, 0x6c, 2000 },
    	{ 0x00, 0x18, 2000 },
    	{ 0x04, 0xd7,   20 },
    	{ 0x1d, 0x1e,   20 },
    	{ 0x1f, 0x6e,   20 },
    };

这五个值 `0x6c/0x18/0xd7/0x1e/0x6e` 来自厂商
`clk-hiusb2.c:inno_phy_config_2p()` 的 **`_HI3798MV300` 分支**。

### 厂商源码里的两个分支（权威）

`histb-sdk/source/kernel/linux-4.4.y/drivers/hisilicon/clk/hi3798mv2x/clk-hiusb2.c`：

    if (chipid == _HI3798MV200) {              /* 0x0037986200 —— 本板 */
            writel(0x1c, regbase);
            writel(0x14, regbase + 0x78);
            writel(0x1b, regbase + 0x28);
            writel(0x7,  regbase + 0x18);
            writel(0x92, regbase + 0x14);
            writel(0x1c, regbase + 0x400);          /* port1 只有两条 */
            writel(0x1b, regbase + 0x400 + 0x28);
    } else if (chipid == _HI3798MV300) {       /* 0x0037980210 */
            writel(0x6c, regbase + 0x08);        /* eye height 450mv */
            writel(0x18, regbase);               /* pre-emphasis */
            writel(0xd7, regbase + 0x10);        /* disconnect 562.5mv */
            writel(0x1e, regbase + 0x74);        /* slew rate */
            writel(0x6e, regbase + 0x7c);        /* second handshake */
    }

`cputable.h`：
    #define _HI3798MV200   0x0037986200ULL
    #define _HI3798MV300   0x0037980210ULL

### 索引换算成立（独立验证）

厂商用**字节偏移**，主线用 **32-bit word 索引**，`offset / 4`：

- 厂商 `writel(0x4, regbase + 0x18)` → 0x18÷4 = word `0x06` = `0x4`
- 主线 `hisi_inno_phy_write_reg(port0, 0x06, PHY_CLK_ENABLE)` → word `0x06` = `0x4`

同一个寄存器同一个值，换算无误。

### 修复后的表

    struct hisi_inno_phy_setup_step {
    	u32 addr;
    	u32 data;
    	u32 delay_us;
    	u8 port;	/* port index, or INNO_PHY_ALL_PORTS */
    };
    
    #define INNO_PHY_ALL_PORTS	0xff
    
    static const struct hisi_inno_phy_setup_step hisi_inno_phy_mmio_setup[] = {
    	/* port 0 */
    	{ 0x00, 0x1c, 20, 0 },
    	{ 0x1e, 0x14, 20, 0 },
    	{ 0x0a, 0x1b, 20, 0 },
    	{ 0x06, 0x07, 20, 0 },
    	{ 0x05, 0x92, 20, 0 },
    	/* port 1 —— 厂商只写这两条 */
    	{ 0x00, 0x1c, 20, 1 },
    	{ 0x0a, 0x1b, 20, 1 },
    };

遍历逻辑需支持「指定端口」：

    if (step->port == INNO_PHY_ALL_PORTS) {
    	for (i = 0; i < priv->num_ports; i++)
    		hisi_inno_phy_write_reg(priv, i, step->addr, step->data);
    } else if (step->port < priv->num_ports) {
    	hisi_inno_phy_write_reg(priv, step->port, step->addr, step->data);
    }

> 注意：原代码把整张表对每个端口都刷一遍。MV200 分支里 port1 只有
> `0x00` 和 `0x0a`，多写 `0x05/0x06/0x1e` 属于越界配置。

### 访问方式不用改

MV200 没有 test port，寄存器直接映射，现有代码已正确：

    if (priv->type == PHY_TYPE_2) {
    	/* one 32-bit word per 8-bit register, port 1 at +0x400 */
    	writel(data, priv->mmio + port * 0x400 + addr * 4);
    	return;
    }

---

## 问题 2：HST_PHY 时钟被 DTS 挤掉

### 文件
`arch/arm64/boot/dts/hisilicon/hi3798mv200-ec6109u.dts`

### 错误的覆盖
    &ehci {
    	clocks = <&crg HI3798MV200_USB2_BUS_CLK>,
    		 <&crg HI3798MV200_USB2_48M_CLK>,     /* 冗余 */
    		 <&crg HI3798MV200_USB2_UTMI0_CLK>,
    		 <&crg HI3798MV200_USB2_UTMI1_CLK>;   /* MAX_CLKS=4，挤掉 HST_PHY */
    	clock-names = "bus", "48m", "utmi0", "utmi1";
    };

原注释的理由是「dtsi 只列了 BUS / 12M / 48M，漏掉 HST_PHY 与 UTMI」，
但 `hi3798mv200.dtsi:871-874` 实际列的是 `BUS + HST_PHY + UTMI0 + UTMI1`
—— 注释描述的是一份**并不存在**的旧版内容。

两个具体后果：

1. `HST_PHY`（CRG46 bit4）在整棵树里**只**被 dtsi 的 ehci 节点引用一次。
   覆盖后没有任何节点引用它 → bit4 无人使能。
2. 加进来的 `48M` 是**冗余**的：它已由 ohci 节点（`BUS+12M+48M`）引用，
   clk 框架对同一个 gate clk 对象做 refcount，多一个使用者毫无额外效果。

### 修复
    &ehci {
    	clocks = <&crg HI3798MV200_USB2_BUS_CLK>,
    		 <&crg HI3798MV200_USB2_HST_PHY_CLK>,
    		 <&crg HI3798MV200_USB2_UTMI0_CLK>,
    		 <&crg HI3798MV200_USB2_UTMI1_CLK>;
    	clock-names = "bus", "phy", "utmi0", "utmi1";
    };

即恢复 dtsi 原本的分配。时钟 ID 已验证：BUS=63、HST_PHY=67、UTMI0=68、UTMI1=69。

### 厂商的时钟模型（为什么厂商没这问题）
厂商把整个 `PERI_CRG46_USB2CTRL` 寄存器当成「一个时钟」，ehci 和 ohci
都引用它，`hiclk_enable_usb2()` 一次置起 **bit0..6 全部 7 位**：

    reg |= (USB2_BUS_CKEN | USB2_OHCI48M_CKEN | USB2_OHCI12M_CKEN
          | USB2_OTG_UTMI_CKEN | USB2_HST_PHY_CKEN
          | USB2_UTMI0_CKEN | USB2_UTMI1_CKEN);

不存在单边漏使能。主线拆成逐位门控后，就必须保证每个门控都有消费者。

> 附带：`OTG_UTMI`（bit3）目前仍无任何节点引用。本次未处理，若后续
> 仍遇不稳，下一个候选就是它（可在 clk 驱动标 `CLK_IS_CRITICAL`）。

### 关于 OHCI「frame counter not updating」

`drivers/usb/host/ohci-hcd.c:856` 的判定条件是 **`active_cnt > 0`**：

    if (frame_no == ohci->prev_frame_no) {
            for (i = 0; i < ohci->num_ports; ++i) {
                    tmp = roothub_portstatus(ohci, i);
                    if ((tmp & RH_PS_PES) && !(tmp & RH_PS_PSS))
                            ++active_cnt;
            }
            if (active_cnt > 0) {
                    ohci_err(ohci, "frame counter not updating; disabled\n");
                    goto died;
            }
    }

所以这个 bug 的**必然表现**是「插着全速设备才掉、空口永远不报」——
与实测「蓝牙适配器掉线、WiFi 和 U 盘不受影响」精确吻合。

---

## 问题 3：hisi-femac 日志刷屏（含两个死循环）

### 文件
`drivers/net/ethernet/hisilicon/hisi_femac.c`

### 现象
    [  86.001952] hisi-femac f9c30000.ethernet eth0: xmitq_cnt_inuse=0, tx_fifo_used=4
实测 **5 秒增长 397 行**（≈80 行/秒），dmesg 里 1893 行全是它，
**不到 30 秒把 ring buffer 冲满**，启动 86 秒后的日志全部丢失。

### 根因

`tx_fifo_used_cnt` 的不变式是「tail 与 head 之间的条目数」：
`start_xmit` 里 `++`，`xmit_reclaim` 里 `--`。

`xmit_reclaim` 遇到 `skb == NULL` 时只 `break`，**不修正计数器**。
计数器永久失真后，`while (val < priv->tx_fifo_used_cnt)` 在每次回收时
都重新成立 → 每次都重进循环打印一次。

### 修复：从环恢复计数，而非信任硬件值

    if (unlikely(!skb)) {
    	if (net_ratelimit())
    		netdev_warn(dev, "stale tx state: inuse=%d used=%d, resyncing\n",
    			    val, priv->tx_fifo_used_cnt);
    	priv->tx_fifo_used_cnt = CIRC_CNT(txq->head, txq->tail, txq->num);
    	break;
    }

`CIRC_CNT` 定义在 `linux/circ_buf.h`（该文件已 include）。

### 顺带修掉两个真正的死循环

`hisi_femac_free_skb_rings()` 的 rx 与 tx 两个循环都是：

    while (pos != txq->head) {
    	skb = txq->skb[pos];
    	if (unlikely(!skb)) {
    		netdev_err(...);
    		continue;     /* ← pos 从未推进 → 无限循环 */
    	}
    	...
    	pos = (pos + 1) % txq->num;
    }

`skb` 为 NULL 时 `continue` 回到 `while`，`pos` 不变 → **永久自旋 + 全速打印**。
必须推进 `pos`：

    if (unlikely(!skb)) {
    	netdev_warn(priv->ndev, "NULL rx skb at %u, head=%u\n", pos, rxq->head);
    	pos = (pos + 1) % rxq->num;
    	continue;
    }

---

## 验证结果

### 7.4 主线内核压测（修复后）

    插入尝试总数     : 12
    成功挂载 sdX     : 12
    USB 相关错误行   : 0
    
    USB2口 (4-1, EHCI) : 8 次   全成功
    USB3口 (1-1, xHCI) : 4 次   全成功
    
    枚举耗时: 最小 1.19s / 最大 1.28s / 平均 1.24s
    成功率  : 12/12 = 100.0%

唯一一条「错误」与 USB 无关：
    faux_driver regulatory: Direct firmware load for regulatory.db failed with error -2

### 与 4.4 原厂基线对照

|                       | 4.4 原厂 BSP | 7.4 修复前 | 7.4 修复后       |
| --------------------- | ------------ | ---------- | ---------------- |
| 成功率                | 15/15 (100%) | 频繁失败   | **12/12 (100%)** |
| `error -71`           | 0            | 反复       | **0**            |
| `unable to enumerate` | 0            | 有         | **0**            |
| 枚举耗时              | ~1.1s        | 不稳       | **1.24s**        |
| femac 刷屏            | 无           | 80 行/秒   | **0**            |

### 相关日志

    [   97.927908] usb 4-1: new high-speed USB device number 2 using ehci-platform
    [   98.072110] usb 4-1: New USB device found: idVendor=1221, idProduct=3234
    [   98.074080] usb-storage 4-1:1.0: USB Mass Storage device detected
    [   99.100996] sd 0:0:0:0: [sda] 4096000 512-byte logical blocks: (2.10 GB/1.95 GiB)
    [   99.133748] sd 0:0:0:0: [sda] Attached SCSI removable disk
    [  100.275351] FAT-fs (sda1): Volume was not properly unmounted.

挂载与读取均已验证（`/mnt/usb`，读出 408M 内容）。

---

## 附带修复：根分区只读

7.4 下 `/` 挂载为 `ro,relatime`，因为 `/etc/fstab` 只有 `tmpfs /tmp` 一行，
`systemd-remount-fs.service` 空转。4.4 下因 vendor init 重挂而不显。

    mount -o remount,rw /
    echo "/dev/mmcblk0p9  /  ext4  defaults,noatime  0  1" >> /etc/fstab

已在设备上完成，重启后保持 `rw,noatime`。

---

## 踩坑记录

- **总线编号不稳定**：同一台盒子，两次启动 `usb3`/`usb4` 分别对应
  EHCI/OHCI 与 OHCI/EHCI。任何脚本必须用 DEVPATH 匹配
  `f9880000`/`f9890000`，不能写死 `usbN`。
- **`mkimage` 缺失会让 `make uImage` 失败**：`apt install u-boot-tools`。
  注意 `make ... | tail` 会吞掉退出码，必须看输出里有没有
  `"mkimage" command not found`。
- **这处 MV300 错值曾被写进 skill 的 pitfalls**（记作
  「hataketsu 在真机上验证过的写法：0x02=0x6c、0x00=0x18…」），
  但那组值实际来自 `hi3798mv300-mainline` 项目，是 MV300 芯片的参数。
  修复时两份都要改。

## 文件清单

| 文件                                                    | 改动                                                                           |
| ------------------------------------------------------- | ------------------------------------------------------------------------------ |
| `drivers/phy/hisilicon/phy-hisi-inno-usb2.c`            | PHY 表换 MV200 真值；支持按端口写                                              |
| `arch/arm64/boot/dts/hisilicon/hi3798mv200-ec6109u.dts` | ehci 时钟 `48M` → `HST_PHY`；bootargs 改 `root=/dev/mmcblk0p9 rootfstype=ext4` |
| `drivers/net/ethernet/hisilicon/hisi_femac.c`           | 计数器重同步 + 两处 NULL skb 死循环                                            |

## 回滚

`/home/guigui/rollback-44/` 保留了刷机前的 4.4 分区镜像：

| 文件                     | 内容                  | md5                                |
| ------------------------ | --------------------- | ---------------------------------- |
| `p6_4.4_backup.bin`      | p6 内核分区（4.4.35） | `3e7bc55a29e4a1f7dbc89a491871585c` |
| `p2_bootargs_backup.bin` | p2 bootargs 分区      | `4cb6f95d0840ecd6ada3de7542356635` |

    # 恢复到 4.4（只写内核分区，bootargs 分区不动）
    dd if=p6_4.4_backup.bin of=/dev/mmcblk0p6 bs=1M conv=fsync
