# Compiler and toolchain definitions
CC        := ntoarmv7-gcc
STRIP     := ntoarm-strip
ZIP       := zip

# Directory structure
SRC_DIR   := src
PKG_DIR   := pkg/init
ZIP_NAME  := volte.zip
VERSION   := $(shell sed -n 's/^Package-Version: *//p' pkg/MANIFEST)

# Output targets
TARGET_BIN := $(PKG_DIR)/ims_manager
TARGET_SO  := $(PKG_DIR)/devnp-volte-swcrypto.so
# The file name carries a revision: the installer may leave a file in place that io-pkt still has mapped, so a
# changed module ships under a new name (bump it, and the name in wifi_epdg_vpn.c, pkg/init/trusted and perms).
TARGET_NATT := $(PKG_DIR)/devnp-volte-natt2.so

# Source files
SRCS_BIN  := daemon_main.c daemon_startup.c daemon_ready.c ims_stats.c radio_state.c carrier_publish.c ims_service.c ims_dca.c wifi_calling.c wifi_epdg_gateway.c wifi_epdg_vpn.c ims_routes.c wifi_alias.c \
             ims_registration.c ims_watchdog.c radio_power.c ims_voice_flag.c daemon_monitor.c daemon_self_test.c ims_patch.c platform_patch.c wifi_patches.c \
             carrier_ims_config.c carrier_lookup.c carrier_profile.c \
             carrier_list.c carrier_list_rows.c carrier_list_apns.c carrier_list_fetch.c \
             platform_paths.c platform_lifecycle.c platform_log.c platform_file.c platform_proc.c daemon_indicator.c ims_status.c \
             app_requests.c dial_state.c app_status.c app_dial.c app_debug_report.c app_parse.c dial_sip_log.c dial_format.c platform_zip.c data_dns.c data_reattach.c \
             platform_pps.c sim_identity.c switches.c
SRCS_BIN  := $(addprefix $(SRC_DIR)/, $(SRCS_BIN))
SRCS_SO   := $(SRC_DIR)/devnp-volte-swcrypto.c

# Object and Dependency files
OBJS_BIN  := $(SRCS_BIN:.c=.o)
OBJS_SO   := $(SRCS_SO:.c=.o)
DEPS      := $(OBJS_BIN:.o=.d) $(OBJS_SO:.o=.d)

# Base CFlags and LDFLags
CFLAGS    := -std=gnu99 -MMD -MP
LDFLAGS   := -lxml2 -lcurl -lpps -lslog2 -lsocket -lz

# Build mode toggle: DEBUG=1 vs Release (default)
ifeq ($(DEBUG), 1)
    CFLAGS += -g -O0 -DDEBUG
    STRIP_CMD = @echo "[*] Debug mode enabled: Skipping strip for $@"
else
    CFLAGS += -O2 -DNDEBUG -fomit-frame-pointer
    STRIP_CMD = @echo "[*] Stripping $@..."; $(STRIP) $@
endif

.PHONY: all clean package help debug test

all: package

# Host-side unit tests for the portable helpers (native compiler + libxml2)
HOST_CC     ?= cc
HOST_XML2   ?= $(shell xml2-config --cflags --libs 2>/dev/null || echo -I/usr/include/libxml2 -lxml2)
TEST_BIN    := tests/test_carrier_config

# Helper target to invoke build with DEBUG=1
debug:
	@$(MAKE) DEBUG=1

# Ensure output directory exists
$(PKG_DIR):
	@mkdir -p $@

# Compile C source files into Object files and generate .d dependency files
%.o: %.c
	@echo "[*] Compiling $<..."
	$(CC) $(CFLAGS) -c $< -o $@

# Compile shared library object file with -fPIC
$(SRC_DIR)/devnp-volte-swcrypto.o: $(SRCS_SO)
	@echo "[*] Compiling $< (PIC)..."
	$(CC) $(CFLAGS) -fPIC -c $< -o $@

# Link and conditionally strip main executable
$(TARGET_BIN): $(OBJS_BIN) | $(PKG_DIR)
	@echo "[*] Linking $@..."
	$(CC) $^ -o $@ $(LDFLAGS)
	$(STRIP_CMD)

# Link and conditionally strip shared library
$(TARGET_SO): $(OBJS_SO) | $(PKG_DIR)
	@echo "[*] Linking shared library $@..."
	$(CC) -shared $^ -o $@
	$(STRIP_CMD)

# io-pkt module that keeps SIP IPsec working inside a NAT-T ePDG tunnel
$(TARGET_NATT): $(SRC_DIR)/devnp-volte-natt.c | $(PKG_DIR)
	@echo "[*] Building io-pkt module $@..."
	@# Not $(CFLAGS): its -MMD would drop a .d file into the package.
	$(CC) -std=gnu99 -O2 -fPIC -shared $< -o $@
	$(STRIP_CMD)

# Include generated dependency files (.d)
-include $(DEPS)

# Pack everything inside pkg/ directory into archive
# The second copy is what an update installs while the old daemon is running; start.sh moves it in.
package: $(TARGET_BIN) $(TARGET_SO) $(TARGET_NATT)
	cp $(TARGET_BIN) $(TARGET_BIN).new
	cp volte-debug.sh pkg/data/volte-debug.sh
	@# The installer prints each trusted path, so an empty init/version-<Package-Version> listed in
	@# init/trusted puts the version on the install screen. start.sh deletes older ones.
	rm -f $(PKG_DIR)/version-*
	touch $(PKG_DIR)/version-$(VERSION)
	grep -v '^version-' $(PKG_DIR)/trusted > $(PKG_DIR)/trusted.tmp
	echo version-$(VERSION) >> $(PKG_DIR)/trusted.tmp
	mv $(PKG_DIR)/trusted.tmp $(PKG_DIR)/trusted
	@echo "[*] Creating archive $(ZIP_NAME)..."
	@# zip -r only adds to an existing archive: start fresh so removed files do not linger.
	@rm -f $(ZIP_NAME)
	@cd pkg && $(ZIP) -r -q ../$(ZIP_NAME) ./*
	@echo "[+] All done! Package created: $(ZIP_NAME)"

# Runs on the build host, not the phone: the carrier code has no QNX dependencies
test:
	@mkdir -p build
	cc -std=gnu99 -Isrc $$(xml2-config --cflags) tests/test_carrier_config.c \
		src/carrier_ims_config.c src/carrier_lookup.c \
		$$(xml2-config --libs) -o build/test_carrier_config
	./build/test_carrier_config
	cc -std=gnu99 -Isrc $$(xml2-config --cflags) tests/test_carrier.c \
		src/carrier_ims_config.c src/carrier_lookup.c src/carrier_profile.c \
		src/carrier_list.c src/carrier_list_rows.c src/carrier_list_apns.c src/carrier_list_fetch.c \
		$$(xml2-config --libs) -lcurl -o build/test_carrier
	./build/test_carrier
	cc -std=gnu99 -Isrc -Itests/qnx tests/test_carrier_reload.c -o build/test_carrier_reload
	./build/test_carrier_reload
	cc -std=gnu99 -Isrc tests/test_radio_reset.c -o build/test_radio_reset
	./build/test_radio_reset
	cc -std=gnu99 -Isrc tests/test_stop_sender.c -o build/test_stop_sender
	./build/test_stop_sender
	cc -std=gnu99 -Isrc tests/test_routes.c -o build/test_routes
	./build/test_routes
	cc -std=gnu99 -Isrc tests/test_alias_repair.c -o build/test_alias_repair
	./build/test_alias_repair
	cc -std=gnu99 -Isrc tests/test_natt_iv.c -o build/test_natt_iv
	./build/test_natt_iv
	cc -std=gnu99 -Isrc tests/test_stop_signal.c -lpthread -o build/test_stop_signal
	./build/test_stop_signal
	cc -std=gnu99 -Isrc -Itests/qnx tests/test_ims_patch.c -o build/test_ims_patch
	./build/test_ims_patch
	cc -std=gnu99 -Isrc -Itests/qnx tests/test_sim_carrier.c -o build/test_sim_carrier
	./build/test_sim_carrier
	cc -std=gnu99 -Isrc tests/test_volte_settings.c src/app_parse.c src/dial_sip_log.c src/dial_format.c src/platform_zip.c src/platform_file.c -o build/test_volte_settings
	./build/test_volte_settings
	cc -std=gnu99 -Wall -Isrc tests/test_dial_format.c src/dial_format.c -o build/test_dial_format
	./build/test_dial_format
	cc -std=gnu99 -Isrc -Itests/qnx tests/test_mobile_dns.c -o build/test_mobile_dns
	./build/test_mobile_dns
	cc -std=gnu99 -Isrc tests/test_data_reattach.c -o build/test_data_reattach
	./build/test_data_reattach
	cc -std=gnu99 -Wall -Wno-unused-function -Isrc -Itests/qnx tests/test_ims_dca.c -o build/test_ims_dca
	./build/test_ims_dca
	cc -std=gnu99 -Wall -Wno-unused-function -Isrc -Itests/qnx tests/test_wifi_epdg_vpn.c -o build/test_wifi_epdg_vpn
	./build/test_wifi_epdg_vpn
	cc -std=gnu99 -Wall -Wno-unused-function -Isrc -Itests/qnx tests/test_app_requests.c src/app_parse.c src/dial_sip_log.c src/dial_format.c -o build/test_app_requests
	./build/test_app_requests
	cc -std=gnu99 -Wall -Wno-unused-function -Isrc -Itests/qnx tests/test_dial_selection.c src/app_parse.c src/dial_sip_log.c src/dial_format.c -o build/test_dial_selection
	./build/test_dial_selection
	cc -std=gnu99 -Wall -Wno-unused-function -Isrc -Itests/qnx tests/test_daemon_startup.c -o build/test_daemon_startup
	./build/test_daemon_startup
	cc -std=gnu99 -Wall -Wno-unused-function -Isrc -Itests/qnx tests/test_daemon_monitor.c -lpthread -o build/test_daemon_monitor
	./build/test_daemon_monitor
	cc -std=gnu99 -Wall -Wno-unused-function -Isrc -Itests/qnx tests/test_ims_health.c -o build/test_ims_health
	./build/test_ims_health
	cc -std=gnu99 -Wall -Wno-unused-function -Isrc -Itests/qnx tests/test_system_ready.c -o build/test_system_ready
	./build/test_system_ready
	cc -std=gnu99 -Wall -Wno-unused-function -Isrc -Itests/qnx tests/test_patched_binaries.c -o build/test_patched_binaries
	./build/test_patched_binaries
	cc -std=gnu99 -Wall -Wno-unused-function -Isrc -Itests/qnx/status -Itests/qnx tests/test_ims_status.c -o build/test_ims_status
	./build/test_ims_status
	cc -std=gnu99 -Wall -Wno-unused-function -Isrc -Itests/qnx/status -Itests/qnx tests/test_daemon_stats.c -o build/test_daemon_stats
	./build/test_daemon_stats
	cc -std=gnu99 -Wall -Wno-unused-function -Isrc -Itests/qnx tests/test_carrier_list_refresh.c -o build/test_carrier_list_refresh
	./build/test_carrier_list_refresh
	cc -std=gnu99 -Wall -Isrc tests/test_switches.c src/platform_file.c -o build/test_switches
	./build/test_switches
	cc -std=gnu99 -Wall -Isrc tests/test_wifi_epdg_gateway.c src/platform_file.c -lpthread -o build/test_wifi_epdg_gateway
	./build/test_wifi_epdg_gateway
	sh tests/test_include_cycles.sh
	sh tests/test_start.sh
	sh tests/test_update.sh
	sh tests/test_cleanup.sh

# Clean object files, dependency files, binaries, and archive
clean:
	@echo "[*] Cleaning build artifacts..."
	rm -f $(OBJS_BIN) $(OBJS_SO) $(DEPS) $(TARGET_BIN) $(TARGET_SO) $(ZIP_NAME) $(TEST_BIN)

help:
	@echo "Usage:"
	@echo "  make               - Build release binaries into pkg/init/ and create $(ZIP_NAME)"
	@echo "  make DEBUG=1       - Build debug binaries (-g -O0, no strip)"
	@echo "  make debug         - Alias for 'make DEBUG=1'"
	@echo "  make -j4           - Parallel build using 4 core workers"
	@echo "  make clean         - Remove object files, generated dependencies, and archive"
	@echo "  make test          - Build and run host-side unit tests (native cc + libxml2)"
