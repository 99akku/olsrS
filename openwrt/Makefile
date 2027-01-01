include $(TOPDIR)/rules.mk

PKG_NAME:=olsrsd
PKG_VERSION:=0.1.0
PKG_RELEASE:=1

PKG_LICENSE:=BSD-3-Clause
PKG_LICENSE_FILES:=LICENSE

include $(INCLUDE_DIR)/package.mk

define Package/olsrsd
  SECTION:=net
  CATEGORY:=Network
  SUBMENU:=Routing and Redirection
  TITLE:=olsrS Speed-First Mesh Routing Daemon
  URL:=https://github.com/99akku/olsrS
endef

define Package/olsrsd/description
  Speed-first mesh routing daemon for OpenWrt/Linux supporting multi-gigabit links
  (10G/100G/+++), periodic burst speed tests and olsrd v1 legacy fallback.
endef

define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
	$(CP) ../olsrs.h $(PKG_BUILD_DIR)/
	$(CP) ../main.c $(PKG_BUILD_DIR)/
	$(CP) ../routing.h $(PKG_BUILD_DIR)/
	$(CP) ../routing.c $(PKG_BUILD_DIR)/
	$(CP) ../netlink.h $(PKG_BUILD_DIR)/
	$(CP) ../netlink.c $(PKG_BUILD_DIR)/
	$(CP) ../Makefile $(PKG_BUILD_DIR)/
endef

define Package/olsrsd/conffiles
/etc/config/olsrsd
endef

define Package/olsrsd/install
	$(INSTALL_DIR) $(1)/usr/sbin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/olsrsd $(1)/usr/sbin/olsrsd

	$(INSTALL_DIR) $(1)/etc/init.d
	$(INSTALL_BIN) ./files/olsrsd.init $(1)/etc/init.d/olsrsd

	$(INSTALL_DIR) $(1)/etc/config
	$(INSTALL_CONF) ./files/olsrsd.config $(1)/etc/config/olsrsd
endef

$(eval $(call BuildPackage,olsrsd))
