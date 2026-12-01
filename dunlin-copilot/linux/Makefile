ROOT := ../..
BUILD ?= $(abspath $(ROOT)/build/linux)
PREFIX ?= /usr
DEPS := $(BUILD)/deps
CACHE ?= $(BUILD)/downloads
JOBS ?= 4

CC ?= cc
CFLAGS ?= -O2 -g
CFLAGS += -std=c11 -fPIC -Wall -Wextra
CPPFLAGS += -D_GNU_SOURCE -DDUNLIN_WITH_DSH -I$(DEPS)/include -I$(ROOT)/include -I$(ROOT)/vendor/libyaml/include -include $(ROOT)/modules/config_yaml/build_config.h
WEBKIT ?= $(shell pkg-config --exists webkit2gtk-4.1 && echo webkit2gtk-4.1 || echo webkit2gtk-4.0)
GUI_PKGS := gtk+-3.0 libsecret-1 libxml-2.0 $(WEBKIT)
LIBEDIT_CFLAGS ?= $(shell pkg-config --cflags libedit 2>/dev/null)
LIBEDIT_LIBS ?= -ledit
LINUX_ARCH ?= $(shell dpkg --print-architecture | sed 's/amd64/x64/')
ifeq ($(LINUX_ARCH),x64)
SCRIPT_EXEC := $(BUILD)/dunlin-script-exec
endif
ASSETS := $(BUILD)/ExtensionAssets
ASSET_INSTALLER := $(BUILD)/dunlin-install-assets
STRATEGY_DIR := $(BUILD)/ContextStrategies/extractive
STRATEGY_FILES := $(addprefix $(STRATEGY_DIR)/,dunlin.json strategy.py)
ASSET_INPUTS := $(ROOT)/scripts/prepare-dsh-assets.py $(ROOT)/scripts/build-dsh-web.mjs $(wildcard $(ROOT)/hosts/node-dsh/* $(ROOT)/hosts/python/*.py $(ROOT)/compat/dsh/web/*.*)
PLUGIN_SRC := $(wildcard $(ROOT)/dunlin-compact/plugins/*.c $(ROOT)/dunlin-compact/plugins/agent/*.c $(ROOT)/dunlin-compact/plugins/model/*.c)
CORE_SRC := $(wildcard $(ROOT)/desktop/*.c $(ROOT)/modules/*/*.c $(ROOT)/compat/dsh/*.c $(ROOT)/vendor/libyaml/src/*.c $(ROOT)/dunlin-compact/kernel/*.c $(ROOT)/dunlin-compact/runtime/*.c $(ROOT)/dunlin-compact/platform/*.c) $(PLUGIN_SRC)
CORE_OBJ := $(patsubst $(ROOT)/%.c,$(BUILD)/obj/%.o,$(CORE_SRC))
UI_SRC := $(wildcard *.c)
UI_OBJ := $(patsubst %.c,$(BUILD)/gui/%.o,$(UI_SRC))
DEPS_INPUTS := $(BUILD)/dunlin-deps-inputs
PINS := packaging/prepare_deps.sh packaging/sqlite-pin.json $(DEPS_INPUTS) $(ROOT)/vendor/native-macos/pins.json $(ROOT)/vendor/media-curl/pin.json $(ROOT)/vendor/native-macos/json-c-release-free.json
CORE_ARCHIVES := $(addprefix $(DEPS)/lib/,libjson-c.a libsqlite3.a libcurl.a libssl.a libcrypto.a)
CORE_LIBS := $(CORE_ARCHIVES) -lz -ldl -lpthread -lutil -lm -lpcre2-8 $(shell pkg-config --libs gdk-pixbuf-2.0 libxml-2.0)

.PHONY: all deps core install deb check-backend FORCE
all: $(BUILD)/dunlin-copilot $(BUILD)/command/dunlin $(BUILD)/dunlin-mcp $(BUILD)/dunlin-scoped-exec $(BUILD)/dunlin-admin-install $(SCRIPT_EXEC) $(ASSETS)/assets.json $(STRATEGY_FILES)
$(ASSET_INSTALLER): packaging/install_assets.c $(ROOT)/dunlin-compact/runtime/json.c $(ROOT)/include/dunlin/compact/json.h $(DEPS)/lib/libjson-c.a $(DEPS)/lib/libcrypto.a
	$(CC) $(CFLAGS) -I$(DEPS)/include -I$(ROOT)/include $(filter %.c,$^) $(filter %.a,$^) -ldl -lpthread -o $@
$(BUILD)/dunlin-admin-install: admin/install.c $(ROOT)/dunlin-compact/runtime/json.c $(ROOT)/include/dunlin/compact/json.h $(ROOT)/dunlin-compact/platform/closefrom.h $(DEPS)/lib/libjson-c.a $(DEPS)/lib/libcrypto.a
	$(CC) $(CFLAGS) -I$(DEPS)/include -I$(ROOT)/include $(filter %.c,$^) $(filter %.a,$^) -ldl -lpthread -Wl,-z,relro,-z,now -o $@
$(BUILD)/dunlin-mcp: $(ROOT)/dunlin-command/src/mcp/main.c $(ROOT)/dunlin-compact/runtime/json.c $(ROOT)/modules/local_transport/socket.c $(ROOT)/include/dunlin/local_transport.h $(ROOT)/include/dunlin/compact/json.h $(DEPS)/ready
	$(CC) $(CPPFLAGS) $(CFLAGS) $(ROOT)/dunlin-command/src/mcp/main.c $(ROOT)/dunlin-compact/runtime/json.c $(ROOT)/modules/local_transport/socket.c $(DEPS)/lib/libjson-c.a -o $@
$(BUILD)/dunlin-scoped-exec: $(ROOT)/dunlin-compact/platform/scoped_exec.c $(ROOT)/dunlin-compact/platform/closefrom.h $(ROOT)/dunlin-compact/platform/script_seccomp.h $(ROOT)/dunlin-compact/platform/script_image.h
	@mkdir -p $(@D)
	$(CC) -std=c11 -O2 -Wall -Wextra -DDUNLIN_SCOPED_EXEC_MAIN $< -o $@
$(BUILD)/dunlin-script-exec: $(ROOT)/dunlin-compact/platform/script_exec.c $(ROOT)/dunlin-compact/platform/script_image.h
	@mkdir -p $(@D)
	$(CC) -std=c11 -O2 -Wall -Wextra -static -s -DDUNLIN_SCRIPT_EXEC_MAIN $< -o $@
deps: $(DEPS)/ready
core: $(BUILD)/lib/libdunlin-desktop.so.1

$(STRATEGY_DIR)/%: $(ROOT)/compat/context/extractive/%
	install -Dm644 $< $@

ifneq ($(strip $(DSH_ASSETS)),)
$(ASSETS)/assets.json: $(DSH_ASSETS)/assets.json $(ASSET_INSTALLER)
	"$(ASSET_INSTALLER)" "$(DSH_ASSETS)" "$(ASSETS)" "$(LINUX_ARCH)"
else
$(ASSETS)/assets.json: $(ASSET_INPUTS)
	python3 $(ROOT)/scripts/prepare-dsh-assets.py $(ASSETS) --linux-arch $(LINUX_ARCH)
endif

$(DEPS_INPUTS): packaging/deps_inputs.c $(ROOT)/dunlin-compact/runtime/json.c $(ROOT)/include/dunlin/compact/json.h
	@mkdir -p "$(@D)"
	$(CC) $(CFLAGS) -I$(ROOT)/include $$(pkg-config --cflags json-c libcrypto) $(filter %.c,$^) $$(pkg-config --libs json-c libcrypto) -o "$@"

$(DEPS)/ready: $(PINS)
	sh packaging/prepare_deps.sh "$(abspath $(DEPS_INPUTS))" "$(DEPS)" "$(CACHE)" "$(JOBS)" $(if $(OFFLINE),--offline)

# One producer prepares the complete archive set, including on a cold parallel build.
ifneq ($(filter-out $(wildcard $(CORE_ARCHIVES)),$(CORE_ARCHIVES)),)
$(DEPS)/ready: FORCE
endif
$(CORE_ARCHIVES): | $(DEPS)/ready
	@test -f "$@"

$(BUILD)/obj/desktop/project_image.o: CPPFLAGS += -DDUNLIN_DESKTOP_PIXBUF $(shell pkg-config --cflags gdk-pixbuf-2.0)
$(BUILD)/obj/desktop/web_html.o: CPPFLAGS += $(shell pkg-config --cflags libxml-2.0)
$(BUILD)/obj/desktop/project_files.o: CPPFLAGS += -DDUNLIN_WITH_PCRE2
$(BUILD)/obj/%.o: $(ROOT)/%.c $(DEPS)/ready
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c $< -o $@

# Record the complete object set: adding/removing a translation unit can
# change the library even when a restored object predates the last link.
$(BUILD)/core-sources.list: FORCE
	@mkdir -p $(@D)
	@printf '%s\n' $(sort $(CORE_SRC)) > $@.tmp
	@if cmp -s $@.tmp $@; then rm $@.tmp; else mv $@.tmp $@; fi

$(BUILD)/lib/libdunlin-desktop.so.1: $(CORE_OBJ) $(BUILD)/core-sources.list packaging/desktop.exports $(CORE_ARCHIVES)
	@mkdir -p $(@D)
	$(CC) -shared -Wl,-z,defs,-z,relro,-z,now,-soname,libdunlin-desktop.so.1 -Wl,-Bsymbolic-functions,--version-script=packaging/desktop.exports $(CORE_OBJ) $(CORE_LIBS) -o $@

$(BUILD)/gui/%.o: %.c $(DEPS)/ready
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) -DDUNLIN_WITH_WEBKIT=1 $(shell pkg-config --cflags $(GUI_PKGS)) -MMD -MP -c $< -o $@

$(BUILD)/ui-sources.list: FORCE
	@mkdir -p $(@D)
	@printf '%s\n' $(sort $(UI_SRC)) > $@.tmp
	@if cmp -s $@.tmp $@; then rm $@.tmp; else mv $@.tmp $@; fi

$(BUILD)/dunlin-copilot: $(UI_OBJ) $(BUILD)/ui-sources.list $(BUILD)/lib/libdunlin-desktop.so.1
	$(CC) $(UI_OBJ) -L$(BUILD)/lib -l:libdunlin-desktop.so.1 $(shell pkg-config --libs $(GUI_PKGS)) -Wl,-z,relro,-z,now -Wl,-rpath,'$$ORIGIN/lib:$$ORIGIN/../lib/dunlin-copilot' -o $@

$(BUILD)/command/dunlin: $(BUILD)/lib/libdunlin-desktop.so.1 FORCE
	$(MAKE) -C $(ROOT) BUILD=$(BUILD)/command DESKTOP_SDK=$(BUILD)/lib DESKTOP_SDK_RELOCATABLE=1 DESKTOP_CFLAGS="-D_POSIX_C_SOURCE=200809L -I$(DEPS)/include $(LIBEDIT_CFLAGS)" DESKTOP_LIBS="$(CORE_LIBS)" LIBEDIT_LIBS="$(LIBEDIT_LIBS)" DESKTOP_OWNER_SECRET_CFLAGS="$(shell pkg-config --cflags libsecret-1)" DESKTOP_OWNER_SECRET_LIBS="$(shell pkg-config --libs libsecret-1)" "$@"

install: all $(ASSET_INSTALLER)
	install -Dm755 $(BUILD)/dunlin-scoped-exec $(DESTDIR)$(PREFIX)/libexec/dunlin-scoped-exec
ifneq ($(SCRIPT_EXEC),)
	install -Dm755 $(SCRIPT_EXEC) $(DESTDIR)$(PREFIX)/libexec/dunlin-script-exec
endif
	install -Dm755 $(BUILD)/dunlin-copilot $(DESTDIR)$(PREFIX)/bin/dunlin-copilot
	install -Dm755 $(BUILD)/command/dunlin $(DESTDIR)$(PREFIX)/bin/dunlin
	install -Dm755 $(BUILD)/dunlin-mcp $(DESTDIR)$(PREFIX)/bin/dunlin-mcp
	install -Dm755 $(BUILD)/dunlin-admin-install $(DESTDIR)$(PREFIX)/sbin/dunlin-admin-install
	install -Dm644 $(BUILD)/lib/libdunlin-desktop.so.1 $(DESTDIR)$(PREFIX)/lib/dunlin-copilot/libdunlin-desktop.so.1
	install -Dm644 packaging/org.dunlin.copilot.desktop $(DESTDIR)$(PREFIX)/share/applications/org.dunlin.copilot.desktop
	install -Dm644 ../assets/DunlinCopilot.png $(DESTDIR)$(PREFIX)/share/pixmaps/org.dunlin.copilot.png
	install -d $(DESTDIR)$(PREFIX)/share/dunlin-copilot
	"$(ASSET_INSTALLER)" "$(ASSETS)" "$(DESTDIR)$(PREFIX)/share/dunlin-copilot/ExtensionAssets" "$(LINUX_ARCH)"
	install -d $(DESTDIR)$(PREFIX)/share/dunlin-copilot/ContextStrategies/extractive
	install -m644 $(STRATEGY_FILES) $(DESTDIR)$(PREFIX)/share/dunlin-copilot/ContextStrategies/extractive/
	install -d $(DESTDIR)$(PREFIX)/share/doc/dunlin-copilot
	install -m644 $(DEPS)/licenses/*.txt $(DESTDIR)$(PREFIX)/share/doc/dunlin-copilot/
	install -m644 $(ROOT)/vendor/libyaml/License $(DESTDIR)$(PREFIX)/share/doc/dunlin-copilot/libyaml.txt

deb: all
	sh packaging/deb.sh "$(BUILD)"

check-backend: all
	sh tests/run-displays.sh $(BUILD)/dunlin-copilot

-include $(CORE_OBJ:.o=.d) $(UI_OBJ:.o=.d)
