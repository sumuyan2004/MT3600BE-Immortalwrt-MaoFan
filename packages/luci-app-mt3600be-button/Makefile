# SPDX-License-Identifier: Apache-2.0

include $(TOPDIR)/rules.mk

PKG_VERSION:=1.0.0
PKG_RELEASE:=1
PKG_PO_VERSION:=1.0.0

LUCI_TITLE:=GL-MT3600BE Physical Button & Toggle Switch Control
LUCI_DEPENDS:=+luci-base +rpcd +kmod-gpio-button-hotplug
LUCI_PKGARCH:=all

PKG_LICENSE:=Apache-2.0

include $(TOPDIR)/feeds/luci/luci.mk

# call BuildPackage - OpenWrt buildroot signature
