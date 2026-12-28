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
TARGET_NATT := $(PKG_DIR)/devnp-volte-natt3.so

# Source files
SRCS_BIN  := daemon_main.c daemon_startup.c daemon_ready.c ims_stats.c radio_state.c carrier_publish.c ims_service.c ims_tunnel.c ims_dca.c wifi_calling.c wifi_epdg_gateway.c wifi_epdg_vpn.c wifi_epdg_login.c ims_routes.c ims_snapshot.c ims_ipsec.c wifi_alias.c \
             ims_registration.c ims_watchdog.c radio_power.c radio_gps.c ims_voice_flag.c daemon_monitor.c daemon_self_test.c ims_patch.c platform_patch.c wifi_patches.c \
             carrier_ims_config.c carrier_lookup.c carrier_profile.c \
             carrier_list.c carrier_list_rows.c carrier_list_apns.c carrier_list_fetch.c \
             platform_paths.c platform_lifecycle.c platform_log.c platform_file.c platform_proc.c daemon_indicator.c ims_status.c \
             app_requests.c dial_state.c app_status.c app_dial.c app_debug_report.c app_parse.c dial_sip_log.c dial_format.c platform_zip.c data_dns.c data_reattach.c \
             platform_pps.c sim_identity.c switches.c modem_log.c daemon_handover_flag.c daemon_ims_unload.c daemon_idle.c
SRCS_BIN  := $(addprefix $(SRC_DIR)/, $(SRCS_BIN))
SRCS_SO   := $(SRC_DIR)/devnp-volte-swcrypto.c

# Object and Dependency files
OBJS_BIN  := $(SRCS_BIN:.c=.o)
OBJS_SO   := $(SRCS_SO:.c=.o)
DEPS      := $(OBJS_BIN:.o=.d) $(OBJS_SO:.o=.d)

# Base CFlags and LDFLags
# -Wextra flags every `= {0}` on this gcc.
WARN      := -Wall -Wextra -Wno-missing-field-initializers
CFLAGS    := -std=gnu99 $(WARN) -MMD -MP
LDFLAGS   := -lxml2 -lcurl -lpps -lslog2 -lsocket -lz

# Build mode toggle: DEBUG=1 vs Release (default)
ifeq ($(DEBUG), 1)
    CFLAGS += -g -O0 -DDEBUG
    STRIP_CMD = @echo "[*] Debug mode enabled: Skipping strip for $@"
else
    CFLAGS += -O2 -DNDEBUG -fomit-frame-pointer
    STRIP_CMD = @echo "[*] Stripping $@..."; $(STRIP) $@
endif

.PHONY: all clean package package-debug package-slim release help debug test

all: package

# Host-side unit tests: native compiler, libxml2 and libcurl. Most tests #include the sources they test, next
# to fakes of the phone; SRC_<test> lists the sources a test links instead. Built with ASan and UBSan, and an
# undefined-behaviour report fails the test: `make test SAN=` builds without them.
HOST_CC     ?= cc
HOST_XML2_CFLAGS ?= $(shell xml2-config --cflags 2>/dev/null || echo -I/usr/include/libxml2)
HOST_XML2_LIBS   ?= $(shell xml2-config --libs 2>/dev/null || echo -lxml2)
SAN         ?= -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer -g
HOST_CFLAGS := -std=gnu99 -Wall -Wno-unused-function $(SAN) -Isrc -Itests/qnx $(HOST_XML2_CFLAGS)
HOST_LIBS   := $(HOST_XML2_LIBS) -lcurl $(if $(filter -lz,$(HOST_XML2_LIBS)),,-lz) $(if $(filter -lpthread,$(HOST_XML2_LIBS)),,-lpthread)

TESTS := carrier_config carrier carrier_reload radio_reset stop_sender routes alias_repair natt_iv stop_signal \
         ims_patch sim_carrier volte_settings dial_format mobile_dns data_reattach ims_dca wifi_epdg_vpn \
         app_requests dial_selection daemon_startup daemon_monitor ims_health system_ready patched_binaries \
         ims_status daemon_stats carrier_list_refresh switches wifi_epdg_gateway ims_ipsec ims_snapshot ims_tunnel modem_log \
         handover_flag ims_unload wifi_epdg_login daemon_idle ims_watchdog radio_gps
TEST_BINS := $(addprefix build/test_, $(TESTS))

SRC_carrier_config    := carrier_ims_config.c carrier_lookup.c
SRC_carrier           := carrier_ims_config.c carrier_lookup.c carrier_profile.c carrier_list.c carrier_list_rows.c \
                         carrier_list_apns.c carrier_list_fetch.c
SRC_volte_settings    := app_parse.c dial_sip_log.c dial_format.c platform_zip.c platform_file.c
SRC_dial_format       := dial_format.c
SRC_app_requests      := app_parse.c dial_sip_log.c dial_format.c
SRC_dial_selection    := app_parse.c dial_sip_log.c dial_format.c
SRC_switches          := platform_file.c
SRC_wifi_epdg_gateway := platform_file.c
# These two read the IMS status through another fake of <sys/pps.h>, searched first.
INC_ims_status        := -Itests/qnx/status
INC_daemon_stats      := -Itests/qnx/status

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
	$(CC) -std=gnu99 $(WARN) -O2 -fPIC -shared $< -o $@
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

# The same package plus pkg-debug/: it records the modem's LTE bearer messages and the IKE packets on Wi-Fi for the
# debug report.
DEBUG_PKG := build/pkg-debug
package-debug: package
	rm -rf $(DEBUG_PKG) volte-$(VERSION)-debug.zip
	mkdir -p build
	cp -R pkg $(DEBUG_PKG)
	cp pkg-debug/data/* $(DEBUG_PKG)/data/
	cd pkg-debug/data && for f in *; do echo "$$f:0:0:644"; done >> ../../$(DEBUG_PKG)/data/perms
	sed 's/^\(Package-Version:.*\)$$/\1-debug/' pkg/MANIFEST > $(DEBUG_PKG)/MANIFEST
	mv $(DEBUG_PKG)/init/version-$(VERSION) $(DEBUG_PKG)/init/version-$(VERSION)-debug
	sed 's/^version-.*/&-debug/' pkg/init/trusted > $(DEBUG_PKG)/init/trusted
	cd $(DEBUG_PKG) && $(ZIP) -r -q ../../volte-$(VERSION)-debug.zip ./*
	@echo "[+] Package created: volte-$(VERSION)-debug.zip"

# The same package without the log snapshots the daemon takes on its own (data/low-log). The debug report still works.
SLIM_PKG := build/pkg-slim
package-slim: package
	rm -rf $(SLIM_PKG) volte-$(VERSION)-slim.zip
	mkdir -p build
	cp -R pkg $(SLIM_PKG)
	echo on > $(SLIM_PKG)/data/low-log
	echo "low-log:0:0:644" >> $(SLIM_PKG)/data/perms
	sed 's/^\(Package-Version:.*\)$$/\1-slim/' pkg/MANIFEST > $(SLIM_PKG)/MANIFEST
	mv $(SLIM_PKG)/init/version-$(VERSION) $(SLIM_PKG)/init/version-$(VERSION)-slim
	sed 's/^version-.*/&-slim/' pkg/init/trusted > $(SLIM_PKG)/init/trusted
	cd $(SLIM_PKG) && $(ZIP) -r -q ../../volte-$(VERSION)-slim.zip ./*
	@echo "[+] Package created: volte-$(VERSION)-slim.zip"

# GitHub gets the -slim package under the plain name, volte-<version>.zip. Runs on the computer with gh, not in the NDK
# image, so it uploads a zip already built. A draft: nothing is public until it is published on GitHub. Push the tag first.
release:
	@unzip -p volte-$(VERSION).zip MANIFEST | grep -q '^Package-Version: $(VERSION)-slim' || \
		{ echo "volte-$(VERSION).zip is not the -slim package: make package-slim, then rename volte-$(VERSION)-slim.zip to it"; exit 1; }
	gh release create v$(VERSION) volte-$(VERSION).zip --repo zsavajji/bb10-volte --title $(VERSION) --draft --verify-tag --notes ""

# Runs on the build host, not the phone. A test is rebuilt when any source, test header or fake changes.
TEST_DEPS := $(wildcard src/*.c src/*.h tests/*.h tests/qnx/*.h tests/qnx/sys/*.h tests/qnx/status/sys/*.h)

build/test_%: tests/test_%.c $(TEST_DEPS)
	@mkdir -p build
	$(HOST_CC) $(INC_$*) $(HOST_CFLAGS) $< $(addprefix src/, $(SRC_$*)) $(HOST_LIBS) -o $@

test: $(TEST_BINS)
	@for t in $(TEST_BINS); do echo "== $$t"; ./$$t || exit 1; done
	sh tests/test_include_cycles.sh
	sh tests/test_start.sh
	sh tests/test_update.sh
	sh tests/test_cleanup.sh
	sh tests/test_scrub.sh

# Clean object files, dependency files, binaries, and archive
clean:
	@echo "[*] Cleaning build artifacts..."
	rm -f $(OBJS_BIN) $(OBJS_SO) $(DEPS) $(TARGET_BIN) $(TARGET_BIN).new $(TARGET_SO) $(TARGET_NATT) $(ZIP_NAME)
	rm -rf build

help:
	@echo "Usage:"
	@echo "  make               - Build release binaries into pkg/init/ and create $(ZIP_NAME)"
	@echo "  make DEBUG=1       - Build debug binaries (-g -O0, no strip)"
	@echo "  make package-debug - The package plus the modem message capture, as volte-<version>-debug.zip"
	@echo "  make package-slim  - The package without automatic log snapshots, as volte-<version>-slim.zip"
	@echo "  make release       - Draft a GitHub release with the -slim package (tag pushed first)"
	@echo "  make debug         - Alias for 'make DEBUG=1'"
	@echo "  make -j4           - Parallel build using 4 core workers"
	@echo "  make clean         - Remove object files, generated dependencies, and archive"
	@echo "  make test          - Build and run host-side unit tests (native cc, libxml2, libcurl; ASan and UBSan)"
	@echo "  make test SAN=     - The same without the sanitizers"
