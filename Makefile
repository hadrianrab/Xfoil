ifeq ($(strip $(DEVKITPRO)),)
$(error Configure DEVKITPRO and install switch-dev)
endif
include $(DEVKITPRO)/libnx/switch_rules

ARCH := -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE
CPPFLAGS := -I$(DEVKITPRO)/libnx/include -I$(PORTLIBS)/include -Ivendor/cjson -D__SWITCH__
CFLAGS := $(ARCH) -O2 -Wall -Wextra -ffunction-sections -fdata-sections
VERSION := $(shell sed -n 's/^\#define APP_VERSION "\(.*\)"/\1/p' source/main.c)

.PHONY: all
all: xfoil.nro

xfoil.elf: source/main.c source/installer.c source/switch_services.c source/nxformat.c source/ncz.c vendor/cjson/cJSON.c source/hud.inc source/store_login.inc source/catalog_updates.inc source/ui_assets.inc source/md5.h source/installer.h source/switch_services.h source/nxformat.h source/ncz.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -specs=$(DEVKITPRO)/libnx/switch.specs $(filter %.c,$^) -L$(PORTLIBS)/lib -L$(DEVKITPRO)/libnx/lib -lcurl -lzstd -lz -lnx -lm -o $@

xfoil.nacp: source/main.c
	nacptool --create "Xfoil" "IndicaX" "$(VERSION)" $@

xfoil.nro: xfoil.elf xfoil.nacp icon.jpg
	elf2nro $< $@ --icon=icon.jpg --nacp=xfoil.nacp
