#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Inject MT7987A PPE/WED 3.1 + HQoS kernel patches, fixed mt76 (MT7990) patches,
# multi-radio iwinfo patches, MT3600BE DTS fix, MaoFan theme/dashboard, custom
# LuCI apps, and rootfs defaults into an ImmortalWrt tree before `make defconfig`.

set -euo pipefail

REPO_DIR="$(cd "$(dirname "$0")/.." && pwd)"
OPENWRT_DIR="${1:-$PWD}"
ENABLE_MT76_PATCHES="${ENABLE_MT76_PATCHES:-true}"
ENABLE_HQOS_PATCH="${ENABLE_HQOS_PATCH:-true}"
MAOFAN_DIR="${MAOFAN_DIR:-}"
ISTORE_DIR="${ISTORE_DIR:-}"

echo "=== Customizing ImmortalWrt tree: ${OPENWRT_DIR} ==="
echo "  REPO_DIR=${REPO_DIR}"
echo "  ENABLE_MT76_PATCHES=${ENABLE_MT76_PATCHES}"
echo "  ENABLE_HQOS_PATCH=${ENABLE_HQOS_PATCH}"
echo "  MAOFAN_DIR=${MAOFAN_DIR:-<auto>}"
echo "  ISTORE_DIR=${ISTORE_DIR:-<auto>}"

# Verify target tree
if [ ! -f "${OPENWRT_DIR}/rules.mk" ] || [ ! -d "${OPENWRT_DIR}/target/linux/mediatek" ]; then
	echo "ERROR: ${OPENWRT_DIR} does not look like an OpenWrt/ImmortalWrt tree." >&2
	exit 1
fi

# 1. Inject MT7987A PPE + WED 3.1 + optional HQoS kernel patches
KVER="$(grep -E '^KERNEL_PATCHVER:=' "${OPENWRT_DIR}/target/linux/mediatek/Makefile" | head -n1 | cut -d= -f2 | tr -d '[:space:]')"
echo "Detected mediatek KERNEL_PATCHVER=${KVER}"
KERN_PATCH_DEST="${OPENWRT_DIR}/target/linux/mediatek/patches-${KVER}"
if [ ! -d "${KERN_PATCH_DEST}" ]; then
	echo "ERROR: Expected kernel patch directory ${KERN_PATCH_DEST} not found!" >&2
	exit 1
fi
if [ "${KVER}" != "6.18" ]; then
	echo "WARNING: Kernel patches were verified against Linux 6.18, current tree uses ${KVER}."
fi

echo "--- Installing MT7987A PPE & WED 3.1 kernel patches into ${KERN_PATCH_DEST} ---"
for p in "${REPO_DIR}"/patches/kernel-6.18/*.patch; do
	base="$(basename "$p")"
	if [ "${base#990-}" != "${base}" ] && [ "${ENABLE_HQOS_PATCH}" != "true" ]; then
		echo "  Skipping optional HQoS patch: ${base}"
		continue
	fi
	cp -v "$p" "${KERN_PATCH_DEST}/${base}"
	sed -i 's/\r$//' "${KERN_PATCH_DEST}/${base}"
done

# 2. Apply GL-MT3600BE DTS fixes (PCIe Wi-Fi hardware reset + USB 3.0 VBUS boot order)
DTS_DIR="${OPENWRT_DIR}/target/linux/mediatek/dts"
DTS_FILE="${DTS_DIR}/mt7987a-glinet-gl-mt3600be.dts"
if [ -f "${DTS_FILE}" ] && ! grep -q 'wifi-reset-gpios' "${DTS_FILE}"; then
	echo "--- Patching ${DTS_FILE} for MT7990 wifi-reset-gpios ---"
	sed 's/\r$//' "${REPO_DIR}/patches/dts/001-mt7987a-gl-mt3600be-fix-wifi-reset-gpios.patch" \
		| patch -d "${DTS_DIR}" -p1 --forward
fi
if [ -f "${DTS_FILE}" ] && grep -A6 'regulator-usb-vbus' "${DTS_FILE}" | grep -q 'regulator-boot-on'; then
	echo "--- Patching ${DTS_FILE} to drop regulator-boot-on from usb_vbus ---"
	sed 's/\r$//' "${REPO_DIR}/patches/dts/002-mt7987a-gl-mt3600be-fix-usb3-vbus-boot-on.patch" \
		| patch -d "${DTS_DIR}" -p1 --forward
fi

# 3. Inject fixed mt76 (MT7990 + WED 3.1 + Band-1 RRO + 5GHz STA + RSSI) patches
if [ "${ENABLE_MT76_PATCHES}" = "true" ]; then
	MT76_PATCH_DEST="${OPENWRT_DIR}/package/kernel/mt76/patches"
	mkdir -p "${MT76_PATCH_DEST}"
	echo "--- Installing mt76 driver patches into ${MT76_PATCH_DEST} ---"
	for p in "${REPO_DIR}"/patches/mt76/*.patch; do
		base="$(basename "$p")"
		cp -v "$p" "${MT76_PATCH_DEST}/${base}"
		sed -i 's/\r$//' "${MT76_PATCH_DEST}/${base}"
	done
fi

# 4. Inject iwinfo multi-radio patches (fixes 2.4G/5G scan & band isolation on MT7990)
IWINFO_PATCH_DEST="${OPENWRT_DIR}/package/network/utils/iwinfo/patches"
mkdir -p "${IWINFO_PATCH_DEST}"
echo "--- Installing iwinfo multi-radio patches into ${IWINFO_PATCH_DEST} ---"
for p in "${REPO_DIR}"/patches/iwinfo/*.patch; do
	base="$(basename "$p")"
	cp -v "$p" "${IWINFO_PATCH_DEST}/${base}"
	sed -i 's/\r$//' "${IWINFO_PATCH_DEST}/${base}"
done

# 4b. Inject firewall4 DPI delayed-offload patch (keeps PPE + WED 3.1 active alongside nDPI 5.0)
FW4_PATCH_DEST="${OPENWRT_DIR}/package/network/config/firewall4/patches"
if [ -d "${REPO_DIR}/patches/firewall4" ] && [ -d "${OPENWRT_DIR}/package/network/config/firewall4" ]; then
	mkdir -p "${FW4_PATCH_DEST}"
	echo "--- Installing firewall4 DPI delayed-offload patches into ${FW4_PATCH_DEST} ---"
	for p in "${REPO_DIR}"/patches/firewall4/*.patch; do
		[ -f "$p" ] || continue
		base="$(basename "$p")"
		cp -v "$p" "${FW4_PATCH_DEST}/${base}"
		sed -i 's/\r$//' "${FW4_PATCH_DEST}/${base}"
	done
fi

# 4c. Patch LuCI wireless.js + zh_Hans PO for manual SU-MIMO & MU-MIMO switches
if [ -f "${OPENWRT_DIR}/feeds/luci/modules/luci-mod-network/htdocs/luci-static/resources/view/network/wireless.js" ]; then
	echo "--- Patching LuCI wireless.js for manual SU-MIMO & MU-MIMO switches ---"
	python3 "${REPO_DIR}/scripts/patch_luci_wireless_mimo.py" "${OPENWRT_DIR}"
fi

# 5. Install custom LuCI packages + MaoFan theme & home network dashboard
CUSTOM_PKG_DEST="${OPENWRT_DIR}/package/custom"
rm -rf "${CUSTOM_PKG_DEST}"
mkdir -p "${CUSTOM_PKG_DEST}"
echo "--- Installing custom LuCI packages into ${CUSTOM_PKG_DEST} ---"
cp -a "${REPO_DIR}"/packages/* "${CUSTOM_PKG_DEST}/"

if [ -n "${MAOFAN_DIR}" ] && [ -d "${MAOFAN_DIR}/packages" ]; then
	echo "--- Installing MaoFan packages from ${MAOFAN_DIR}/packages ---"
	cp -a "${MAOFAN_DIR}"/packages/* "${CUSTOM_PKG_DEST}/"
else
	echo "--- Cloning huladabang/luci-theme-maofan into ${CUSTOM_PKG_DEST} ---"
	MAOFAN_TMP="$(mktemp -d)"
	git clone --depth=1 https://github.com/huladabang/luci-theme-maofan.git "${MAOFAN_TMP}"
	cp -a "${MAOFAN_TMP}"/packages/* "${CUSTOM_PKG_DEST}/"
	rm -rf "${MAOFAN_TMP}"
fi

MAOFAN_SHARE="${CUSTOM_PKG_DEST}/maofan-data/root/usr/share/maofan"
if [ -f "${MAOFAN_SHARE}/collector.uc" ] && [ -f "${MAOFAN_SHARE}/snapshot.uc" ]; then
	echo "--- Patching MaoFan collector.uc & snapshot.uc for MT7987A WED 3.1 wireless-WAN rate accounting ---"
	python3 "${REPO_DIR}/scripts/patch_maofan_wed_wan.py" "${MAOFAN_SHARE}"
fi

if [ -d "${OPENWRT_DIR}/package/feeds/istore/luci-app-store" ]; then
	echo "--- iStore already installed via feeds/istore, skipping duplicate copy ---"
elif [ -n "${ISTORE_DIR}" ] && [ -d "${ISTORE_DIR}/luci" ]; then
	echo "--- Installing iStore packages from ${ISTORE_DIR}/luci ---"
	cp -a "${ISTORE_DIR}"/luci/* "${CUSTOM_PKG_DEST}/"
else
	echo "--- Cloning linkease/istore into ${CUSTOM_PKG_DEST} ---"
	ISTORE_TMP="$(mktemp -d)"
	git clone --depth=1 https://github.com/linkease/istore.git "${ISTORE_TMP}"
	cp -a "${ISTORE_TMP}"/luci/* "${CUSTOM_PKG_DEST}/"
	rm -rf "${ISTORE_TMP}"
fi

# Normalize line endings & ensure executable bits on all scripts (critical when pushed from Windows)
find "${CUSTOM_PKG_DEST}" -type f \( -name '*.sh' -o -name '*.js' -o -name '*.json' -o -name '*.po' -o -name '*.c' -o -name '*.h' -o -name '*.txt' -o -name '*.init' -o -name '*.config' -o -name 'Makefile' -o -path '*/etc/init.d/*' -o -path '*/etc/rc.button/*' -o -path '*/etc/hotplug.d/*' -o -path '*/usr/bin/*' -o -path '*/usr/libexec/*' -o -path '*/etc/config/*' -o -path '*/etc/uci-defaults/*' \) -exec sed -i 's/\r$//' {} +
find "${CUSTOM_PKG_DEST}" -type f \( -name '*.init' -o -path '*/etc/init.d/*' -o -path '*/etc/rc.button/*' -o -path '*/etc/hotplug.d/*' -o -path '*/usr/bin/*' -o -path '*/usr/libexec/rpcd/*' -o -path '*/usr/libexec/maofan-*' -o -path '*/etc/uci-defaults/*' \) -exec chmod 0755 {} +

# 6. Install custom rootfs overlay files
echo "--- Installing rootfs overlay files into ${OPENWRT_DIR}/files ---"
rm -rf "${OPENWRT_DIR}/files"
mkdir -p "${OPENWRT_DIR}/files"
cp -a "${REPO_DIR}"/files/* "${OPENWRT_DIR}/files/"
if [ "${ENABLE_MT76_PATCHES}" != "true" ]; then
	rm -f "${OPENWRT_DIR}/files/etc/modules.d/99-mt7996e-wed"
fi
find "${OPENWRT_DIR}/files" -type f -exec sed -i 's/\r$//' {} +
find "${OPENWRT_DIR}/files" -type f \( -path '*/etc/uci-defaults/*' -o -path '*/etc/init.d/*' -o -path '*/etc/hotplug.d/*' \) -exec chmod 0755 {} +

echo "=== Customization complete! ==="
