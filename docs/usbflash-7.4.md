# 7.4 主线内核 U 盘强刷包

把已验证的 `usbflash-debian11` 强刷包（DDR blob 已适配 mv2dma 板型、
backup 分区里是 Debian 11 rootfs）的  `mv200/hi_kernel.bin` 换成
**Linux 7.4.0-rc4 主线内核**，得到可直接刷入的 7.4 系统包。

## 构建

    python3 tools/build_usbflash_7_4.py \
        --kernel /path/to/kernelA.bin \
        --out /home/guigui/usbflash-7.4

脚本会：
1. 校验内核能放进 40 MiB 的 kernel 分区（`0x14000` 扇区）
2. 克隆基础包
3. 替换 `mv200/hi_kernel.bin`
4. 校验两个 `bootargs.bin` 的 CRC32（U-Boot 刷机前会检查，不对就中断）
5. 打印内核的 SHA-256 前缀，便于和文档对照

最后打印完整文件清单。把输出目录**里面的内容**拷到 FAT32 U 盘根目录，
保持 `mv200/` 结构。

## 内核要求

内核的 bootargs 必须匹配目标 rootfs。对 eMMC p9 上的 Debian 11：

    root=/dev/mmcblk0p9 rootfstype=ext4

校验方法：

    dtc -I dtb -O dts <kernel> 2>/dev/null | grep -o 'root=[^ ]*'

注意 7.4 的 bootargs 是**内嵌在 DTB** 里的：vendor U-Boot 通过 ATAGS 传
cmdline，但 relocate stub 只搬 DTB、不合并 ATAGS，所以内核只能读 DTB 里
那份。p2 分区的 bootargs 对 7.4 实际不生效（保留着无害）。

## 刷完得到什么

| 能力            | 状态                                    |
| --------------- | --------------------------------------- |
| 内核            | Linux 7.4.0-rc4（主线，全内建驱动）     |
| 系统            | Debian 11 bullseye                      |
| USB 两口识别    | PHY 用 MV200 真值，12/12 插拔零错误     |
| HDMI 输出       | simple-framebuffer，1920x1080 ARGB8888  |
| HDMI 文字控制台 | fbcon 240x67（`console=tty0`）          |
| 3D GPU          | lima / Mali-450，`/dev/dri/renderD128`  |
| 温度传感器      | `/sys/class/thermal/thermal_zone0/temp` |
| eMMC            | DDR52，读 83.9 MB/s                     |

## 为什么 rootfs 是 Debian 11 而不是 fnOS

强刷流程的分区布局是硬约束：

    flashpartitiont=mmc write.ext4sp 0x0 0x1000000 0x3b000 0x100000

backup 分区只有 `0x100000` 扇区 = **512 MB**。recovery 脚本从里面解压：

    gunzip -c /backup/backup-$arch.gz | dd of=/dev/mmcblk0p9 conv=fsync
    resize2fs /dev/mmcblk0p9

- Debian 11 rootfs 压缩后 **322 MB** → 放得下
- fnOS rootfs 压缩后约 **1.7 GB** → 放不下

而且 `resize2fs` 只认 ext4；fnOS 是 btrfs，即使塞进去这一步也会失败
（虽然 dd 已经把数据写进 p9 了）。

要把 fnOS 放上 eMMC，需要改分区表扩大 backup、重算 `bootargs.bin` 的 CRC、
并让 recovery 跳过 `resize2fs`——这是另一件事，本包不做。

## 刷机步骤

1. U 盘 FAT32、USB2.0；包内容拷到根目录，保持 `mv200/` 结构
2. **务必接网线**（盒子网口 → 路由器 LAN 口）
3. 关电源 → 短接 RN14 → 开电源 → **5 秒后放开短接**
4. 全程黑屏正常，等 5-8 分钟
5. 出现画面后静置 5-8 分钟初始化
6. SSH：`root` / 密码 `histb`，或预装公钥 `pi-agent-nas-access`

## 包内文件

| 文件                                                | 说明                                               |
| --------------------------------------------------- | -------------------------------------------------- |
| `fastboot.bin`                                      | 884224 字节，6 套 DDR blob 全部适配 mv2dma         |
| `bootargs.bin`                                      | 刷机命令环境，CRC 已校验                           |
|  `mv200/hi_kernel.bin`                               | **7.4 内核**（唯一替换的文件）                     |
| `mv200/www_ecoo_top.ext4`                           | backup 分区，含 `backup-64.gz`（Debian 11 rootfs） |
| `mv200/recoverybox64.ext4`                          | 恢复系统                                           |
| `mv200/bootargs.bin`                                | 日常启动参数，CRC 已校验                           |
| `mv200/baseparam.img` / `pq_param.bin` / `logo.img` | 显示参数                                           |
| `mv200/fastboot.bin`                                | 写入 eMMC fastboot 分区                            |

## 一个已知的包内怪现象

强刷流程里有一句：

    loadfilet=... fatload usb 0 0x1000000 mv200/www_ecoo_top.ext4; crc32 1000000 cb5f2a0

`crc32 <addr> <count>` 的第二个参数是字节数，`0xcb5f2a0` = 213,250,720 字节，
但 `www_ecoo_top.ext4` 实际是 387,856,556 字节——**对不上**。

原版 `usbflash-debian11` 也是这样，而它实测能刷成功，说明这个校验实际上
不阻塞流程（可能是这个 U-Boot 的 crc32 实现只打印结果、不比较，或者
参数含义与上游不同）。本包保持原样未改。

## 回滚

换回 4.4 内核即可：

    python3 tools/build_usbflash_7_4.py \
        --kernel /home/guigui/usbflash-debian11/mv200/hi_kernel.bin \
        --out /home/guigui/usbflash-4.4

（4.4 内核 24,578,474 字节，同样放得进 40 MiB 分区。）
