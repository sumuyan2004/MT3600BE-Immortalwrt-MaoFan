# SPDX-License-Identifier: Apache-2.0

include $(TOPDIR)/rules.mk

PKG_VERSION:=1.0.0
PKG_RELEASE:=1
PKG_PO_VERSION:=1.0.0

LUCI_TITLE:=MediaTek MT7987A Hardware QoS (PPE + QDMA HQoS)
LUCI_DEPENDS:=+luci-base +rpcd +nftables-json
LUCI_PKGARCH:=all

PKG_LICENSE:=Apache-2.0

include $(TOPDIR)/feeds/luci/luci.mk

# call BuildPackage - OpenWrt buildroot signature
