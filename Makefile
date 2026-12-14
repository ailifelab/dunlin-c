CC ?= cc
AR ?= ar
BUILD ?= build
CFLAGS ?= -O2 -g
CPPFLAGS += -Iinclude
CFLAGS += -std=c11 -Wall -Wextra -Wpedantic
DESKTOP_CFLAGS = -D_POSIX_C_SOURCE=200809L $(shell pkg-config --cflags json-c libcurl)
DESKTOP_LIBS = $(shell pkg-config --libs json-c libcurl) -lm -pthread
ifeq ($(shell uname -s),Darwin)
JSON_C_PREFIX ?= /opt/homebrew/opt/json-c
DESKTOP_CFLAGS = -D_DARWIN_C_SOURCE -I$(JSON_C_PREFIX)/include
DESKTOP_LIBS = $(JSON_C_PREFIX)/lib/libjson-c.a -lcurl -lm -framework Security -framework CoreFoundation
MACOS_AUTHORIZATION_SOURCES = desktop/authorization_v2.c
MACOS_GUEST_SOURCES = $(addprefix dunlin-compact/platform/macos/,workspace_guest_command.c workspace_local_command.c workspace_local_bundle.c \
	workspace_guest_publication.c workspace_commit.c \
	workspace_guest_host_execute.c workspace_guest_host_route.c workspace_guest_host_launch.c workspace_guest_operation.c \
	workspace_guest_settlement.c workspace_publish.c workspace_receipt.c workspace_runner_bundle.c workspace_runner_stage.c)
endif
KERNEL = $(patsubst %.c,$(BUILD)/%.o,$(wildcard dunlin-compact/kernel/*.c))
PLUGIN_SOURCES = $(wildcard dunlin-compact/plugins/*.c dunlin-compact/plugins/agent/*.c dunlin-compact/plugins/model/*.c)
DESKTOP = $(patsubst %.c,$(BUILD)/%.o,$(wildcard dunlin-compact/platform/*.c dunlin-compact/runtime/*.c) $(PLUGIN_SOURCES) $(MACOS_GUEST_SOURCES) modules/tool_batch/scheduler.c)
CLI_SOURCES = $(filter-out dunlin-command/src/windows_main.c,$(wildcard dunlin-command/src/*.c)) modules/terminal_display/display.c
CLI = $(patsubst %.c,$(BUILD)/%.o,$(CLI_SOURCES))
LIBEDIT_LIBS ?= -ledit
CLI_LIBS = $(LIBEDIT_LIBS)
CLI_LINK_LIBS = $(DESKTOP_LIBS) $(CLI_LIBS)
ifneq ($(strip $(DESKTOP_SDK)),)
$(BUILD)/dunlin-command/src/main.o: CPPFLAGS += -DDUNLIN_CLI_DESKTOP_SDK
$(BUILD)/dunlin-command/src/desktop_providers.o: CPPFLAGS += -DDUNLIN_CLI_DESKTOP_SDK
$(BUILD)/dunlin-command/src/desktop_owner.o: CPPFLAGS += -DDUNLIN_CLI_DESKTOP_SDK
ifneq ($(strip $(DESKTOP_OWNER_SECRET_LIBS)),)
CLI += $(BUILD)/dunlin-copilot/linux/native_vault.o
$(BUILD)/dunlin-command/src/desktop_owner.o $(BUILD)/dunlin-copilot/linux/native_vault.o: CPPFLAGS += -DDUNLIN_OWNER_SECRET_SERVICE $(DESKTOP_OWNER_SECRET_CFLAGS)
CLI_LIBS += $(DESKTOP_OWNER_SECRET_LIBS)
endif
ifeq ($(shell uname -s),Darwin)
DESKTOP_SDK_LIBRARY ?= libdunlin-desktop.dylib
CLI += $(BUILD)/dunlin-command/src/desktop_owner_macos.o
CLI_LIBS += $(DESKTOP_SDK)/$(DESKTOP_SDK_LIBRARY) -framework LocalAuthentication -framework Foundation
ifeq ($(suffix $(DESKTOP_SDK_LIBRARY)),.a)
CLI_STATIC_SDK = $(DESKTOP_SDK)/$(DESKTOP_SDK_LIBRARY)
CLI_LINK_LIBS = $(CLI_LIBS) $(DESKTOP_LIBS)
endif
else
CLI_LIBS += -L$(DESKTOP_SDK) -l:libdunlin-desktop.so.1
endif
ifeq ($(DESKTOP_SDK_RELOCATABLE),1)
CLI_LIBS += -Wl,-z,relro,-z,now,-rpath,'$$ORIGIN/../lib/dunlin-copilot'
else
ifeq ($(CLI_STATIC_SDK),)
CLI_LIBS += -Wl,-rpath,$(DESKTOP_SDK)
endif
endif
endif
ARCHIVES = $(BUILD)/libdunlin.a $(BUILD)/libdunlin-kernel.a

# Independent C11 active-grant cancellation control; no kernel/desktop deps.
.PHONY: grant-cancellation test-grant-cancellation
grant-cancellation: $(BUILD)/libdunlin-grant-cancellation.a
$(BUILD)/libdunlin-grant-cancellation.a: $(BUILD)/modules/grants/cancellation.o
	$(AR) rcs $@ $^
$(BUILD)/grant-cancellation-test: tests/grant_cancellation.c modules/grants/cancellation.c
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) $^ -pthread -o $@
$(BUILD)/grant-cancellation-fault-test: tests/grant_cancellation.c modules/grants/cancellation.c
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) -DDUNLIN_GRANT_FAULTS -Dmalloc=dl_test_malloc -Dcalloc=dl_test_calloc $^ -pthread -o $@
test-grant-cancellation: $(BUILD)/grant-cancellation-test $(BUILD)/grant-cancellation-fault-test
	$(BUILD)/grant-cancellation-test
	$(BUILD)/grant-cancellation-fault-test
test-agent-contracts: test-grant-cancellation

# Independent explicit context planning; no desktop/model dependencies.
.PHONY: test-context-budget-recommendation
$(BUILD)/context-budget-recommendation-test: tests/context_budget_recommendation.c modules/context/budget.c include/dunlin/context_budget.h
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) -UNDEBUG $(filter %.c,$^) -o $@
test-context-budget-recommendation: $(BUILD)/context-budget-recommendation-test
	$(BUILD)/context-budget-recommendation-test
test-agent-contracts: test-context-budget-recommendation

.PHONY: test-context-advice
$(BUILD)/context-advice-test: tests/context_advice.c modules/context/advice.c modules/context/strategy.c modules/context/target_meter.c modules/context/budget.c include/dunlin/context_advice.h include/dunlin/context_strategy.h include/dunlin/target_meter.h include/dunlin/context_budget.h
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) -UNDEBUG $(filter %.c,$^) -o $@
test-context-advice: $(BUILD)/context-advice-test
	$(BUILD)/context-advice-test
test-agent-contracts: test-context-advice

ifeq ($(shell uname -s),Darwin)
.PHONY: result-capture test-result-capture test-result-capture-bridge test-public-pricing
result-capture: $(BUILD)/libdunlin-result-capture.a
$(BUILD)/result-capture/capture.o: modules/result_capture/capture.c modules/result_capture/capture_internal.h include/dunlin/result_capture.h
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(DESKTOP_CFLAGS) $(CFLAGS) -pthread -c $< -o $@
$(BUILD)/result-capture/storage.o: modules/result_capture/storage_macos.c modules/result_capture/capture_internal.h include/dunlin/result_capture.h
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(DESKTOP_CFLAGS) $(CFLAGS) -pthread -c $< -o $@
$(BUILD)/result-capture/storage-fault.o: modules/result_capture/storage_macos.c modules/result_capture/capture_internal.h include/dunlin/result_capture.h tests/result_capture_faults.h
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(DESKTOP_CFLAGS) $(CFLAGS) -pthread -include tests/result_capture_faults.h -Dpwrite=result_capture_test_pwrite -Dfcntl=result_capture_test_fcntl -c $< -o $@
$(BUILD)/libdunlin-result-capture.a: $(BUILD)/result-capture/capture.o $(BUILD)/result-capture/storage.o $(BUILD)/modules/content/hash.o
	$(AR) rcs $@ $^
$(BUILD)/result-capture-unit: tests/result_capture.c $(BUILD)/libdunlin-result-capture.a $(ARCHIVES)
	$(CC) $(CPPFLAGS) $(DESKTOP_CFLAGS) $(CFLAGS) -UNDEBUG $(filter %.c %.o %.a,$^) $(LDFLAGS) $(DESKTOP_LIBS) -pthread -o $@
$(BUILD)/result-capture-fault: tests/result_capture.c $(BUILD)/result-capture/capture.o $(BUILD)/result-capture/storage-fault.o $(BUILD)/modules/content/hash.o $(ARCHIVES)
	$(CC) $(CPPFLAGS) $(DESKTOP_CFLAGS) $(CFLAGS) -UNDEBUG -DRESULT_CAPTURE_FAULT_HOST $(filter %.c %.o %.a,$^) $(LDFLAGS) $(DESKTOP_LIBS) -pthread -o $@
$(BUILD)/result-capture-loop: tests/result_capture_loop.c tests/result_capture_loop_fixture.h $(BUILD)/result-capture/capture.o $(BUILD)/result-capture/storage-fault.o $(BUILD)/modules/content/hash.o $(ARCHIVES)
	$(CC) $(CPPFLAGS) $(DESKTOP_CFLAGS) $(CFLAGS) -UNDEBUG $(filter %.c %.o %.a,$^) $(LDFLAGS) $(DESKTOP_LIBS) -pthread -o $@
$(BUILD)/result-capture-cpp: tests/result_capture_cpp.cpp $(BUILD)/libdunlin-result-capture.a $(ARCHIVES)
	$(CXX) $(CPPFLAGS) $(DESKTOP_CFLAGS) $(CXXFLAGS) -std=c++17 -UNDEBUG $(filter %.cpp %.o %.a,$^) $(LDFLAGS) $(DESKTOP_LIBS) -pthread -o $@
test-result-capture: $(BUILD)/result-capture-unit $(BUILD)/result-capture-fault $(BUILD)/result-capture-loop $(BUILD)/result-capture-cpp
	@data=$$(mktemp -d "$(abspath $(BUILD))/capture-run.XXXXXX") || exit 1; \
	trap 'rm -r -- "$$data"' EXIT; chmod 700 "$$data"; set -e; \
	for mode in abort artifacts bad-root batch-change batch-subset cancel-after-allocate cancel cold-corrupt coordinator exact invalid-utf8 loop-budget missing-pending-proof missing-provider missing-route-hold missing-target-hold multi-revoke null quota rebind-args rebind-failed rebind-op rebind-source rebind-tx rebind-uncertain route target timeout unknown-bound; do \
	  mkdir -m 700 "$$data/unit-$$mode"; "$(abspath $(BUILD))/result-capture-unit" "$$data/unit-$$mode" "$$mode"; \
	done; \
	for mode in allocation-enospc commit-metadata-eio raw-enospc; do \
	  mkdir -m 700 "$$data/fault-$$mode"; "$(abspath $(BUILD))/result-capture-fault" "$$data/fault-$$mode" "$$mode"; \
	done; \
	for mode in args async-exact exact failed large-budget operation revoke-sync-fault revoke-write-fault source transaction uncertain; do \
	  mkdir -m 700 "$$data/loop-$$mode" "$$data/loop-$$mode/project" "$$data/loop-$$mode/sessions" "$$data/loop-$$mode/capture"; \
	  "$(abspath $(BUILD))/result-capture-loop" "$$data/loop-$$mode/project" "$$data/loop-$$mode/sessions" "$$data/loop-$$mode/capture" "$$mode"; \
	done; \
	mkdir -m 700 "$$data/cpp"; "$(abspath $(BUILD))/result-capture-cpp" "$$data/cpp"
$(BUILD)/result-capture/storage-bridge-test.o: modules/result_capture/storage_macos.c modules/result_capture/capture_internal.h include/dunlin/result_capture.h
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(DESKTOP_CFLAGS) $(CFLAGS) -pthread -Dpwrite=dc_capture_test_pwrite -c $< -o $@
$(BUILD)/result-capture-bridge-test: tests/result_capture_bridge.c desktop/result_capture_bridge.c desktop/result_capture_bridge.h include/dunlin/result_capture.h $(BUILD)/result-capture/capture.o $(BUILD)/result-capture/storage-bridge-test.o $(BUILD)/modules/content/hash.o $(ARCHIVES)
	$(CC) $(CPPFLAGS) $(DESKTOP_CFLAGS) $(CFLAGS) -Idesktop -UNDEBUG $(filter %.c %.o %.a,$^) $(LDFLAGS) $(DESKTOP_LIBS) -lsqlite3 -pthread -o $@
test-result-capture-bridge: $(BUILD)/result-capture-bridge-test
	@data=$$(mktemp -d "$(abspath $(BUILD))/capture-bridge.XXXXXX") || exit 1; \
	trap 'rm -r -- "$$data"' EXIT; chmod 700 "$$data"; set -e; \
	for mode in sql-source-outcome legacy-forward loop-mixed exact no-pending-commit rollback uncertain source-mismatch route-at-ack route-at-dispatch arguments-changed tools-changed missing-table pending-metadata-error pair-rollback pair-update-error pair-metadata-error cold-proposal-args cold-proposal-name cold-sequence cold-source-nul incompatible-schema missing-route-proof ack-inside-transaction finish-during-source finish-without-attempt strict-close-pending strict-close-without-attempt strict-close-pair strict-close-pair-metadata-fault pending-canonical-name pending-loop-name pending-canonical-args; do \
	  mkdir -m 700 "$$data/$$mode"; "$(abspath $(BUILD))/result-capture-bridge-test" "$$data/$$mode" "$$mode"; \
	done
test-agent-contracts: test-result-capture test-result-capture-bridge test-public-pricing
$(BUILD)/public-pricing-test: dunlin-copilot/macos/Sources/DunlinApp/Providers/PublicModelPricing.swift dunlin-copilot/macos/Sources/DunlinApp/Providers/ReferencePriceNumber.swift tests/public_model_pricing.swift
	@mkdir -p $(@D)
	swiftc -parse-as-library -module-cache-path "$(BUILD)/swift-module-cache" $^ -o $@
test-public-pricing: $(BUILD)/public-pricing-test
	$(BUILD)/public-pricing-test
endif

# Independent versioned capability facts; host adapters establish provenance.
# Target-bound measurement contracts; estimates remain explicitly conditional.
.PHONY: test-target-meter test-target-envelope
$(BUILD)/target-meter-test: tests/target_meter.c modules/context/target_meter.c modules/context/budget.c include/dunlin/target_meter.h include/dunlin/context_budget.h
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) -UNDEBUG $(filter %.c,$^) -o $@
$(BUILD)/target-meter-host: tests/target_meter_host.cpp $(BUILD)/modules/context/target_meter.o $(BUILD)/modules/context/budget.o include/dunlin/target_meter.h
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -std=c++11 -Wall -Wextra -Wpedantic -UNDEBUG $(filter %.cpp %.o,$^) $(LDFLAGS) -o $@
test-target-meter: $(BUILD)/target-meter-test $(BUILD)/target-meter-host
	$(BUILD)/target-meter-test
	$(BUILD)/target-meter-host
test-agent-contracts: test-target-meter
# Explicit native macOS host. Use fresh caller-owned BUILD/report paths; the
# runner archives sources/hosts then removes only its own nested build stage.
TARGET_ENVELOPE_REPORT ?= $(BUILD)/target-envelope-report
test-target-envelope:
	python3 -B tests/desktop_target_envelope.py --build $(abspath $(BUILD))/target-envelope --report $(abspath $(TARGET_ENVELOPE_REPORT))

# Shared production envelope assembly; POSIX Runtime, no application or model.
ifneq ($(OS),Windows_NT)
.PHONY: test-context-assembly
$(BUILD)/context-assembly-test: tests/desktop_context_assembly.c desktop/context_assembly.c desktop/target_envelope.c modules/context/target_meter.c modules/context/budget.c modules/context/token_estimate.c modules/content/hash.c $(ARCHIVES) desktop/context_assembly.h desktop/target_envelope.h include/dunlin/target_meter.h modules/context/token_estimate.h
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(DESKTOP_CFLAGS) $(CFLAGS) -UNDEBUG $(filter %.c %.o %.a,$^) $(LDFLAGS) $(DESKTOP_LIBS) -o $@
test-context-assembly: $(BUILD)/context-assembly-test
	@data=$$(mktemp -d "$(abspath $(BUILD))/context-assembly.XXXXXX") || exit 1; \
	trap 'rm -r -- "$$data"' EXIT; chmod 700 "$$data"; \
	$(abspath $(BUILD))/context-assembly-test "$$data"
test-agent-contracts: test-context-assembly
# Caller supplies a frozen private desktop library; never builds a normal app.
.PHONY: test-context-views
test-context-views:
	@test -f "$(CONTEXT_DESKTOP_SDK)" || { echo 'Set CONTEXT_DESKTOP_SDK to an owned frozen desktop test library'; exit 2; }
	@mkdir -p "$(BUILD)"
	$(CC) $(CPPFLAGS) $(DESKTOP_CFLAGS) $(CFLAGS) -UNDEBUG tests/desktop_context_views.c "$(CONTEXT_DESKTOP_SDK)" $(LDFLAGS) -o "$(BUILD)/context-views-test"
	@data=$$(mktemp -d "$(abspath $(BUILD))/context-views.XXXXXX") || exit 1; \
	trap 'rm -r -- "$$data"' EXIT; mkdir -m 700 "$$data/data" "$$data/scratch"; \
	$(abspath $(BUILD))/context-views-test "$$data/data" "$$data/scratch"
ifeq ($(shell uname -s),Darwin)
.PHONY: test-context-reference-advice
test-context-reference-advice:
	@test -f "$(CONTEXT_DESKTOP_SDK)" || { echo 'Set CONTEXT_DESKTOP_SDK to an owned frozen desktop test library'; exit 2; }
	@mkdir -p "$(BUILD)"
	$(CC) $(CPPFLAGS) $(DESKTOP_CFLAGS) $(CFLAGS) -UNDEBUG tests/desktop_context_advice_measurement.c "$(CONTEXT_DESKTOP_SDK)" $(LDFLAGS) -o "$(BUILD)/context-advice-measurement-test"
	@data=$$(mktemp -d "$(abspath $(BUILD))/context-reference-advice.XXXXXX") || exit 1; \
	trap 'rm -r -- "$$data"' EXIT; chmod 700 "$$data"; mkdir -m 700 "$$data/measurement"; set -e; \
	"$(abspath $(BUILD))/context-advice-measurement-test" "$$data/measurement"; \
	for mode in roundtrip strategy input; do \
	  python3 -B tests/desktop_context_reference_advice.py "$(CONTEXT_DESKTOP_SDK)" "$$data/$$mode" "$$mode"; \
	done
.PHONY: test-context-final-admission
.PHONY: test-context-trace
test-context-trace:
	@test -f "$(CONTEXT_DESKTOP_SDK)" || { echo 'Set CONTEXT_DESKTOP_SDK to an owned frozen desktop test library'; exit 2; }
	@mkdir -p "$(BUILD)"
	$(CC) $(CPPFLAGS) $(DESKTOP_CFLAGS) $(CFLAGS) -UNDEBUG -DDUNLIN_WITH_DSH -Idesktop -Ivendor/libyaml/include -include modules/config_yaml/build_config.h tests/desktop_context_trace.c desktop/context_assembly.c "$(CONTEXT_DESKTOP_SDK)" -lsqlite3 $(LDFLAGS) -o "$(BUILD)/context-trace-test"
	"$(BUILD)/context-trace-test" 0
	"$(BUILD)/context-trace-test" 1
test-context-final-admission:
	@test -f "$(CONTEXT_DESKTOP_SDK)" || { echo 'Set CONTEXT_DESKTOP_SDK to an owned frozen desktop test library'; exit 2; }
	@mkdir -p "$(BUILD)"
	$(CC) $(CPPFLAGS) $(DESKTOP_CFLAGS) $(CFLAGS) -UNDEBUG -DDC_CONTEXT_TEST_AFTER -DDUNLIN_WITH_DSH -Idesktop -Ivendor/libyaml/include -include modules/config_yaml/build_config.h tests/desktop_context_final_admission.c desktop/context_assembly.c "$(CONTEXT_DESKTOP_SDK)" -lsqlite3 $(LDFLAGS) -o "$(BUILD)/context-final-admission-test"
	@data=$$(mktemp -d "$(abspath $(BUILD))/context-final-admission.XXXXXX") || exit 1; \
	trap 'rm -r -- "$$data"' EXIT; chmod 700 "$$data"; \
	$(abspath $(BUILD))/context-final-admission-test "$$data"
endif
endif

.PHONY: model-capabilities test-model-capabilities
model-capabilities: $(BUILD)/libdunlin-model-capabilities.a
$(BUILD)/libdunlin-model-capabilities.a: $(BUILD)/modules/context/model_capabilities.o $(BUILD)/modules/content/hash.o
	$(AR) rcs $@ $^
MODEL_CAPABILITIES_JSON_LIB = $(if $(filter Darwin,$(shell uname -s)),$(JSON_C_PREFIX)/lib/libjson-c.a,$(shell pkg-config --libs json-c))
$(BUILD)/model-capabilities-test: tests/model_capabilities.c modules/context/model_capabilities.c modules/content/hash.c dunlin-compact/runtime/json.c include/dunlin/model_capabilities.h
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(DESKTOP_CFLAGS) $(CFLAGS) $(filter %.c,$^) $(MODEL_CAPABILITIES_JSON_LIB) -o $@
test-model-capabilities: $(BUILD)/model-capabilities-test
	$(BUILD)/model-capabilities-test
test-agent-contracts: test-model-capabilities

# Bounded broker pages and read-only platform RPC; no app SDK or native UI.
.PHONY: test-grant-pages
$(BUILD)/grant-pages-test: $(MACOS_AUTHORIZATION_SOURCES) tests/grant_pages.c modules/grants/leases.c desktop/platform_grants.c desktop/reader.c desktop/identity_access.inc modules/grants/broker.c modules/content/hash.c dunlin-compact/runtime/json.c include/dunlin/grant_broker.h include/dunlin/compact/json.h desktop/platform_grants.h desktop/internal.h
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(DESKTOP_CFLAGS) -DDL_GRANT_PAGE_READER_TEST $(filter %.c,$^) -lsqlite3 $(DESKTOP_LIBS) -o $@
test-grant-pages: $(BUILD)/grant-pages-test
	$(BUILD)/grant-pages-test $(abspath $(BUILD))
test-agent-contracts: test-grant-pages

ifeq ($(shell uname -s),Darwin)
.PHONY: test-application-grant-batch
test-application-grant-batch:
	python3 -B tests/application_grant_batch.py $(BUILD)/application-grant-batch
test-agent-contracts: test-application-grant-batch
endif

.PHONY: all runtime-data kernel test check test-kernel
all: runtime-data $(BUILD)/dunlin
runtime-data:
	@mkdir -p runtime-data/work runtime-data/sessions
	@chmod 700 runtime-data/work runtime-data/sessions
kernel: $(BUILD)/libdunlin-kernel.a

# Independently linkable POSIX identity catalog. Consumers link json-c and SQLite.
ifeq ($(shell uname -s),Darwin)
IDENTITY_CPPFLAGS ?= -D_DARWIN_C_SOURCE -I$(JSON_C_PREFIX)/include
else
IDENTITY_CPPFLAGS ?= $(shell pkg-config --cflags json-c sqlite3)
endif
PREFIX ?= /usr/local
IDENTITY_SOURCES = modules/identity/identity.c dunlin-compact/runtime/json.c dunlin-compact/plugins/text.c
IDENTITY_OBJECTS = $(patsubst %.c,$(BUILD)/identity-sdk/%.o,$(IDENTITY_SOURCES))

.PHONY: identity install-identity
identity: $(BUILD)/libdunlin-identity.a
install-identity: identity
	install -d "$(DESTDIR)$(PREFIX)/include/dunlin" "$(DESTDIR)$(PREFIX)/lib"
	install -m 644 include/dunlin/identity.h "$(DESTDIR)$(PREFIX)/include/dunlin/identity.h"
	install -m 644 "$(BUILD)/libdunlin-identity.a" "$(DESTDIR)$(PREFIX)/lib/libdunlin-identity.a"
$(BUILD)/libdunlin-identity.a: $(IDENTITY_OBJECTS)
	$(AR) rcs $@ $^
$(BUILD)/identity-sdk/%.o: %.c
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(IDENTITY_CPPFLAGS) $(CFLAGS) -fPIC -MMD -MP -c $< -o $@
-include $(IDENTITY_OBJECTS:.o=.d)

# Lightweight trusted graph uses the same SQLite schema as Desktop.
GRAPH_SOURCES = modules/knowledge/graph_store.c modules/knowledge/host_graph.c dunlin-compact/plugins/text.c
GRAPH_OBJECTS = $(patsubst %.c,$(BUILD)/graph-sdk/%.o,$(GRAPH_SOURCES))

.PHONY: knowledge-graph install-knowledge-graph
knowledge-graph: $(BUILD)/libdunlin-knowledge-graph.a
install-knowledge-graph: knowledge-graph
	install -d "$(DESTDIR)$(PREFIX)/include/dunlin" "$(DESTDIR)$(PREFIX)/lib"
	install -m 644 include/dunlin/knowledge_graph.h "$(DESTDIR)$(PREFIX)/include/dunlin/knowledge_graph.h"
	install -m 644 include/dunlin/host_knowledge_graph.h "$(DESTDIR)$(PREFIX)/include/dunlin/host_knowledge_graph.h"
	install -m 644 "$(BUILD)/libdunlin-knowledge-graph.a" "$(DESTDIR)$(PREFIX)/lib/libdunlin-knowledge-graph.a"
$(BUILD)/libdunlin-knowledge-graph.a: $(GRAPH_OBJECTS)
	$(AR) rcs $@ $^
$(BUILD)/graph-sdk/%.o: %.c
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(SQLITE_CPPFLAGS) $(CFLAGS) -fPIC -MMD -MP -c $< -o $@
-include $(GRAPH_OBJECTS:.o=.d)

$(BUILD)/dunlin-compact/kernel/%.o: dunlin-compact/kernel/%.c
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c $< -o $@
$(BUILD)/%.o: %.c
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(DESKTOP_CFLAGS) $(CFLAGS) -MMD -MP -c $< -o $@
$(BUILD)/dunlin-command/src/desktop_owner_macos.o: dunlin-command/src/desktop_owner_macos.m include/dunlin/native_vault_macos.h include/dunlin/account_credentials.h
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) -fobjc-arc -c $< -o $@
$(BUILD)/libdunlin-kernel.a: $(KERNEL)
	$(AR) rcs $@ $^
$(BUILD)/libdunlin.a: $(DESKTOP)
	$(AR) rcs $@ $^
$(BUILD)/dunlin: $(CLI) $(ARCHIVES) $(CLI_STATIC_SDK)
	$(CC) $(CFLAGS) $(LDFLAGS) $(CLI) $(ARCHIVES) $(CLI_LINK_LIBS) -o $@
$(BUILD)/kernel-test: $(BUILD)/tests/kernel.o $(BUILD)/libdunlin-kernel.a
	$(CC) $(CFLAGS) $(LDFLAGS) $^ -o $@
$(BUILD)/model-test: $(BUILD)/tests/model_unit.o $(ARCHIVES)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(DESKTOP_LIBS) -o $@
test-kernel: $(BUILD)/kernel-test
	$(BUILD)/kernel-test
	$(BUILD)/kernel-test --trace > $(BUILD)/kernel.trace
	diff -u tests/cordis/expected.trace $(BUILD)/kernel.trace
check: test-agent-suite
test: all test-kernel test-agent test-embed $(BUILD)/model-test
	$(BUILD)/model-test
	LC_ALL=C.UTF-8 PYTHONDONTWRITEBYTECODE=1 python3 tests/launcher.py
	LC_ALL=C.UTF-8 PYTHONDONTWRITEBYTECODE=1 python3 tests/cli.py $(BUILD)/dunlin
	LC_ALL=C.UTF-8 PYTHONDONTWRITEBYTECODE=1 python3 tests/model_e2e.py $(BUILD)/dunlin
$(BUILD)/platform-random-test: $(BUILD)/tests/platform_random.o $(BUILD)/dunlin-compact/platform/random.o
	$(CC) $(CFLAGS) $(LDFLAGS) $^ -o $@
.PHONY: test-platform-random
test-platform-random: $(BUILD)/platform-random-test
	$(BUILD)/platform-random-test
test: test-platform-random
$(BUILD)/platform-clock-test: $(BUILD)/tests/platform_clock.o $(BUILD)/dunlin-compact/platform/clock.o
	$(CC) $(CFLAGS) $(LDFLAGS) $^ -o $@
.PHONY: test-platform-clock
test-platform-clock: $(BUILD)/platform-clock-test
	$(BUILD)/platform-clock-test
test: test-platform-clock

$(BUILD)/http-get-test: $(BUILD)/tests/http_get.o $(ARCHIVES)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(DESKTOP_LIBS) -o $@
.PHONY: test-http-get
test-http-get: $(BUILD)/http-get-test
	$(BUILD)/http-get-test
test: test-http-get

$(BUILD)/http-poll-test: $(BUILD)/tests/http_poll.o
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(DESKTOP_LIBS) -o $@
.PHONY: test-http-poll
test-http-poll: $(BUILD)/http-poll-test
	python3 -B tests/http_poll.py $(BUILD)/http-poll-test

$(BUILD)/permission-modes-test: $(BUILD)/tests/permission_modes.o $(ARCHIVES)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(DESKTOP_LIBS) -o $@
.PHONY: test-permission-modes
test-permission-modes: $(BUILD)/permission-modes-test
	$(BUILD)/permission-modes-test
test: test-permission-modes

$(BUILD)/credential-broker-test: $(BUILD)/tests/credential_broker.o $(ARCHIVES)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(DESKTOP_LIBS) -o $@
.PHONY: test-credential-broker
test-credential-broker: $(BUILD)/credential-broker-test
	$(BUILD)/credential-broker-test
test: test-credential-broker
-include $(KERNEL:.o=.d) $(DESKTOP:.o=.d) $(wildcard $(BUILD)/dunlin-command/src/*.d) $(wildcard $(BUILD)/tests/*.d)

$(BUILD)/agent-test: $(BUILD)/tests/agent_unit.o $(ARCHIVES)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(DESKTOP_LIBS) -o $@
.PHONY: test-agent
test-agent: $(BUILD)/agent-test
	$(BUILD)/agent-test

$(BUILD)/embed-test: $(BUILD)/tests/embed.o $(ARCHIVES)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(DESKTOP_LIBS) -o $@
.PHONY: test-embed
test-embed: $(BUILD)/embed-test
	$(BUILD)/embed-test

$(BUILD)/cli-policy-test: $(BUILD)/tests/cli_policy.o $(BUILD)/dunlin-command/src/policy.o $(BUILD)/dunlin-command/src/live.o $(BUILD)/dunlin-command/src/tools_live.o $(ARCHIVES)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(DESKTOP_LIBS) $(CLI_LIBS) -o $@
.PHONY: test-cli-policy
test-cli-policy: $(BUILD)/cli-policy-test
	$(BUILD)/cli-policy-test
test: test-cli-policy

.PHONY: test-headers test-embedded
test-headers: all
	PYTHONDONTWRITEBYTECODE=1 python3 tests/public_headers.py $(BUILD)
test-embedded:
	./scripts/test-embedded.sh $(BUILD)/embedded

$(BUILD)/agent-async-test: $(BUILD)/tests/agent_async.o $(ARCHIVES)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(DESKTOP_LIBS) -o $@
.PHONY: test-agent-async
test-agent-async: $(BUILD)/agent-async-test
	$(BUILD)/agent-async-test

$(BUILD)/agent-contracts-test: $(BUILD)/tests/agent_contracts.o $(ARCHIVES)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(DESKTOP_LIBS) -o $@
$(BUILD)/runtime-profiles-test: $(BUILD)/tests/runtime_profiles.o $(ARCHIVES)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(DESKTOP_LIBS) -o $@
$(BUILD)/runtime-workspace-permissions-test: $(BUILD)/tests/runtime_workspace_permissions.o $(ARCHIVES)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(DESKTOP_LIBS) -o $@
.PHONY: test-runtime-workspace-permissions
test-runtime-workspace-permissions: $(BUILD)/runtime-workspace-permissions-test
	$(BUILD)/runtime-workspace-permissions-test $(abspath $(BUILD))
test-agent-contracts test-runtime-profiles: test-runtime-workspace-permissions
$(BUILD)/dunlin-compact/runtime/runtime_faults.o: dunlin-compact/runtime/runtime.c
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(DESKTOP_CFLAGS) $(CFLAGS) -Djson_object_object_add=dunlin_profile_test_add -MMD -MP -c $< -o $@
$(BUILD)/tests/runtime_profiles_faults.o: tests/runtime_profiles.c
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(DESKTOP_CFLAGS) $(CFLAGS) -DDUNLIN_PROFILE_FAULTS -MMD -MP -c $< -o $@
$(BUILD)/dunlin-compact/platform/session_faults.o: dunlin-compact/platform/session.c
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(DESKTOP_CFLAGS) $(CFLAGS) -DDUNLIN_SESSION_FAULTS -MMD -MP -c $< -o $@
$(BUILD)/runtime-profiles-faults-test: $(BUILD)/tests/runtime_profiles_faults.o $(BUILD)/dunlin-compact/runtime/runtime_faults.o $(BUILD)/dunlin-compact/platform/session_faults.o $(ARCHIVES)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(DESKTOP_LIBS) -o $@
$(BUILD)/dunlin-compact/platform/session_purge_faults.o: dunlin-compact/platform/session.c dunlin-compact/platform/session_purge.inc
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(DESKTOP_CFLAGS) $(CFLAGS) -DDUNLIN_SESSION_PURGE_FAULTS -MMD -MP -c $< -o $@
$(BUILD)/person-session-purge-test: $(BUILD)/tests/person_session_purge.o $(BUILD)/dunlin-compact/platform/session_purge_faults.o $(ARCHIVES)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(DESKTOP_LIBS) -o $@
.PHONY: test-person-session-purge
test-person-session-purge: $(BUILD)/person-session-purge-test
	@set -eu; data=$$(mktemp -d "$(abspath $(BUILD))/person-purge.XXXXXX"); \
	trap 'rm -r -- "$$data"' EXIT; $(abspath $(BUILD))/person-session-purge-test "$$data" --interrupt
test-agent-contracts: test-person-session-purge
$(BUILD)/protocol-test: $(BUILD)/tests/protocol_unit.o $(BUILD)/tests/protocol_responses_unit.o $(ARCHIVES)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(DESKTOP_LIBS) -o $@
.PHONY: test-agent-contracts test-runtime-profiles test-protocol test-shell-profiles test-agent-suite
$(BUILD)/installation-policy-test: $(BUILD)/tests/installation_policy.o $(ARCHIVES)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(DESKTOP_LIBS) -o $@
.PHONY: test-installation-policy
test-installation-policy: $(BUILD)/installation-policy-test
	$(BUILD)/installation-policy-test
test-agent-contracts: test-installation-policy
test-agent-contracts: $(BUILD)/agent-contracts-test
	$(BUILD)/agent-contracts-test
ifeq ($(shell uname -s),Darwin)
$(BUILD)/macos-timeout-budget-test: tests/macos_timeout_budget.c tests/agent_contracts.c $(ARCHIVES)
	$(CC) $(CPPFLAGS) $(DESKTOP_CFLAGS) $(CFLAGS) -UNDEBUG $(LDFLAGS) $(filter-out tests/agent_contracts.c,$^) $(DESKTOP_LIBS) -o $@
.PHONY: test-macos-timeout-budget
test-macos-timeout-budget: $(BUILD)/macos-timeout-budget-test
	$(BUILD)/macos-timeout-budget-test
endif
test-runtime-profiles: $(BUILD)/runtime-profiles-test $(BUILD)/runtime-profiles-faults-test
	$(BUILD)/runtime-profiles-test
	$(BUILD)/runtime-profiles-faults-test
# Optional reservation ABI behavior uses actual POSIX sessions and pthreads.
# Both hosts require an explicit private scratch root; never run in user CWD.
ifneq ($(OS),Windows_NT)
.PHONY: test-agent-reservation test-runtime-reservation
$(BUILD)/agent-reservation-test: tests/agent_reservation.c $(ARCHIVES) include/dunlin/compact/agent_reservation.h
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(DESKTOP_CFLAGS) $(CFLAGS) -UNDEBUG $(LDFLAGS) $(filter %.c %.o %.a,$^) $(DESKTOP_LIBS) -pthread -o $@
$(BUILD)/runtime-reservation-test: tests/runtime_reservation.c $(ARCHIVES) include/dunlin/compact/agent_reservation.h include/dunlin/compact/runtime.h
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(DESKTOP_CFLAGS) $(CFLAGS) -UNDEBUG $(LDFLAGS) $(filter %.c %.o %.a,$^) $(DESKTOP_LIBS) -pthread -o $@
test-agent-reservation: $(BUILD)/agent-reservation-test
	@data=$$(mktemp -d "$(abspath $(BUILD))/agent-reservation.XXXXXX") || exit 1; \
	trap 'rm -r -- "$$data"' EXIT; chmod 700 "$$data"; \
	$(abspath $(BUILD))/agent-reservation-test "$$data"
test-runtime-reservation: $(BUILD)/runtime-reservation-test
	@data=$$(mktemp -d "$(abspath $(BUILD))/runtime-reservation.XXXXXX") || exit 1; \
	trap 'rm -r -- "$$data"' EXIT; chmod 700 "$$data"; mkdir -m 700 "$$data/work"; \
	$(abspath $(BUILD))/runtime-reservation-test "$$data"
test-agent-contracts: test-agent-reservation test-runtime-reservation
endif
test-protocol: all $(BUILD)/protocol-test
	$(BUILD)/protocol-test
	LC_ALL=C.UTF-8 PYTHONDONTWRITEBYTECODE=1 python3 tests/protocol_e2e.py $(BUILD)/dunlin
test-shell-profiles: all
	LC_ALL=C.UTF-8 PYTHONDONTWRITEBYTECODE=1 python3 tests/shell_profiles.py $(BUILD)/dunlin
test-agent-suite: test test-agent-contracts test-runtime-profiles test-protocol test-shell-profiles test-headers test-embedded
test: test-fixture
.PHONY: test-fixture
test-fixture:
	PYTHONDONTWRITEBYTECODE=1 python3 tests/test_mock_model.py
	PYTHONDONTWRITEBYTECODE=1 python3 tests/test_agent_runner.py
-include $(BUILD)/dunlin-compact/runtime/runtime_faults.d $(BUILD)/dunlin-compact/platform/session_faults.d

$(BUILD)/intent-test: $(BUILD)/tests/intent_unit.o $(ARCHIVES)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(DESKTOP_LIBS) -o $@
.PHONY: test-intent-progress
test-intent-progress: all $(BUILD)/intent-test
	$(BUILD)/intent-test
	PYTHONDONTWRITEBYTECODE=1 python3 tests/intent_progress.py $(BUILD)/dunlin
test: test-intent-progress

.PHONY: test-shell-live-ui
test-shell-live-ui: all
	PYTHONDONTWRITEBYTECODE=1 python3 tests/shell_live_ui.py $(BUILD)/dunlin
test: test-shell-live-ui

# Private Loop allocation/ownership regression; production build has no hooks.
$(BUILD)/dunlin-compact/plugins/agent/loop_faults.o: dunlin-compact/plugins/agent/loop.c
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(DESKTOP_CFLAGS) $(CFLAGS) -Djson_object_new_object=dunlin_loop_test_object -Djson_object_new_array=dunlin_loop_test_array -Djson_object_new_string=dunlin_loop_test_string -Djson_object_new_int=dunlin_loop_test_int -Djson_object_new_boolean=dunlin_loop_test_bool -Djson_object_object_add=dunlin_loop_test_add -Djson_object_array_add=dunlin_loop_test_push -MMD -MP -c $< -o $@
$(BUILD)/loop-alloc-test: $(BUILD)/tests/loop_alloc.o $(BUILD)/dunlin-compact/plugins/agent/loop_faults.o $(ARCHIVES)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(DESKTOP_LIBS) -o $@
.PHONY: test-loop-alloc
test-loop-alloc: $(BUILD)/loop-alloc-test
	$(BUILD)/loop-alloc-test
test-agent-contracts: test-loop-alloc

$(BUILD)/dunlin-compact/platform/session_list_faults.o: dunlin-compact/platform/session.c
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(DESKTOP_CFLAGS) $(CFLAGS) -Djson_object_array_add=dunlin_session_test_push -MMD -MP -c $< -o $@
$(BUILD)/session-list-alloc-test: $(BUILD)/tests/session_list_alloc.o $(BUILD)/dunlin-compact/platform/session_list_faults.o $(ARCHIVES)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(DESKTOP_LIBS) -o $@
.PHONY: test-session-list-alloc
test-session-list-alloc: $(BUILD)/session-list-alloc-test
	$(BUILD)/session-list-alloc-test
test-agent-contracts: test-session-list-alloc

# Optional inbound MCP stdio bridge. It never opens the desktop store or loads
# model credentials; the running native GUI must own the descriptor.
.PHONY: mcp-server
mcp-server: $(BUILD)/dunlin-mcp
$(BUILD)/dunlin-mcp: dunlin-command/src/mcp/main.c dunlin-compact/runtime/json.c modules/local_transport/socket.c include/dunlin/compact/json.h include/dunlin/local_transport.h
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(DESKTOP_CFLAGS) $(CFLAGS) $(LDFLAGS) dunlin-command/src/mcp/main.c dunlin-compact/runtime/json.c modules/local_transport/socket.c $(if $(filter Darwin,$(shell uname -s)),$(JSON_C_PREFIX)/lib/libjson-c.a,$(shell pkg-config --libs json-c)) -o $@

# Optional shared task progress contract, exercised by an app-independent C host.
$(BUILD)/agent-progress-test: $(BUILD)/tests/agent_progress.o $(BUILD)/modules/agent_progress/progress.o $(ARCHIVES)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(DESKTOP_LIBS) -o $@
.PHONY: test-agent-progress
test-agent-progress: $(BUILD)/agent-progress-test
	$(BUILD)/agent-progress-test
test-agent-contracts: test-agent-progress

.PHONY: clean
clean:
	rm -rf $(BUILD)/*.o $(BUILD)/*.a $(BUILD)/*.d
	rm -rf $(BUILD)/dunlin $(BUILD)/dunlin-mcp
	rm -rf $(BUILD)/*-test
	rm -rf $(BUILD)/dunlin-compact $(BUILD)/dunlin-command
	rm -rf $(BUILD)/modules $(BUILD)/tests
	rm -rf $(BUILD)/identity-sdk $(BUILD)/graph-sdk
	rm -rf $(BUILD)/dunlin-copilot
