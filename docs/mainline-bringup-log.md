# rootfs 侧改动（不在内核镜像里，重装系统后需重做）

## 1. 根分区可写
`/etc/fstab` 里原本只有 `tmpfs /tmp`，没有根分区条目，
导致 `systemd-remount-fs.service` 空转、`/` 一直是只读。追加：

    /dev/mmcblk0p9  /  ext4  defaults,noatime  0  1

## 2. 去掉「日志写 U 盘」调试服务
`dumplog.service`（`Before=multi-user.target`、`TimeoutStartSec=180`）是
没有串口时的调试手段，会把开机卡 3 分钟：

    systemctl disable dumplog.service
    # 并从 sysinit.target.wants 移除

## 3. 无线网卡固件 + 自动重绑
`mt7601u` 是内建驱动，probe 发生在 rootfs 挂载前，拿不到固件：

    mkdir -p /lib/firmware
    # 放入 mt7601u.bin (45412 字节)
    # 从 https://raw.githubusercontent.com/RPi-Distro/firmware-nonfree/master/mediatek/mt7601u.bin

并安装 oneshot 服务在 rootfs 就绪后重绑：
`/usr/local/sbin/mt7601u-rebind.sh` + `/etc/systemd/system/mt7601u-rebind.service`
（`After=local-fs.target`，遍历 /sys/bus/usb/devices 找 148f 设备并 bind）

## 4. 串口登录（保留）
`getty@ttyAMA0.service` 已启用，提供不依赖网络的登录通道。
不要换成 `serial-getty@ttyAMA0`：它依赖 `dev-ttyAMA0.device`，
精简系统的 udev 不打标签，会起不来。

## 5. DNS（盒子自身 DNS 曾失效）
`systemd-resolved` 空转导致 `Temporary failure resolving`。
停用它并把 `/etc/resolv.conf` 写成实体文件（含 nameserver）。

## 实测结果（重启后自动生效）
启动 34 秒 / 有线 OK / TF OK / U盘 OK / 无线 phy1 / OHCI OK / 失败单元 0

## 6. WiFi 连接配置（已验证可用）
`/etc/wpa_supplicant/wpa_supplicant-wlan0.conf`：

    ctrl_interface=/run/wpa_supplicant
    network={
        ssid="101"
        psk=<64位十六进制 PSK 哈希>
    }

手动连接：

    ip link set wlan0 up
    wpa_supplicant -B -i wlan0 -c /etc/wpa_supplicant/wpa_supplicant-wlan0.conf
    dhclient wlan0

注意：eth0 与 wlan0 在同一网段（192.168.1.0/24），默认路由默认只在 eth0。
要让流量走无线，需调整 metric：

    ip route del default via 192.168.1.1 dev eth0
    ip route add default via 192.168.1.1 dev eth0 metric 500
    ip route add default via 192.168.1.1 dev wlan0 metric 100

### MT7601U 实测数据
- 关联：SSID 101，信道 6 (2437MHz)，信号 -27 dBm
- 协商速率：RX 65.0 MBit/s (MCS7) / TX 52.0 MBit/s (MCS5)
- DHCP：192.168.1.9/24
- 网关 ping：0% 丢包，avg 5.3ms
- 外网 ping 223.5.5.5：0% 丢包，avg 16.8ms
- HTTP 下载：438 KB/s

## 7. TP-LINK 无线网卡（Realtek RTL8710BU 芯片）

### 问题 1：零 CD 模式（设备 ID 0bda:1a2b → 0bda:b711）
网卡冷启动先枚举成 U 盘（`0bda:1a2b`，产品名 "DISK"，Interface Class=08），
必须发 SCSI eject 才变成 WiFi 设备（`0bda:b711`）。开机不会自动切换。

    apt-get install usb-modeswitch usb-modeswitch-data
    cat > /etc/udev/rules.d/99-realtek-modeswitch.rules <<'EOR'
    ACTION=="add", SUBSYSTEM=="usb", ATTR{idVendor}=="0bda", ATTR{idProduct}=="1a2b", RUN+="/usr/sbin/usb_modeswitch -v 0bda -p 1a2b -K"
    EOR

注意 `-K`（SCSI eject）有效，`-R`（reset）无效。
切换后设备号变 0bda:b711，产品名变 "802.11n WLAN Adapter"，接口类变 ff。

### 问题 2：缺固件
芯片是 RTL8710BU（rtl8xxxu 驱动），需要 rtlwifi/rtl8710bufw_UMC.bin：

    mkdir -p /lib/firmware/rtlwifi
    curl -o /lib/firmware/rtlwifi/rtl8710bufw_UMC.bin \
      https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain/rtlwifi/rtl8710bufw_UMC.bin
    # 22654 字节, md5 8d52a29092895cd06122518890ecc479

缺固件时 dmesg 报：`Direct firmware load ... failed with error -2` /
`probe with driver rtl8xxxu failed with error -11`

### 注意：接口名
systemd 可预测命名会把它改成 `wlxf46d2fb5d610`，不是 wlan0。
找无线接口用：`for i in /sys/class/net/*/; do [ -d $i/wireless ] && basename $i; done`

### 实测
SSID 101，信道 6，-32 dBm，RX 65.0 MBit/s MCS7 / TX 39.0 MBit/s MCS4，
DHCP 192.168.1.11，外网 ping 0% 丢包，HTTP 下载 200 成功。

## 8. USB 蓝牙（CSR 0a12:0001）

内核原本 `CONFIG_BT=m` / `CONFIG_BT_HCIBTUSB=m`，但盒子**没有 /lib/modules**，
模块加载不了，`/sys/class/bluetooth` 永远是空的。已改为内建：

    CONFIG_BT=y  CONFIG_BT_HCIBTUSB=y  CONFIG_BT_RFCOMM=y  CONFIG_BT_HCIUART=y

结果：btusb 绑定 3-1:1.0 / 3-1:1.1，hci0 起来，
BD Address 04:7F:0E:57:6D:21，hciconfig 显示 UP RUNNING，零错误。

    apt-get install --no-install-recommends bluez    # 提供 hciconfig/bluetoothctl
    rfkill unblock bluetooth; hciconfig hci0 up

dmesg 里 `CSR: Unbranded CSR clone detected; adding workarounds` 是正常的，
这类克隆芯片都这样。**不支持 BLE 4.0**（`hcitool lescan` 报 Input/output error），
经典蓝牙（SPP/A2DP/HID）可用。

## 9. OHCI 控制器间歇性死亡 → 已用端口分配规避

### 最终方案（已验证 3/3 次启动稳定）

    USB3 口（xHCI 1-1）  →  蓝牙适配器 (0a12:0001, 12Mbps 全速)
    USB2 口（EHCI 3-1/4-1）→  TP-LINK 网卡 (0bda:b711, 480Mbps 高速)

三次重启：蓝牙始终 1-1@12M、网卡始终 EHCI@480M、hci0 与 wlxf46d2fb5d610
都在、`HC died` 全为 0。OHCI 完全不被使用，间歇性死亡问题不再触发。

### 结论：把蓝牙适配器插 USB3 口（xHCI）即可完全绕开。实测正常。
xHCI 原生支持全速设备（不需要伴随控制器），蓝牙在 xHCI 上
hci0 UP RUNNING、复位正常、RX/TX 零错误、runtime=active 不挂起。
配合 WiFi 网卡插 USB2 口（高速走 EHCI），OHCI 完全不被使用，问题不发生。

以下为排查记录。

约 1/4 的启动里，OHCI 控制器在开机约 15 秒后死掉：

    ohci-platform f9880000.usb: frame counter not updating; disabled
    ohci-platform f9880000.usb: HC died; cleaning up
    usb 3-1: USB disconnect, device number 2

影响：挂在 USB2 口上的**全速设备**（蓝牙适配器）掉线。
不影响高速设备（WiFi 在 xHCI，U 盘在 EHCI）和网络。

已排除：
- 时钟：clk_u2_48m 使能 2 次、48000000Hz、prepared=Y，正常
- autosuspend：蓝牙设备一直 runtime=active，未挂起
- probe 顺序：成功/失败与 OHCI/EHCI 谁先 probe 无关
- 复位共享：两个驱动都只用 reset_control_deassert()，不会互相拉低
- PHY 写入地址：port*0x400 + addr*4，与反汇编一致

已尝试未解决：把 PHY 初始化序列改成每个控制器只跑一次（原代码按端口跑两遍）。

复现判定：`dmesg | grep -c "HC died"`，1 表示这次启动失败了。

**规避方案**：蓝牙适配器插 USB3 口（xHCI 原生支持全速设备，完全不过 OHCI），
WiFi 网卡插 USB2 口（高速，走 EHCI）。这样 OHCI 不被使用，问题不发生。


## 10. USB2 热插拔：已用 udev 规则修复（不改内核）

### 症状
开机后往 USB2 口（EHCI/OHCI）插入设备，端口状态一直 `not attached`，
dmesg 无任何事件，必须 unbind/bind 控制器才认出来。xHCI 口热插拔正常。

### 根因（有实测证据）
1. **根 hub 被 runtime PM 自动挂起**：空闲即挂起，其 status URB 随之撤销。
   `usb_hcd_poll_rh_status()` 在 `hcd->status_urb == NULL` 时只执行
   `set_bit(HCD_FLAG_POLL_PENDING)`，**变化不会送到 hub 线程**。
   xHCI 根 hub 因为有设备所以一直 `active`，这就是它正常的原因。
2. **硬件从不置 PCD**：实测 `USBSTS = 0008 FLR`（无 PCD），而
   `PORTSC = 001803 CSC CONNECT`（CSC 已置）。所以也不能靠端口变化中断。

手动 `echo on > .../usb4/power/control` 后，端口变化立刻被处理
（CSC 被清除），证明通知链路本身是通的，缺的只是"根 hub 别睡着"。

### 解法（只用 udev，不动内核）
`/etc/udev/rules.d/99-usb2-root-hub-awake.rules`：

    ACTION=="add|change", SUBSYSTEM=="usb", DEVPATH=="*/f9880000.usb/usb[0-9]*", ATTR{power/control}="on"
    ACTION=="add|change", SUBSYSTEM=="usb", DEVPATH=="*/f9890000.usb/usb[0-9]*", ATTR{power/control}="on"

`f9880000.usb` = OHCI，`f9890000.usb` = EHCI。用 DEVPATH 匹配控制器平台
设备，避免 `usbN` 编号每次启动变化。

### 实测结果（已验证）
拔插后 8 秒内全自动完成，全程无需人工：

    usb 4-1: new high-speed USB device number 4 using ehci-platform
    usb 4-1: idVendor=0bda, idProduct=1a2b  Product: DISK     ← 零CD模式
    usb 4-1: USB disconnect                                   ← udev 规则切换
    usb 4-1: new high-speed USB device number 5
    usb 4-1: idVendor=0bda, idProduct=b711  802.11n WLAN Adapter
    RTL8710BU ... Firmware revision 16.0                      ← 固件加载
    rtl8xxxu 4-1:1.0 wlxf46d2fb5d610: renamed from wlan0

通过热插拔进来的网卡实测可用：SSID 101 / -31 dBm / 65↓ 39↑ MBit/s /
IP 192.168.1.11 / 外网 0% 丢包 / HTTP 下载 200。

重启后规则自动生效（`usb3`/`usb4` 均为 `active/on`），两个设备正常枚举。

### 排查中踩的坑（重要）
- **`if (pdata == &ehci_platform_defaults && dev->dev.of_node)` 这个块在本板
  永不执行**，往里加代码不会生效。判据：`/sys/bus/usb/devices/usb4/power/control`
  若是 `auto` 而非 `on`，说明块内 `pm_runtime_forbid()` 没跑到。
- **改 `ehci-platform.c` 时误删了 `has-transaction-translator` 的判断头**，
  使 `hcd->has_tt = 1;` 变为无条件执行。`has_tt` 一置上，USB 核心会让 EHCI
  自己枚举全速设备而不交给伴随 OHCI，出现
  `new full-speed USB device ... using ehci-platform` + `error -71`。
  这个现象一度被误判成"供电余量不足"。已回退，`ehci-platform.c` 为原版。
- 因此 `ehci-platform.c` 和 PHY 驱动现在都**没有任何本项目新增改动**，
  热插拔能力完全来自上面那条 udev 规则。

### 其他项目检索结论
- `hataketsu/hi3798mv300-mainline`（唯一的主线移植参考）：**无**任何
  EHCI/根 hub/热插拔补丁，只有 PHY setup 序列那个补丁。
- `glinuz/hi3798mv100`、`07bug/HiSTBLinuxV100R005C00SPC060`、
  `teasiu/hi-op`：均为厂商 4.4 内核 SDK 或 OpenWrt 构建配置，
  USB 驱动体系不同，不适用。
- 上游内核无 Hi3798MV200 EHCI 的热插拔 workaround。
- 结论：**无现成方案可抄**，本 udev 规则是本项目自行定位后得出的解法。


## 12. 蓝牙配对：可被发现 + 可配对（无头设备必须装 agent）

### 症状
手机能搜到设备，点配对就失败。bluetoothd 日志：

    src/device.c:new_auth() No agent available for request type 2
    device_confirm_passkey: Operation not permitted

`request type 2` = SSP 的 ConfirmPasskey（数字比对）。手机要求盒子确认一个
六位码，而盒子上没有注册配对代理，bluetoothd 无处转发，只能拒绝。
`bluetoothctl` 只在**交互式**运行时自带 agent，写成服务/脚本时没有。

### 解法
1. 配对代理（关键）：

       apt-get install bluez-tools        # 提供 /usr/bin/bt-agent
       # /etc/systemd/system/bt-agent.service
       [Service]
       Type=simple
       ExecStart=/usr/bin/bt-agent --capability=NoInputNoOutput
       Restart=on-failure
       [Install]
       WantedBy=multi-user.target

   `NoInputNoOutput` 让 SSP 降级为 Just Works，无头设备不需要确认码。
   启动后日志应出现 `Agent registered` / `Default agent requested`。

2. 名字 / 可发现 / 可配对（`/usr/local/sbin/bt-discoverable.sh`）：

       hciconfig hci0 up
       hciconfig hci0 class 0x000104          # 电脑/桌面，否则 class 为 0
       hciconfig hci0 piscan
       bluetoothctl power on
       bluetoothctl system-alias histb-nas
       bluetoothctl discoverable-timeout 0    # 默认 180 秒后自动关闭可发现
       bluetoothctl discoverable on
       bluetoothctl pairable on               # 必须在 discoverable 之后，否则被清掉

   注册成 `bt-discoverable.service`（oneshot，`After=bluetooth.service`）。
   同时 `/etc/bluetooth/main.conf` 里设 `Name = histb-nas`、`Class = 0x000104`。

3. 让已配对设备免重复配对：

       bluetoothctl trust <MAC>

### 验证
    bluetoothctl devices            # 能看到设备
    bluetoothctl info <MAC>         # Paired: yes / Trusted: yes
    ls /var/lib/bluetooth/*/<MAC>/info   # 含 [LinkKey] Key=...

实测两台手机配对成功，链路密钥已持久化到 `/var/lib/bluetooth/`。

### 注意
- `hciconfig hci0 up/reset` 之后 name 和 class 会被控制器重置，所以脚本里要重设。
- 本模块不支持 BLE（`hcitool lescan` 报 `Set scan parameters failed`，
  dmesg 里 `Opcode 0x2037 failed: -38` = ENOSYS）。手机蓝牙设置里的普通扫描
  走经典 inquiry，不受影响。
- 只有经典蓝牙：能发现、配对、连接，但**不能出声**——裁剪内核时 `CONFIG_SND`
  关掉了，要做蓝牙音箱需另加 ALSA/A2DP sink。


## 13. DRM/HDMI 显示输出：已启用，VDP 已救活，但还没出画面

### 已启用
- 内核：`CONFIG_DRM=y`、`CONFIG_DRM_HISTB_VDP=y`、`CONFIG_DRM_HISTB_HDMI=y`
  （体积 22.28MB → 21.88MB 级别只增 ~648KB，40MB 分区余量充足）
- DTS：`&vdp`、`&hdmi` 均 `status = "okay"`
- `CONFIG_DRM_LOAD_EDID_FIRMWARE=y` + `CONFIG_EXTRA_FIRMWARE="edid/xmi.bin"`
  + 内核参数 `drm.edid_firmware=HDMI-A-1:edid/xmi.bin`
  （EDID 必须编进内核：连接器 0.4s 就 probe，早于 rootfs 挂载）

结果：`/dev/dri/card0` 出现，连接器 `card0-HDMI-A-1` 检测到显示器（HPD 正常），
EDID 读出 20 个模式（首选 3440x1440@50，另有 1920x1080@60 等）。

### 关键修复：CRG54 bit30 不是"释放 VOU"，而是把 VOU 按在复位里
症状：VDP 寄存器文件读回全 0，`vblank wait timed out`，TMDS 时钟不配置。

排查路径（都留下了否证）：
- CRG54 写入有效？——读回与写入一致，✅ 排除
- CRG54 值不对？——强制写成 vendor 值 `0x400d0019`，仍读 0，✅ 排除
- CRG `0x34c` bit29（VOU 复位）极性反了？——清除/置位两种极性都试，仍读 0，✅ 排除
- 电源域？——DT 无 power-domain，内核无 hisi genpd，✅ 排除

**决定性证据来自厂商 fastboot**：在 U-Boot 提示符下用 `md.l` 直接读物理内存：

    fastboot# md.l 0xf8cc0000 8
    f8cc0000: 8380000b 03000177 00000000 00000000    ← VDP 窗口有响应
    fastboot# md.l 0xf8a220d8 1
    f8a220d8: 8601004d                              ← bit4=0, bit30=0
    fastboot# md.l 0xf8a2234c 1
    f8a2234c: 01307fcf                              ← 与我们完全相同

对比发现我们唯一的差异是 `reset_release()` 会**置起** `CRG54_VOU_SRST_REQ (bit30)`。
改成**清除**后：

    vdp4mark: resumed, VOCTRL 8380000b   ← 与 U-Boot 的 0x8380000b 一字不差

VDP 中断从 0 变成有效，时序寄存器被正确编程，`vblank wait timed out` 消失。
驱动原注释判断反了（它认为该位含义与 reset 框架的 assert 相反）。

### 仍未出画面（下一步方向）
点屏后 `intf`（`MV310_INTF_HDMI_CTRL` 0xc600）仍读 0，而驱动在
`histb_vdp4_crtc_setup_timing()` 里明明写过 `MV310_INTF_HDMI_RGB`；
同时 `DHD0 CTRL`(0xc200) 读 0，时序值却出现在 `DHD1` 那组偏移上。
说明**驱动对 mv200 的寄存器偏移假设与实际布局不符**（源码注释里能看到它
在 mv200 / mv310 两套 header 之间反复推测）。要继续就得逐寄存器对照重写
这段，属于驱动开发而非配置工作。

### 有用的调试手段（本次总结）
- `/dev/mem` 在本板**读不了 MMIO**（主线与厂商 4.4 内核都是 `Bad address`；
  厂商 busybox 的 dd 还是 32 位偏移，`0xf8cc0000` 直接溢出）。
  要拿硬件基准值，走 U-Boot：断电重启时持续发 Ctrl+C 抢提示符，
  然后用 `md.l <addr> <count>`。脚本见 `/home/guigui/uboot_md.py`。
- 驱动自带的 `vdp4mark` 会打印 `VOCTRL/HD_CTRL/INTMSK`，是判断 VDP 是否活着的
  有效指标；`VDPVERSION1 (0x10)` 在本板**在 vendor 下也读 0**，不是有效判据。
- 想让模式常驻需要 DRM 客户端一直持有 framebuffer；`modetest -s` 退出后
  framebuffer 被移除、CRTC 关闭、中断停止。长期方案是开
  `CONFIG_DRM_FBDEV_EMULATION` 或跑一个 compositor。


### 后续补充：VDP 对本内核「只读不写」（本次停在这里的原因）

现象（探测代码写在两个不同时机，结论一致）：

    probe 阶段（像素时钟未开）：
      写 0xa5a50001 到 0xc204 → 读回 0x00000000
      全范围 0xc000-0xc800 都搜不到该值
    模式设置之后（像素时钟已跑 148.5MHz）：
      写 0x40 到 MV310_INTF_HDMI_CTRL (0xc600) → 读回 0x00000000
      写 0x1a2b0001 到 0xc204 → 读回 0
      0xc400 仍是 bootloader 的 0x80008000

即：**读得到 bootloader 遗留值，写进去的值不生效，且与像素时钟状态无关。**

由此解释了两个现象：
- 不碰 VDP 时屏幕能显示 bootloader 的开机 logo（"小盒子大世界"），
  底部约 1/3 乱码是因为那块 framebuffer 已被内核回收重用。
- 一旦 `modetest` 设模式就"无信号"：VDP 写不进去，但 **HDMI 驱动
  （另一块 0x8ce0000）的写入是有效的**，它重新配置发送器，反而破坏了
  bootloader 原本正常的 TMDS 输出。

两个待验证方向（继续时需要从这里入手）：
1. **影子寄存器/双缓冲**：读返回"生效副本"，写进"工作副本"，
   需要 REGUP 或 VSYNC 才搬过去。`DHD_CTRL_REGUP` 位存在但没触发成功。
2. **安全态保护**：bootloader 在 EL3，可能把 VDP 配成仅安全态可写。

继续需要完整寄存器级逆向，不是一两个实验能收敛的，故本次停在此处。
保留的实际改进：bit30 修复（VDP 从完全不可读变成可读，读数与 vendor 一致）。


## 14. 硬件视频解码（VDEC）：驱动已启用但硬件块不响应，暂缓

### 配置现状
内核已编译进：`CONFIG_MEDIA_SUPPORT=y`、`VIDEO_DEV=y`、`V4L_MEM2MEM_DRIVERS=y`、
`CONFIG_VIDEO_HISTB_VDEC=y`（v5 后端对应 HiVDHV5R6C02，即 hi3798mv200h，
支持 H.264/HEVC/MPEG-2/MPEG-4/H.263，V4L2 **stateless** 接口）。

**DTS 的 `&vdec` 保持 `disabled`**：驱动能加载，但 VDH 块寄存器窗口对本内核
始终读回 0、写入被丢弃，probe 必然超时。打开它只会每次启动白报一个错误。

### 这轮查实并修正的（有实测依据）

**1. 树里那句注释是错的。** 厂商 CRG 头文件
`msp/drv/hdmi/hdmi_2_0/product/hisiv100/regs/hdmi_reg_crg.h` 给出 CRG30 权威布局：

    bit 0    vdh_cken          时钟使能
    bit 1    vdhdsp_cken       DSP 时钟使能
    bit 4    vdh_all_srst_req  软复位（全部）
    bit 5    vdh_scd_srst_req  SCD 软复位
    bit 6    vdh_mfd_srst_req  解码核软复位
    bits 9:8 vdh_clk_sel       时钟源选择
    bits 17:12 vdhclk_skipcfg / bit 17 vdhclk_loaden

树上原来的注释写「CRG30 没有任何 enable 和 reset 字段」，**完全说反了**。
已在 `histb_vdec_v5_clock_select()` 里修正为：置 bit0|bit1、清 bit4-6。

**2. bootloader 交接值**（U-Boot `md.l 0xf8a22070 8`）：

    f8a22070: 00000002 0000000a 00000070 00000010
    f8a22080: 00000000 00000010 00000010 00000010
    → CRG30 = 0x00000070（两个时钟都关、三个复位都按着）

注意 dtsi 注释说「CRG30 读 0x300」也是错的，实测是 0x70。

**3. CRG 寄存器地图**（厂商 `hi3798mv200-clock.h`）：

    PERI_CRG30_VDH            0x0078
    PERI_CRG84_PLL_LOCK       0x0150   → 实测 0x7f，7 个 PLL 全锁定
    PERI_CRG85_SW_READBACK    0x0154   → bits30:29 = vdh_clk_seled
    PERI_CRG93_VDH_RST_READBACK 0x0174 → 实测 0

**4. 排除的路径**（都做了实验）：

| 假设 | 结果 |
|---|---|
| 基址 `0x8c30000` 错 | ❌ 厂商 `sysconfig.h: VDM_REG_PHY_ADDR 0xf8c30000`，且厂商 DTS 里 `vdec_vdh` 也是 SPI 95，交叉印证 |
| 时钟门未开 | ✅ 已修正，CRG30 `0x70 → 0x03` 写入确认生效 |
| 复位未放 | ✅ 已修正，bit4-6 清零 |
| PLL 未锁定 | ❌ `PLL_LOCK=0x7f` |
| 时钟选择握手失败 | ❌ sel 0/1/2/3 全部 ack 成功 |

**但块内寄存器（CLKSEL 0xf804 / RESET 0xf80c / RST_STATE 0xf810）始终读 0。**

### 剩余最可能的解释：安全态（TrustZone）门控
厂商 DTS 的中断名列表里 VDH 有 `_safe` 系列：

    "vdec_vdh"        95      ← 非安全
    "vdec_vdh_safe"   105     ← 安全态
    "vdec_scd_safe"   106
    "mmu_vdh_safe"    148

说明这块硬件被划分了安全/非安全两条通路。若 BL31 把 VDH 配成仅安全态可访问，
非安全内核读它恒 0、写全丢——与观察完全一致。验证需要读 TZC 保护配置或从
BL31 侧入手，超出普通驱动调试范围。

### 继续时需要从这里开始
1. 读 TrustZone/TZC 保护配置，确认 VDH 是否被划为安全态
2. 或取得厂商那份 vdec 内核模块（本 SDK 里没有：`drivers/clk/hisilicon/` 整个
   目录都缺失，只在 dt-bindings 里留下 `PERI_CRG30_VDH` 等寄存器偏移）
3. 厂商 VDH 驱动本体在 `msp/drv/vfmw/vfmw_v5.0/product/Hi3796MV200/…/HiVDHV5R6C1/`，
   `VDH_Init_Hardware` 只是分发器，真正的 CRG/PLL 初始化在注册它的回调里

## 15. 无线网卡重绑脚本要按驱动匹配，不能写死 VID

同一个芯片会出现在不同厂商名下：mt7601u 在内核里既有 `148f:7601`（Ralink）
也有 `2717:4106`（小米，厂商标识 MediaTek）。原来的
`/usr/local/sbin/mt7601u-rebind.sh` 按 `idVendor = 148f` 过滤，换了小米网卡就
匹配不上，rootfs 就绪后不会重绑，表现为「网卡在但没有 phy、没有 wlanX」。

已改为按**驱动列表 + 未绑定接口**匹配，与 VID 无关：

    DRIVERS="mt7601u rtl8xxxu mt76x0u mt76x2u rtw88_8822bu rtw88_8822cu rtw88_8821cu rtw88_8723du"
    for d in /sys/bus/usb/devices/*/; do
        name=$(basename "$d")
        case "$name" in *:*|usb*) continue ;; esac
        [ -e "/sys/bus/usb/devices/$name:1.0/driver" ] && continue
        for drv in $DRIVERS; do
            [ -d "/sys/bus/usb/drivers/$drv" ] || continue
            echo -n "$name:1.0" > "/sys/bus/usb/drivers/$drv/bind" 2>/dev/null && break
        done
    done

实测：解绑后跑脚本，`phy2` 与接口 `wlx8cbebe110661` 自动回来，连接
SSID 101 / -23 dBm / 65 MBit/s / IP 192.168.1.12 / 外网 0% 丢包。

## 16. USB 时好时坏：三个独立根因，已全部修复并实测通过

### 症状
两个物理口插 U 盘都**时好时坏**：有时 dmesg 完全无事件，有时
`device descriptor read/64, error -71` → `unable to enumerate USB device`。
第 10 节那条 udev 规则只缓解了「无事件」这一表征，没解决枚举失败。

### 三个根因（互不相关，必须分别修）

| # | 根因                                 | 表现                  | 影响面                              |
| - | ------------------------------------ | --------------------- | ----------------------------------- |
| 1 | USB2 PHY 表填了 **MV300** 的芯片参数 | `error -71`、枚举失败 | USB2 口全部设备                     |
| 2 | `HST_PHY` 时钟被板级 DTS 覆盖挤掉    | CRG46 bit4 无人使能   | PHY 参考时钟                        |
| 3 | `hisi-femac` 日志无限刷屏            | 80 行/秒              | **dmesg 30 秒被冲满，USB 日志全丢** |

**根因 3 是排查障碍本身**。没有它，根因 1、2 的日志根本留不下来 ——
这也是为什么这个 USB 问题拖了这么久才定位。

### 根因 1：PHY 表用了 MV300 的值

`drivers/phy/hisilicon/phy-hisi-inno-usb2.c` 里的表：

    static const struct hisi_inno_phy_setup_step hisi_inno_phy_mmio_setup[] = {
    	{ 0x02, 0x6c, 2000 },
    	{ 0x00, 0x18, 2000 },
    	{ 0x04, 0xd7,   20 },
    	{ 0x1d, 0x1e,   20 },
    	{ 0x1f, 0x6e,   20 },
    };

这张表**正上方的注释自己就写明了不要这样**：

> Values taken from the vendor fastboot's USB2 init routine, the branch that
> compares the chip id against 0x37986200 (Hi3798MV200). The neighbouring
> branch tests 0x37980210 (MV300) and programs a different set; **using the
> MV300 set here leaves every SET_ADDRESS timing out with -110.**

而 `0x6c/0x18/0xd7/0x1e/0x6e` 恰好就是 MV300 的那五个值。

权威来源 —— 厂商 4.4 源码
`histb-sdk/source/kernel/linux-4.4.y/drivers/hisilicon/clk/hi3798mv2x/clk-hiusb2.c:inno_phy_config_2p()`：

    if (chipid == _HI3798MV200) {              /* 0x0037986200 —— 本板 */
            writel(0x1c, regbase);              /* -> 0x00 = 0x1c */
            writel(0x14, regbase + 0x78);       /* -> 0x1e = 0x14 */
            writel(0x1b, regbase + 0x28);       /* -> 0x0a = 0x1b */
            writel(0x7,  regbase + 0x18);       /* -> 0x06 = 0x07 */
            writel(0x92, regbase + 0x14);       /* -> 0x05 = 0x92 */
            writel(0x1c, regbase + 0x400);      /* port 1 只有两条 */
            writel(0x1b, regbase + 0x400 + 0x28);
    } else if (chipid == _HI3798MV300) {       /* 0x0037980210 */
            writel(0x6c, regbase + 0x08);       /* eye height 450mv */
            writel(0x18, regbase);              /* pre-emphasis */
            writel(0xd7, regbase + 0x10);       /* disconnect 562.5mv */
            writel(0x1e, regbase + 0x74);       /* slew rate */
            writel(0x6e, regbase + 0x7c);       /* second handshake */
    }

`include/linux/hisilicon/cputable.h`：
    #define _HI3798MV200   0x0037986200ULL
    #define _HI3798MV300   0x0037980210ULL

**两个分支没有任何一个共享的值**，混淆不会有歧义。

#### 字节偏移 ÷ 4 = 主线 word 索引（换算已被独立印证）

厂商直接 `writel` 到字节偏移，主线 `hisi_inno_phy_write_reg()` 用 32-bit
word 索引。两者唯一共享的一次写正好互相印证：

| 厂商                                                         | 主线                                                       |
| ------------------------------------------------------------ | ---------------------------------------------------------- |
| `writel(0x4, regbase + 0x18)` → 0x18÷4 = **word 0x06 = 0x4** | `hisi_inno_phy_write_reg(port0, 0x06, PHY_CLK_ENABLE=0x4)` |

#### 修复（`patches/0003`）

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

step 结构体加了 `port` 字段（`INNO_PHY_ALL_PORTS` 表示所有端口）。
原代码把整张表对每个端口都刷一遍，而 MV200 分支里 port1 只有
`0x00` 和 `0x0a`。

访问方式**不用改** —— MV200 无 test port，寄存器直接映射，现有代码已对：
    if (priv->type == PHY_TYPE_2) {
    	writel(data, priv->mmio + port * 0x400 + addr * 4);
    	return;
    }

### 根因 2：HST_PHY 时钟被 DTS 覆盖挤掉

板级 DTS 原本把 ehci 的时钟写成：

    clocks = <&crg HI3798MV200_USB2_BUS_CLK>,
    	 <&crg HI3798MV200_USB2_48M_CLK>,     /* 冗余 */
    	 <&crg HI3798MV200_USB2_UTMI0_CLK>,
    	 <&crg HI3798MV200_USB2_UTMI1_CLK>;   /* MAX_CLKS=4，挤掉 HST_PHY */

注释理由与实际内容不符：dtsi（`hi3798mv200.dtsi:871-874`）实际列的就是
`BUS + HST_PHY + UTMI0 + UTMI1`，注释描述的是一份并不存在的旧版。

两个具体后果：

1. `HST_PHY`（CRG46 bit4）在整棵树里**只**被 dtsi 的 ehci 节点引用一次。
   覆盖后无任何节点引用 → bit4 无人使能。
2. 加进来的 `48M` 是**冗余**的：它已由 ohci 节点（`BUS+12M+48M`）引用，
   clk 框架对同一个 gate clk 对象做 refcount，多一个使用者毫无额外效果。

修复：恢复 dtsi 的分配（`files/ec6109u-mainline.dts`）。时钟 ID 已核对：
`BUS=63(0x3f) HST_PHY=67(0x43) UTMI0=68(0x44) UTMI1=69(0x45)`。

厂商为什么没这问题：它把整个 `PERI_CRG46_USB2CTRL` 寄存器当成**一个时钟**，
ehci/ohci 共用，`hiclk_enable_usb2()` 一次置起 bit0..6 全部 7 位。
主线拆成逐位门控后，必须保证每个门控都有消费者。

> 遗留：`OTG_UTMI`（bit3）至今仍无任何节点引用。本次实测无影响；
> 若后续仍遇不稳，下一个候选就是它（可在 clk 驱动标 `CLK_IS_CRITICAL`）。

### 根因 3：hisi-femac 刷屏 + 两个死循环（`patches/0004`）

    [  86.001952] hisi-femac f9c30000.ethernet eth0: xmitq_cnt_inuse=0, tx_fifo_used=4

实测 **5 秒 397 行**（≈80 行/秒），dmesg 里 1893 行全是它，
**不到 30 秒把 ring buffer 冲满**，启动 86 秒后日志全部丢失。

`tx_fifo_used_cnt` 的不变式是「tail 与 head 之间的条目数」：
`start_xmit()` 里 `++`，`xmit_reclaim()` 里 `--`。但遇到 `skb == NULL`
只 `break`，**不修正计数器** → 计数器永久失真 →
`while (val < priv->tx_fifo_used_cnt)` 每次回收都重新成立 → 每次重进打印。

修复：从环恢复而非信任硬件值：

    priv->tx_fifo_used_cnt = CIRC_CNT(txq->head, txq->tail, txq->num);

顺带修掉 `hisi_femac_free_skb_rings()` 里两个**真正的死循环**：rx 与 tx
两个 `while (pos != head)` 循环在 `skb == NULL` 时 `continue` 而不推进
`pos` → 永久自旋 + 全速打印。

### 验证结果

#### 7.4 主线内核压测（修复后，实时计数）

    插入尝试总数     : 12
    成功挂载 sdX     : 12
    USB 相关错误行   : 0
    
    USB2口 (4-1, EHCI) : 8 次   全成功
    USB3口 (1-1, xHCI) : 4 次   全成功
    
    枚举耗时: 最小 1.19s / 最大 1.28s / 平均 1.24s
    成功率  : 12/12 = 100.0%

另外冷启动（U 盘已插着）也在 2.6 秒内自动枚举并挂载，`/mnt/usb` 可读
（读出 408M 内容）。

#### 与 4.4 原厂基线对照

| 项目                  | 4.4 原厂 BSP | 7.4 修复前 | 7.4 修复后                             |
| --------------------- | ------------ | ---------- | -------------------------------------- |
| 成功率                | 15/15 (100%) | 频繁失败   | **12/12 (100%)**                       |
| `error -71`           | 0            | 反复       | **0**                                  |
| `unable to enumerate` | 0            | 有         | **0**                                  |
| 枚举耗时              | ~1.1s        | 不稳       | **1.24s**                              |
| femac 刷屏            | 无           | 80 行/秒   | **0**（每次启动至多 1 条 resync 告警） |

修复后的启动日志（本来根本留不下来）：

    [   97.927908] usb 4-1: new high-speed USB device number 2 using ehci-platform
    [   98.072110] usb 4-1: New USB device found: idVendor=1221, idProduct=3234
    [   98.074080] usb-storage 4-1:1.0: USB Mass Storage device detected
    [   99.100996] sd 0:0:0:0: [sda] 4096000 512-byte logical blocks: (2.10 GB/1.95 GiB)
    [   99.133748] sd 0:0:0:0: [sda] Attached SCSI removable disk

### 附带修复：根分区只读

7.4 下 `/` 挂载为 `ro,relatime`，因为 `/etc/fstab` 只有 `tmpfs /tmp` 一行，
`systemd-remount-fs.service` 空转。4.4 下因 vendor init 重挂而不显。

    mount -o remount,rw /
    echo "/dev/mmcblk0p9  /  ext4  defaults,noatime  0  1" >> /etc/fstab

已在设备上完成，重启后保持 `rw,noatime`。

### 修正第 10 节的根因判断

第 10 节把「根 hub 被 runtime PM 挂起」列为根因，**这个判断不完整**。
4.4 原厂内核下根 hub 同样处于 `auto/suspended`，热插拔却 15/15 全成功，
证明根 hub 挂起**不是根因**。真正的原因是上面三条。

### 关于 OHCI「frame counter not updating」

第 9 节记录的 OHCI 间歇性死亡，其判定条件（`drivers/usb/host/ohci-hcd.c:856`）
是 **`active_cnt > 0`**：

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
与第 9 节观测到的「蓝牙适配器掉线、WiFi 与 U 盘不受影响」精确吻合。
本次压测中 USB2 口挂高速 U 盘 8 次，未再触发 `HC died`；
但全速设备路径（蓝牙）本次未复测，仍以第 9 节的端口分配规避为准。

### 踩坑记录

- **总线编号不稳定**：同一台盒子两次启动，`usb3`/`usb4` 分别对应
  EHCI/OHCI 与 OHCI/EHCI。任何脚本必须用 DEVPATH 匹配
  `f9880000`/`f9890000`，不能写死 `usbN`（印证第 10 节那条经验）。
- **`mkimage` 缺失会让 `make uImage` 失败**：`apt install u-boot-tools`。
  注意 `make ... | tail` 会吞掉退出码，必须检查输出里有没有
  `"mkimage" command not found - U-Boot images will not be built`。
- **`make uImage` 的 `FORCE prerequisite is missing` 是无害警告**。
- **这处 MV300 错值曾被当成经验固化**：早期记录写的是
  「hataketsu 在真机上验证过的写法：0x02=0x6c、0x00=0x18…」，
  但那组值实际来自 `hi3798mv300-mainline` 项目，是 **MV300 芯片**的参数。
  引用其他板型的移植经验时，必须先确认芯片型号一致。

## 17. GPU（Mali-450）可用：lima 驱动一直在树里，只是没启用

### 修正一个错误结论

本文档与 README 此前都写着「内核树无 Mali 驱动，无 `renderD` 节点」。
**这个结论是错的。** 实测：

    drivers/gpu/drm/lima     → 存在（主线 lima 驱动）
    CONFIG_DRM_LIMA          → # is not set     ← 只是没开

而 SoC 的 GPU 节点也一直在 `hi3798mv200.dtsi` 里，逐字来自上游未合并的
Yang Xiwen 补丁系列（`815-02-arm64-dts-hisilicon-describe-the-Hi3798MV200-SoC.patch`），
连 `reg = <0x9200000 0x30000>` 那个 L2 窗口修正的注释都在。

### 改动（只有两处）

1. `CONFIG_DRM_LIMA=y`
   （依赖 `DRM_SCHED` / `DRM_GEM_SHMEM_HELPER` / `PM_DEVFREQ` /
   `DEVFREQ_GOV_SIMPLE_ONDEMAND` 由 Kconfig select 自动满足）
2. 板级 DTS 加 `&gpu { status = "okay"; };`

CMA 64MB 足够，无需改 `reserved-memory`（上游补丁里那个 `sml@c00000`
是给安全监控的 256KB，与 GPU 无关）。

### 实测结果

启动日志：

    lima f9200000.gpu: gp - mali450 version major 0 minor 0
    lima f9200000.gpu: pp0 - mali450 version major 0 minor 0
    lima f9200000.gpu: pp1 - mali450 version major 0 minor 0
    lima f9200000.gpu: l2_cache0 8K, 4-way, 64byte cache line, 128bit external bus
    lima f9200000.gpu: l2_cache1 64K, 4-way, 64byte cache line, 128bit external bus
    lima f9200000.gpu: bus rate = 200000000
    lima f9200000.gpu: mod rate = 200000000
    [drm] Initialized lima 1.1.0 for f9200000.gpu on minor 0

设备节点：

    /dev/dri/card0
    /dev/dri/renderD128

`pp0` 与 `pp1` 都被识别，证明上游补丁声明的 2 个像素处理器是对的。

### 真实渲染验证（不只是 probe 成功）

`tools/lima-test.c`：用 EGL **surfaceless** 平台建上下文（不需要任何
显示设备或 KMS），跑 GLES2 画一个三角形并 `glReadPixels` 读回中心像素。

    EGL: Mesa Project / 1.4
    GL_RENDERER: Mali450
    GL_VERSION : OpenGL ES 2.0 Mesa 20.3.5
    中心像素 RGBA = 64 191 127 255
    结果: GPU 渲染验证通过

期望 `gl_FragColor = vec4(0.25, 0.75, 0.5, 1.0)` 量化到 8 位为
`(64, 191, 127, 255)`，实测**逐字节相符**。连续两次运行结果一致，
无 dmesg 报错，`systemctl --failed` 为空，负载正常。

这证明 GPU 真的接收并执行了命令流，而不是「驱动加载成功」。

### 构建与运行测试

设备侧需要（Debian 11 bullseye）：

    apt-get install -y --no-install-recommends \
        libegl1 libegl-mesa0 libgles2 libgl1-mesa-dri \
        libegl1-mesa-dev libgles2-mesa-dev gcc libc6-dev
    gcc -O2 -o lima-test lima-test.c -lEGL -lGLESv2
    ./lima-test

关键点：`libgl1-mesa-dri` 才提供 gallium 后端
（`/usr/lib/aarch64-linux-gnu/dri/lima_dri.so`），
只装 `libegl-mesa0` 是没有渲染后端的。

### 已安装的驱动信息

    GL_RENDERER: Mali450
    GL_VERSION : OpenGL ES 2.0 Mesa 20.3.5
    内核: lima 1.1.0

### 仍存在的限制

- **没有 devfreq 节点**：DTS 的 gpu 节点没有 `operating-points-v2`，
  所以固定跑在 `bus rate = 200000000`（200MHz），无法调频。
  mv300 项目有 GPU OPP 补丁（`0011-arm64-dts-hisilicon-fit-the-Hi3798MV200-OPPs-to-the-CPU-PLL.patch`）
  可参考；加 OPP 需要同时配 `vdd-gpu` 调压，风险较高，暂未做。
- **不能直接上屏**：lima 只是 GPU，输出仍需要显示控制器（VDP），
  而 VDP 寄存器写入被硬件丢弃（见第 13 节）。要显示需另走
  `simple-framebuffer` 通路。
- 目前只有 OpenGL ES 2.0（Mali-450 的硬件上限，符合预期）。

### 为什么这条比 VDEC 有希望

对比第 14 节的 VDEC：VDEC 是**硬件块寄存器读回 0**（疑 TrustZone 门控），
从 Linux 侧无解。而 GPU 的寄存器窗口完全正常响应——lima 一 probe 就把
gp/pp0/pp1/L2 的版本号与 cache 参数全读出来了，说明这个块不受同样的限制。

### 附带：两个环境坑（Debian 11 rootfs 侧）

排查过程中遇到，均与 GPU 无关但会挡住 apt：

1. **DNS 失效**：`/etc/resolv.conf` 软链到 `/run/systemd/resolve/resolv.conf`，
   而 `systemd-resolved` 空转不解析。修法同第 5 节：停掉 resolved，
   把 `/etc/resolv.conf` 写成实体文件。
2. **系统时钟错乱**：盒子时间停在 2024-05-27（差 438 天），
   导致 apt 报 `Release file ... is not valid yet (invalid for another 438d)`。
   用 `date -u -s` 校时后 apt 正常。

## 18. 温度传感器已启用（含两处踩坑：cell 数与基址）

### 结论

`/sys/class/thermal/thermal_zone0/temp` 现在可用，读数真实随负载变化：

    空闲（连续 3 次）: 68°C / 68°C / 68°C
    4 线程满载 30 秒 : 99°C
    停载 5 秒后      : 92°C（回落中）

zone type = `soc-thermal`。原来 `/sys/class/thermal/` 是空目录。

### 改动

1. 应用 `patches/0005-thermal-hisilicon-add-the-Hi3798MV200-MV300-temperature-sensor.patch`
   （来自 hataketsu/hi3798mv300-mainline，作者已在 MV300 真机验证过：
   idle 56-58°C、四线程负载 70-72°C）。
2. `CONFIG_HI3798_THERMAL=y`。**必须是 `=y` 不能是 `=m`** —— 这套精简
   Debian rootfs 没有 `/lib/modules`，模块等于没装；原来树里的
   `CONFIG_HISI_THERMAL=m`（那是 Hi6220/Hi3660 的另一个传感器）已禁用。
3. 板级 DTS 加 `tsensor` 节点 + `thermal-zones`。

驱动细节：读 PMC 的 `CTRL(0x28)` / `DATA(0x30)` 寄存器，使能后等 16ms，
采 8 个 10-bit 样本做线性拟合
（`milliC = ((avg - 125) * 165 / 806 - 40) * 1000`）。

### 两处踩坑（都很典型）

### 坑 1：根节点 cell 数不匹配

第一次写 `reg = <0x8a23000 0x1000>`（2 个 cell），probe 报：

    hi3798-thermal ...: error -EINVAL: invalid resource (null)
    设备名变成 8a2300000001000.tsensor

原因：根节点是 `#address-cells = <2> / #size-cells = <2>`，
`reg` 必须是 **4 个 cell**（地址 high/low + 长度 high/low）。
正确写法：

    reg = <0x0 0xf8a23000 0x0 0x1000>;

### 坑 2：基址少了高位 `0xf`（这个错误来自上游补丁本身）

第二次写成 `reg = <0x0 0x8a23000 0x0 0x1000>`，probe 报：

    error -EBUSY: can't request region [mem 0x08a23000-0x08a23fff]

`/proc/iomem` 显示真实地址空间是 `f8a2xxxx`：

    f8a21000-f8a21107 : pinctrl@8a21000
    f8a22000-f8a22fff : clock-reset-controller@8a22000    ← CRG

温度传感器 PMC 在紧邻的 **`0xf8a23000`**，不是 `0x8a23000`。
mv300 项目补丁和它的 DTS 里都写成了 `0x8a23000`（丢了高位 `f`），
但它自己的 `docs/hardware.md` 写的是 `0xf8a23020` —— 文档才是对的。
### 照抄上游补丁也要交叉验证。

### 一处有意的简化

上游补丁的 thermal-zone 带 95°C(passive)/105°C(critical) trip。
本板暂无 cooling map（cpufreq 在这个 SoC 上改频不生效，见 mv300 补丁注释），
而 critical trip 会直接断电。为避免误读触发关机，**本次只启用读数，
没加 trip 点**。启动日志里会有一条无害提示：

    thermal_sys: No trip points found for tsensor@f8a23000 id=0

等长期读数稳定后，可考虑加回 95°C passive 告警（先不要 critical）。

### 顺带说明

- 内核配置 `CONFIG_THERMAL=y` 与各 governor 本来就开，只是没有 sensor 驱动。
- 未加载的 `CONFIG_HISI_THERMAL=m` 是给 Hi6220/Hi3660 用的另一个驱动，
  与本 SoC 无关，已禁用。
- 空闲 68°C 看似偏高，但这是被动散热机顶盒的正常值；
  满载 99°C 也印证了温度监控的必要性。

## 19. DDR52 相位实验：找到厂商真值，但仍会间歇性 Data timeout，已回滚

### 背景

本文档此前记录「DDR52 与 HS200 不可靠，退回 SDR 高速模式」，但只笼统
归因为「clk-phase 不适配走线」。本次实验把相位问题精确定位了。

### 厂商真值（3.3V 分支）

主线 dtsi 写的是 `clk-phase-mmc-ddr52 = <90 90>`（采样 90° / 驱动 90°）。

厂商 4.4 源码 `drivers/mmc/host/himciv300/himci_hi3798mv2x.c:
himciv300_set_phase_hi3798mv200()` 对 DDR52 按 IO 电压分支：

    regval |= SDIO_DRV_PS_90_45;              /* 驱动 90°/45° 编码，实际 45° */
    if (iovoltage == EMMC_IO_VOL_1_8V)
        regval |= SDIO_SAP_PS_90_45;          /* 1.8V: 采样 90° */
    else
        regval |= SDIO_SAP_PS_45_22DOT5;      /* 3.3V: 采样 45° */

本板 eMMC 信号电压是 **3.3V**（`signal voltage: 0 (3.30 V)`），
所以正确相位应是**采样 45° / 驱动 45°**，即 `<45 45>`。
宏定义确认：`0b001<<12` = 45/22.5°，`0b010<<12` = 90/45°。

另外，DDR52 生效还需要设备树里声明 `mmc-ddr-3_3v`（内核 `mmc_of_parse()`
据此置 `MMC_CAP_3_3V_DDR`）；只写 `mmc-ddr-1_8v` 在 3.3V 下不会选 DDR52。

### 改动

板级 DTS 覆盖：

    clk-phase-mmc-ddr52 = <45 45>;
    mmc-ddr-3_3v;

内核驱动不用改（主线 `dw_mmc-hi3798mv200.c` 已正确解析 clk-phase 并有
HS200 tuning）。

### 实测：能启动、能跑、速度提升，但**不稳定**

成功启动时的状态：

    timing spec: 8 (mmc DDR52)
    clock: 50000000 Hz
    mmc_sample=45 / mmc_drive=45        ← 厂商真值生效
    data timeout: 0（启动初期）

速度对比（O_DIRECT，排除缓存）：

| 模式           | 读                    | 写                  |
| -------------- | --------------------- | ------------------- |
| SDR high-speed | 45.7 MB/s             | 13.8 MB/s           |
| DDR52          | **83.0 MB/s**（+82%） | 13.1 MB/s（无改善） |

20MB × 3 轮随机数据写→读→md5 校验全部一致。

**但**，后续一次启动在 45 秒后出现：

    [   45.302354] dwmmc_hi3798mv200 f9830000.mmc: Data timeout, state 3

而且同样的镜像曾有一次启动失败（网络不通、需重新上电）。这种间歇性
正是最初记录 DDR52 问题时的现象。相位修正解决了「一定失败」，但没有
解决「偶尔失败」。

### 结论：回滚到 SDR，保留相位发现

写性能本来就没提升（13MB/s 是 eMMC 自身写入瓶颈，不在总线上），
DDR52 的唯一收益是读速 +82%，代价是间歇性 `Data timeout`。
对 NAS 用途，数据可靠性优先，**已回滚到 SDR 稳定版**
（`rollback-44/p6_7.4_thermal_SDR_stable.bin`），
回滚后确认：SDR、零错误、GPU/温度正常、失败服务 0。

### 遗留问题

如果要根治 DDR52，方向不再是相位（相位已用厂商真值），而可能是：
- `hisilicon,sap-dll-reg`（CRG 0x39c）的 DLL 配置，主线驱动只做了
  enable/disable tuning，没复刻厂商对 DLL 的完整初始化；
- 驱动强度 / IO 时序（厂商 himci 驱动还有一组 drive strength 配置）；
- 换卡验证（这颗是 004G60，256GB 以内的老 eMMC）。

HS200 仍未测试：需要 1.8V 电压切换，风险高，且与本案无关。

### 文件

实验镜像保留在 `mainline-work/ec6109u-ddr52.bin`（未提交到仓库，
因为不稳定）；实验用的 DTS 改动已回滚，仓库里的
`files/ec6109u-mainline.dts` 保持 SDR 配置，只把本节的相位发现记入文档。

## 20. DDR52 复测成功：之前的失败是 watchdog 误报，不是硬件问题

### 触发线索

在第 16 节里，SDR 模式运行中也出现过一次：

    dwmmc_hi3798mv200 f9830000.mmc: Data timeout, state 3

当时正在跑 `gpu2fb`（10 次 × 8MB 写 fb0）且 journald 在刷日志。
而 90MB 随机数据三轮写读 md5 全部一致、零 I/O error、零 ext4 错误。
这说明 **SDR 下也会报这个错，而且不是真实的数据传输失败**。

既然 SDR 也会误报，那么第 19 节里 DDR52 的那次 `Data timeout` 和
一次启动失败，也很可能是同一原因，而非 DDR52 的信号完整性问题。

### 根因：watchdog 余量太小

`drivers/mmc/host/dw_mmc.c` 的中央 watchdog 从硬件 TMOUT 寄存器算出
超时，然后只加 10ms 余量：

    drto_ms += 10;
    #define DW_MCI_WD_INFLIGHT_GRACE_MS  10

高负载下完成中断会比算出的截止时间晚几十毫秒，watchdog 于是先超时。
而代码里那个「中断只是迟到」的双重检查也没能救回来——因为宽限只有
10ms，同样不够。

### 修复（`patches/0006`）

    drto_ms += max(drto_ms / 2, 100U);        /* 按比例 + 100ms 下限 */
    #define DW_MCI_WD_INFLIGHT_GRACE_MS  100

命令超时的 10ms 余量**没动**：硬件规定命令超时最多 5.1ms，10ms 已是
3 倍余量，够用。

### 复测结果（DDR52 + 加大 watchdog 余量）

| 测试                                            | 结果                                     |
| ----------------------------------------------- | ---------------------------------------- |
| 连续 **5 次重启**                               | 全部成功，每次都是 DDR52，零 timeout     |
| 100MB 随机数据 × 3 轮，写后 drop cache 读回 md5 | 全部一致                                 |
| gpu2fb × 10 高负载压力                          | 零 `Data timeout`                        |
| I/O error / ext4 错误                           | 全部为 0                                 |
| 读速（O_DIRECT）                                | **83.9 MB/s**                            |
| 写速（O_DIRECT）                                | 14.0 MB/s（与 SDR 相同）                 |
| 相位                                            | `sample=45 / drive=45`（厂商 3.3V 真值） |

对照 SDR 读速 45.7 MB/s，**DDR52 读性能提升约 84%**；写速不变，
证明 13-14 MB/s 是 eMMC 自身写入瓶颈，不在总线上。

### 结论修正

第 19 节的结论「DDR52 不可靠，回滚 SDR」**不再成立**。真相是：

1. PHY 相位真值 `<45 45>` 是对的（第 19 节的定位仍然有效）
2. 间歇性 `Data timeout` 是 watchdog 误报，不是 DDR52 的信号问题
3. 那次启动失败很可能是同一个误判导致启动阶段读 eMMC 失败

加大 watchdog 余量后 DDR52 稳定通过 5 次重启 + 300MB 校验 + 高负载
压力测试。**当前运行版已切回 DDR52。**

对 NAS 的意义：Samba 读文件速度约翻倍，写文件速度不变。

### 回滚

若将来 DDR52 真出问题，移除 DTS 里的两行即回 SDR：

    clk-phase-mmc-ddr52 = <45 45>;
    mmc-ddr-3_3v;
