# Shared build rules for kexts in LegacyMacKexts.
# Expects the including kext Makefile to define:
#   PRODUCT      - Bundle and binary name (e.g. KeplerFixup)
#   BUNDLE_ID    - CFBundleIdentifier (e.g. org.legacymackexts.KeplerFixup)
#   CXX_SRCS     - Kernel C++ source files (relative to kext dir)
#   C_SRCS       - Kernel C source files (relative to kext dir)
#   POLICY_SRCS  - Host-testable C++ source files (no kernel headers)
#   TEST_SRCS    - Host unit test C++ source files
# Optional:
#   USE_LILU         - 1 (default) to compile Lilu plugin_start.cpp and include Lilu headers, 0 for standalone kexts
#   KEXT_KIND        - lilu (default) or library (passed to verify_kext.py)
#   REQUIRED_EXPORTS - Space-separated Mach-O symbol names that must be exported (e.g. _HDAReadLocalResources)

USE_LILU ?= 1
KEXT_KIND ?= lilu
REQUIRED_EXPORTS ?=

REPO_ROOT ?= $(abspath $(CURDIR)/../..)
BUILD_ROOT ?= $(REPO_ROOT)/build
MACKERNELSDK ?= $(REPO_ROOT)/third_party/MacKernelSDK
LILU_KEXT ?= $(REPO_ROOT)/third_party/Lilu.kext
LILU_RES := $(LILU_KEXT)/Contents/Resources

VERSION := $(strip $(shell cat "$(CURDIR)/VERSION"))
ifeq ($(VERSION),)
$(error Missing or empty VERSION file in $(CURDIR))
endif
BUILD_VERSION ?= $(VERSION)
BUILD_TAG ?= local
ARCHIVE_TAG ?=
ARCHIVE_STEM := $(PRODUCT)-$(BUILD_VERSION)$(if $(ARCHIVE_TAG),-$(ARCHIVE_TAG),)

UNAME_S := $(shell uname -s)
ifeq ($(UNAME_S),Darwin)
SDKROOT ?= $(shell xcrun --show-sdk-path)
ifeq ($(origin CC),default)
CC := $(shell xcrun --find clang)
endif
ifeq ($(origin CXX),default)
CXX := $(shell xcrun --find clang++)
endif
STRIP ?= $(shell xcrun --find strip)
CLANG_RT_KEXT ?= $(shell "$(CXX)" -print-resource-dir)/lib/darwin/libclang_rt.cc_kext.a
HOST_CXX ?= $(CXX)
HOST_SYSROOT_FLAGS := -isysroot "$(SDKROOT)"
else
ifeq ($(origin CC),default)
CC := clang
endif
ifeq ($(origin CXX),default)
CXX := clang++
endif
STRIP ?= strip
HOST_CXX ?= $(CXX)
HOST_SYSROOT_FLAGS :=
endif

KEXT_BUILD_DIR := $(BUILD_ROOT)/$(PRODUCT)
VERSION_STAMP := $(KEXT_BUILD_DIR)/build_version.stamp
LILU_START_SRC := $(LILU_RES)/Library/plugin_start.cpp

LILU_COMMON_FLAGS := $(if $(filter 1,$(USE_LILU)),-isystem $(LILU_RES) -DLILU_KEXTPATCH_SUPPORT=1,)

COMMON_FLAGS := \
	-arch x86_64 \
	-mkernel \
	-mmacosx-version-min=11.0 \
	-nostdinc \
	-isystem $(MACKERNELSDK)/Headers \
	-isystem $(MACKERNELSDK)/Headers/libkern \
	$(LILU_COMMON_FLAGS) \
	-I$(CURDIR)/src \
	-DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT \
	-DPRODUCT_NAME=$(PRODUCT) \
	-DMODULE_VERSION=$(BUILD_VERSION) \
	-DLMK_BUILD_TAG='"$(BUILD_TAG)"' \
	-fno-builtin \
	-fno-common \
	-fstack-protector-strong \
	-Wall -Wextra -Werror=return-type

FRAME_FLAGS := -Wframe-larger-than=1536 -Werror=frame-larger-than
CFLAGS := $(COMMON_FLAGS) -std=c11
CXXFLAGS := $(COMMON_FLAGS) -std=c++17 -fapple-kext -fno-exceptions -fno-rtti -fno-threadsafe-statics

LDFLAGS := \
	-arch x86_64 \
	-mkernel \
	-mmacosx-version-min=11.0 \
	-nostdlib \
	-Xlinker -kext \
	-Wl,-no_fixup_chains \
	-L$(MACKERNELSDK)/Library/x86_64 \
	-L$(SDKROOT)/usr/lib

LDLIBS := -lkmodc++ -lkmod $(CLANG_RT_KEXT)

.PHONY: FORCE
$(VERSION_STAMP): FORCE
	@mkdir -p "$(dir $@)"
	@stamp='$(BUILD_VERSION)|$(BUILD_TAG)'; \
	if [ ! -f "$@" ] || [ "$$(cat "$@")" != "$$stamp" ]; then \
		printf '%s' "$$stamp" > "$@"; \
	fi

define KEXT_CONFIG_RULES
$(1)_OPT := $(2)
$(1)_OBJ_DIR := $(KEXT_BUILD_DIR)/obj/$(1)
$(1)_STAGE_DIR := $(KEXT_BUILD_DIR)/$(1)
$(1)_KEXT := $$($(1)_STAGE_DIR)/$(PRODUCT).kext
$(1)_BIN := $$($(1)_KEXT)/Contents/MacOS/$(PRODUCT)
$(1)_PLIST := $$($(1)_KEXT)/Contents/Info.plist
$(1)_ZIP := $(KEXT_BUILD_DIR)/$(ARCHIVE_STEM)-$(1).zip

$(1)_OBJS := \
	$$(patsubst src/%.cpp,$$($(1)_OBJ_DIR)/%.o,$(CXX_SRCS)) \
	$$(patsubst src/%.c,$$($(1)_OBJ_DIR)/%.o,$(C_SRCS)) \
	$(if $(filter 1,$(USE_LILU)),$$($(1)_OBJ_DIR)/plugin_start.o,)

$$($(1)_OBJ_DIR)/plugin_entry.o: $(VERSION_STAMP)
$$($(1)_OBJ_DIR)/kmod_info.o: $(VERSION_STAMP)

$$($(1)_OBJ_DIR)/%.o: src/%.cpp
	@mkdir -p "$$(dir $$@)"
	"$(CXX)" $(CXXFLAGS) $(FRAME_FLAGS) $$($(1)_OPT) -c "$$<" -o "$$@"

$$($(1)_OBJ_DIR)/%.o: src/%.c
	@mkdir -p "$$(dir $$@)"
	"$(CC)" $(CFLAGS) $(FRAME_FLAGS) $$($(1)_OPT) -c "$$<" -o "$$@"

$$($(1)_OBJ_DIR)/plugin_start.o: $(LILU_START_SRC)
	@mkdir -p "$$(dir $$@)"
	"$(CXX)" $(CXXFLAGS) $$($(1)_OPT) -c "$$<" -o "$$@"

$$($(1)_BIN): $$($(1)_OBJS)
	@mkdir -p "$$(dir $$@)"
	"$(CXX)" $(LDFLAGS) $$^ $(LDLIBS) -o "$$@"
	$(if $(filter Release,$(1)),"$(STRIP)" -x "$$@",)

$$($(1)_PLIST): Info.plist $(VERSION_STAMP)
	@mkdir -p "$$(dir $$@)"
	python3 -c 'import plistlib, sys; p = plistlib.loads(open(sys.argv[1], "rb").read()); p["CFBundleVersion"] = sys.argv[3]; p["CFBundleShortVersionString"] = sys.argv[3]; p["OSBundleCompatibleVersion"] = sys.argv[3]; p["LegacyMacKextsBuild"] = sys.argv[4]; open(sys.argv[2], "wb").write(plistlib.dumps(p))' "$$<" "$$@" "$(BUILD_VERSION)" "$(BUILD_TAG)"

$$($(1)_ZIP): $$($(1)_BIN) $$($(1)_PLIST) $(REPO_ROOT)/LICENSE
	@rm -f "$$@"
	@cp "$(REPO_ROOT)/LICENSE" "$$($(1)_STAGE_DIR)/LICENSE"
	cd "$$($(1)_STAGE_DIR)" && zip -rq "../$$(notdir $$@)" "$(PRODUCT).kext" LICENSE

.PHONY: $(1)
$(1): $$($(1)_ZIP)
endef

$(eval $(call KEXT_CONFIG_RULES,Release,-Os -DNDEBUG))
$(eval $(call KEXT_CONFIG_RULES,Debug,-O0 -g -DDEBUG=1))

.PHONY: all test analyze verify checksums clean

all: Release Debug checksums

checksums: Release Debug
	@cd "$(KEXT_BUILD_DIR)" && \
	if command -v shasum >/dev/null 2>&1; then \
		shasum -a 256 "$(ARCHIVE_STEM)-Release.zip" "$(ARCHIVE_STEM)-Debug.zip" > SHA256SUMS.txt; \
	else \
		sha256sum "$(ARCHIVE_STEM)-Release.zip" "$(ARCHIVE_STEM)-Debug.zip" > SHA256SUMS.txt; \
	fi

test:
	@mkdir -p "$(KEXT_BUILD_DIR)/test"
	"$(HOST_CXX)" $(HOST_SYSROOT_FLAGS) -std=c++17 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror \
		-I$(CURDIR)/src $(POLICY_SRCS) $(TEST_SRCS) -o "$(KEXT_BUILD_DIR)/test/test_$(PRODUCT)"
	"$(KEXT_BUILD_DIR)/test/test_$(PRODUCT)"

analyze:
ifeq ($(UNAME_S),Darwin)
	@set -e; \
	for f in $(CXX_SRCS); do \
		echo "Analyzing $$f"; \
		"$(CXX)" --analyze -Xanalyzer -analyzer-output=text -Xanalyzer -analyzer-werror $(CXXFLAGS) -Os -DNDEBUG "$$f"; \
	done; \
	for f in $(C_SRCS); do \
		echo "Analyzing $$f"; \
		"$(CC)" --analyze -Xanalyzer -analyzer-output=text -Xanalyzer -analyzer-werror $(CFLAGS) -Os -DNDEBUG "$$f"; \
	done
else
	@set -e; \
	for f in $(POLICY_SRCS); do \
		echo "Analyzing host-portable $$f"; \
		"$(HOST_CXX)" --analyze -Xanalyzer -analyzer-output=text -Xanalyzer -analyzer-werror -std=c++17 -Wall -Wextra -I$(CURDIR)/src "$$f"; \
	done
endif
	@set -e; \
	for f in $(TEST_SRCS); do \
		echo "Analyzing $$f"; \
		"$(HOST_CXX)" $(HOST_SYSROOT_FLAGS) --analyze -Xanalyzer -analyzer-output=text -Xanalyzer -analyzer-werror -std=c++17 -Wall -Wextra -I$(CURDIR)/src "$$f"; \
	done

verify:
	python3 "$(REPO_ROOT)/scripts/verify_kext.py" \
		--kext-dir "$(CURDIR)" \
		--build-dir "$(KEXT_BUILD_DIR)" \
		--product "$(PRODUCT)" \
		--bundle-id "$(BUNDLE_ID)" \
		--version "$(BUILD_VERSION)" \
		--kind "$(KEXT_KIND)" \
		$(foreach sym,$(REQUIRED_EXPORTS),--require-export "$(sym)") \
		--archive-tag "$(ARCHIVE_TAG)" \
		--build-tag "$(BUILD_TAG)"

clean:
	rm -rf "$(KEXT_BUILD_DIR)"
