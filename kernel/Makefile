# PiPSX kernel. Called by scripts/build-kernel.sh (CIRCLEHOME, VERSION, SRC, CORE).
VPATH	= $(SRC)
OBJS	= main.o kernel.o display.o audio.o threads.o switch.o files.o storage.o shot.o bluetooth.o btport.o usbinput.o gpiojoy.o logbuffer.o net.o $(CORE)

LIBS	= $(CIRCLEHOME)/addon/fatfs/libfatfs.a \
	  $(CIRCLEHOME)/addon/SDCard/libsdcard.a \
	  $(CIRCLEHOME)/lib/sound/libsound.a \
	  $(CIRCLEHOME)/lib/usb/libusb.a \
	  $(CIRCLEHOME)/lib/input/libinput.a \
	  $(CIRCLEHOME)/lib/fs/libfs.a \
	  $(CIRCLEHOME)/lib/sched/libsched.a \
	  $(CIRCLEHOME)/lib/libcircle.a

include $(CIRCLEHOME)/Rules.mk

# the network: lwIP and net/*.c, one object file, so that its names stay apart
NETSRC	= $(wildcard $(SRC)/net/*.c) $(wildcard $(SRC)/net/lwip/core/*.c) $(wildcard $(SRC)/net/lwip/core/ipv4/*.c) \
	  $(SRC)/net/lwip/netif/ethernet.c $(wildcard $(SRC)/net/lwip/apps/*/*.c) $(wildcard $(SRC)/net/mbedtls/library/*.c)
NETOBJ	= $(NETSRC:$(SRC)/net/%.c=net/%.o) net/fat.o
NETINC	= -I$(SRC)/net/port -I$(SRC)/net/lwip/include -I$(SRC)/net
# TLS for the update (net/https.c); the version as a number for net/update.c
NETTLS	= -I$(SRC)/net/mbedtls -I$(SRC)/net/mbedtls/include -DMBEDTLS_CONFIG_FILE='<px_mbedtls_config.h>' -DBM_ROOTS_FILE=\"$(SRC)/net/roots.bin\"
net/mbedtls/library/%.o: NETINC += $(NETTLS) -w
net/https.o: NETINC += $(NETTLS)
net/https.o: $(SRC)/net/roots.bin
net/update.o: NETINC += -DBM_VERSION=\"$(VERSION)\"
net/update.o: $(SRC)/../VERSION
NETOUT	= bm_net_service bm_net_ip bm_wlan_cfg_on bm_wlan_cfg_set_on bm_wlan_cfg_saved bm_wlan_cfg_save bm_wlan_state bm_wlan_scanning \
	  bm_wlan_count bm_wlan_net bm_wlan_error bm_wlan_ssid bm_wlan_request_scan bm_wlan_request_join bm_net_smb_password \
	  bm_net_set_smb_password net_files_idle px_unix px_net_changed bm_wlan_sign_off bm_aes128_key bm_aes128_enc \
	  bm_upd_service bm_upd_state bm_upd_busy bm_upd_percent bm_upd_error bm_upd_version bm_upd_previous bm_upd_settings_lost \
	  bm_upd_line bm_upd_ask_check bm_upd_ask_start bm_upd_ask_back bm_upd_ask_restart
net.o: $(NETOBJ)
	$(LD) -r -o net/all.o $^
	$(PREFIX)objcopy $(NETOUT:%=--keep-global-symbol=%) net/all.o $@
net/%.o: $(SRC)/net/%.c $(wildcard $(SRC)/net/*.h) $(wildcard $(SRC)/net/port/*.h) $(SRC)/btport.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(NETINC) -c -o $@ $<
net/%.o: $(SRC)/net/%.cpp $(wildcard $(SRC)/net/*.h) $(SRC)/btport.h
	@mkdir -p $(dir $@)
	$(CPP) $(CPPFLAGS) $(NETINC) -c -o $@ $<

INCLUDE	+= -I$(SRC) -I$(CIRCLEHOME)/addon
CPPFLAGS += -DPX_VERSION=\"$(VERSION)\" -DSPLASH_FILE=\"$(SRC)/splash.bin\"

display.o: OPTIMIZE = -O3
display.o: $(SRC)/splash.bin

-include $(DEPS)
