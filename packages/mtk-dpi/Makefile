# SPDX-License-Identifier: Apache-2.0

include $(TOPDIR)/rules.mk

PKG_NAME:=mtk-dpi
PKG_VERSION:=1.0.0
PKG_RELEASE:=1

PKG_LICENSE:=Apache-2.0
PKG_BUILD_DIR:=$(BUILD_DIR)/$(PKG_NAME)-$(PKG_VERSION)

include $(INCLUDE_DIR)/package.mk

define Package/mtk-dpi
  SECTION:=net
  CATEGORY:=Network
  TITLE:=MediaTek PPE/WED-Compatible nDPI 5.0 Engine (Delayed Offload + HQoS + Filter)
  DEPENDS:=+libndpi +libnetfilter-queue +libnfnetlink +libmnl +libuci +libjson-c +kmod-nft-queue +nftables-json +conntrack
endef

define Package/mtk-dpi/description
  Lightweight C deep-packet inspection daemon powered by nDPI 5.0 and NFQUEUE.
  Works alongside MediaTek MT7987A PPE + WED 3.1 hardware offloading via fw4
  smart delayed offload: inspects only initial handshake packets, writes
  AppID/Category/HQoS/Block marks into conntrack, enforces app filtering /
  parental control, feeds hardware QDMA HQoS priorities, and aggregates
  exact hardware-accelerated per-app and per-device traffic statistics from
  nf_conntrack MIB counters.
endef

define Package/mtk-dpi/conffiles
/etc/config/mtk_dpi
/etc/mtk_dpi/custom_protos.txt
endef

define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/
endef

define Build/Compile
	$(MAKE) -C $(PKG_BUILD_DIR) \
		CC="$(TARGET_CC)" \
		CFLAGS="$(TARGET_CFLAGS) -I$(STAGING_DIR)/usr/include/ndpi" \
		LDFLAGS="$(TARGET_LDFLAGS)"
endef

define Package/mtk-dpi/install
	$(INSTALL_DIR) $(1)/usr/sbin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/mtk-dpid $(1)/usr/sbin/mtk-dpid
	$(INSTALL_DIR) $(1)/etc/config
	$(INSTALL_CONF) ./files/mtk_dpi.config $(1)/etc/config/mtk_dpi
	$(INSTALL_DIR) $(1)/etc/init.d
	$(INSTALL_BIN) ./files/mtk_dpi.init $(1)/etc/init.d/mtk_dpi
	$(INSTALL_DIR) $(1)/etc/mtk_dpi
	$(INSTALL_DATA) ./files/protos.txt $(1)/etc/mtk_dpi/protos.txt
	$(INSTALL_CONF) ./files/custom_protos.txt $(1)/etc/mtk_dpi/custom_protos.txt
endef

$(eval $(call BuildPackage,mtk-dpi))
