# GL.iNet GL-MT3600BE (Beryl 7) — ImmortalWrt 云编译项目

本项目基于最新版 **ImmortalWrt (`master` / Linux 6.18)**，通过 **GitHub Actions** 为 **GL.iNet GL-MT3600BE（MT7987A + MT7990 Wi-Fi 7）** 云编译定制固件，集成以下核心特性：

1. **完整 MT7987A 硬件加速（有线 PPE 修复 + 无线 WED 3.1 硬件卸载）**
2. **修复增强版 `mt76` (`mt7996e` / MT7990) + `iwinfo` 多射频无线栈（修复 5 GHz 扫描/桥接问题）**
3. **默认主题：`MaoFan`（`huladabang/luci-theme-maofan` 现代极简主题 + 家庭网络仪表盘）+ 完整内置简体中文 + `iStore` 应用商店**
4. **Docker CE + DockerMan + Docker Compose + 磁盘管理 (`DiskMan`) + USB 3.0 外置存储与常用网络 `kmod-*` 内核模块**
5. **GL-MT3600BE 散热风扇控制（自定义多点散热曲线 + 手动定速调速 + 实时 RPM/双传感器监控）**
6. **GL-MT3600BE 物理按钮控制（侧面拨动开关 GPIO 3 + Reset 1–4 秒短按）**
7. **MediaTek MT7987A 硬件 QoS（PPE + 32 队列 QDMA 硬件整形 HQoS，附带可选 SQM/CAKE）**
8. **网络连接数统计（实时 Conntrack 终端排行与趋势图 + Collectd 历史曲线 + nlbwmon 流量统计）**

---

## 一、核心技术细节与硬件适配说明

### 1. MT7987A 硬件加速（PPE + WED 3.1，`patches/kernel-6.18/` + `files/etc/modules.d/99-mt7996e-wed`）
- **WED 3.1 无线硬件卸载**：合入 MT7987A WED 3.1 内核引擎（`947`~`987`）及 `mt76` 数据通路（`912`~`921`），并通过 `/etc/modules.d/99-mt7996e-wed` 默认加载 `mt7996e wed_enable=1`，支持 4096 WED TX Token、固件 RED 防拥塞与 A-MSDU 防泄漏。
- **有线 PPE 修复**：修复 MT7987A 双 PPE 重复初始化（`758`）、MIB 计数缓存使能（`761`）、首包立即绑定硬件流（`770`）及 NETSYS v3 硬件卸载保留 DSCP/ECN（`985`）。
- **状态准确统计**：修复 `luci-app-mtk-hqos` 与 `luci-app-conntrack-stats` 的 debugfs 路径（Linux 6.18 为 `/sys/kernel/debug/ppe*/bind`），并新增 **Wi-Fi WED 3.1 硬件加速** 实时状态卡片。

### 2. `mt76` + `iwinfo` + DTS 无线栈修复（修复 5 GHz 扫描弱信号与无线桥接）
- **`iwinfo` 多射频修复（`patches/iwinfo/110`~`130`）**：修复 MT7990 单 wiphy 多射频（`radio0` 2.4G / `radio1` 5G）在扫描时错误复用接口、未带 `NL80211_ATTR_VIF_RADIO_MASK` 以及混合频段能力的问题。
- **`mt76` MT7990 5 GHz 关键修复（`patches/mt76/910`~`951`）**：
  - `916`：修复 MT7990 Band 1（5 GHz）RRO 接收环未初始化问题。
  - `915` / `917`：修复 MT7990 TX-free 通知路径与 DMA 控制寄存器掩码。
  - `922`：MT7990 通告 VHT Beamformee STS=2，修复 5 GHz 无线桥接（STA 模式）连接 4×4 上级路由时掉速重传问题。
  - `950`：修复 `UNI_PS_MULTI_CLIENT_INFO_BITMAP` 非 MLO + TWT 客户端休眠断流问题（Issue #1196）。
  - `951`：上报 RX RSSI 时使用实际硬件 RX 通道掩码（`mt7996_rx_chainmask`），避免 MT7990 5 GHz 3 接收天线（2T3R/3T3R）丢弃第 3 条接收链信号。
- **DTS 硬件复位修复（`patches/dts/001-*`）**：将 `mt7987a-glinet-gl-mt3600be.dts` 的 `&pcie0` 改为 `wifi-reset-gpios = <&pio 38 GPIO_ACTIVE_LOW>; wifi-reset-msleep = <100>;`。
- **首次启动无线优化（`files/etc/uci-defaults/zz-mt3600be-defaults`）**：默认国家码设为 `CN`（避免 `00` 通用地区限制 5 GHz 信道与功率）、5 GHz 开启 `tx_queue_data2_burst=4.0` 并应用 Issue #1220 MU-BF 规避项。

### 3. 内置简体中文、默认主题 MaoFan、iStore 与 Docker 全家桶
- 在 `configs/mt3600be.config` 中启用 **`CONFIG_LUCI_LANG_zh_Hans=y`**（系统及全部内置/自定义插件中文包自动编入）。
- 云编译自动拉取并编入 **`luci-theme-maofan`、`luci-app-maofan`、`maofan-data`、`maofan-stun`** 及 **`linkease/istore`（`luci-app-store` 原生 APK 版）**，首启自动设为默认中文 + MaoFan 主题，并将软件源切为北大镜像（移除 404 的 `video` 源、提升 `uhttpd` 超时至 180s）。
- 原生编入 **Docker CE (`dockerd` / `docker` / `docker-compose` / `luci-app-dockerman`)** 与完整内核 `cgroups` / `kmod-*`（`veth` / `ipt-nat` / `nf-ipvs` / `macvlan` / `btrfs` / `ext4` 等），同时预装 **`luci-app-diskman`**、USB 3.0 存储驱动（`ext4`/`btrfs`/`exfat`/`ntfs3`）及代理/组网常用 `kmod-*`（`tun`/`nft-tproxy`/`nft-socket`/`nft-compat` 等）。建议在 **Docker → 配置** 中将 Docker 根目录设至 USB 3.0 外接存储以保护内置闪存。

### 4. 散热风扇、物理按钮、硬件 QoS 与网络连接数统计
- **散热风扇控制**（**系统 → 散热风扇控制**）：支持 PWM1 + GPIO 5 测速 RPM、CPU/Wi-Fi 双传感器、自定义多点散热曲线、迟滞、启转脉冲与手动滑块。
- **物理按钮控制**（**系统 → 物理按钮控制**）：支持侧面拨动开关（`BTN_0` / GPIO 3）ON/OFF 及开机同步、Reset 1–4 秒短按（保留原生 `<1s` 重启与 `≥5s` 恢复出厂安全）。
- **硬件 QoS**（**网络 → 硬件 QoS (HQoS)**）：基于 MT7987A PPE + 32 队列 QDMA 硬件整形寄存器与 `nftables` 前置分类表，同步展示 PPE 与 WED 3.1 状态。
- **网络连接数统计**（**状态 → 网络连接数统计**）：实时 `nf_conntrack` 连接数、PPE 卸载流数、协议/TCP 状态分布、3 分钟趋势图与终端连接排行，另配 `collectd` 历史曲线与 `nlbwmon`。

---

## 二、GitHub Actions 云编译步骤

1. 将本目录全部文件推送或上传至 GitHub 仓库根目录。
2. 进入仓库 **Actions** → **Build ImmortalWrt for GL-MT3600BE** → 点击 **Run workflow**。
3. 工作流内置前置校验：
   - `make defconfig` 后立即断言 `CONFIG_LUCI_LANG_zh_Hans=y`、`luci-i18n-base-zh-cn=y`、`luci-theme-maofan=y`、`luci-app-maofan=y` 均已生效。
   - 使用宿主 clang/llvm 跳过 2 小时 `llvm-bpf` 编译，并在早期阶段校验 `target/linux/prepare`、`package/kernel/mt76/prepare`、`package/network/utils/iwinfo/prepare`。

---

## 三、刷机与升级注意事项

- 编译产出的升级固件为：`immortalwrt-mediatek-filogic-glinet_gl-mt3600be-squashfs-sysupgrade.bin`。
- **更新包含默认主题、中文语言包、WED 3.1 与无线国家码的首次刷入时，请务必取消勾选「保留配置」（不保留配置）**，确保 `zz-mt3600be-defaults` 完整生效。
- 首次启动默认地址：`https://192.168.1.1`（或 `http://192.168.1.1`），默认用户 `root`，无密码，默认中文 + MaoFan 主题，且已开启 PPE + WED 3.1 硬件流卸载。

---

## 四、目录结构

```text
.
├── .github/workflows/build-mt3600be.yml   # GitHub Actions 云编译工作流
├── configs/mt3600be.config                # GL-MT3600BE defconfig 配置种子（含中文与 MaoFan）
├── patches/
│   ├── kernel-6.18/                       # MT7987A PPE/WED 3.1 (758-987) + HQoS (990) 内核补丁
│   ├── mt76/                              # MT7990 WED 3.1 / Band-1 RRO / STA / RSSI 补丁 (910-951)
│   ├── iwinfo/                            # 多射频扫描与频段隔离补丁 (110-130)
│   └── dts/                               # GL-MT3600BE PCIe Wi-Fi 复位引脚修复补丁 (001)
├── packages/
│   ├── luci-app-mt3600be-fan/             # 散热风扇控制
│   ├── luci-app-mt3600be-button/          # 物理按钮与侧面开关控制
│   ├── luci-app-mtk-hqos/                 # MT7987A 硬件 QoS (PPE + WED 3.1 + QDMA)
│   └── luci-app-conntrack-stats/          # 实时网络连接数统计
├── files/
│   ├── etc/modules.d/99-mt7996e-wed       # 开机自动启用 mt7996e wed_enable=1
│   └── etc/uci-defaults/zz-mt3600be-defaults # 首次启动默认配置（中文/MaoFan/硬件卸载/CN 国家码）
└── scripts/customize.sh                   # 云编译前补丁、MaoFan 主题与插件注入脚本
```
