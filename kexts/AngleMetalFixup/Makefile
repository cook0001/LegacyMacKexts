# Build system for AngleMetalFixup (kext + userspace compat dylib + Mach-O linker CLI)

KEXT_DIR := $(CURDIR)
REPO_ROOT ?= $(abspath $(CURDIR)/../..)
BUILD_ROOT ?= $(REPO_ROOT)/build
DEPS_DIR := $(REPO_ROOT)/third_party
MACKERNELSDK ?= $(DEPS_DIR)/MacKernelSDK
LILU_KEXT ?= $(DEPS_DIR)/Lilu.kext
LILU_RES := $(LILU_KEXT)/Contents/Resources

LILU_VERSION := 1.7.2
LILU_SHA256 := e95df95d82e8b151047abf359ecd9c853755c59293e19dfcc3907da8fbd8cf89
MACKERNELSDK_COMMIT := 3f750085caa17ec3a7880f11c11bf4f48cd6a164

PRODUCT := AngleMetalFixup
KEXT_BUILD_DIR := $(BUILD_ROOT)/$(PRODUCT)
KEXT_BUNDLE_ID := org.anglemetalfixup.AngleMetalFixup
COMPAT_NAME := libAngleMetalCompat.dylib
COMPAT_BUNDLE_ID := org.anglemetalfixup.libAngleMetalCompat
COMPAT_ABI_VERSION := 0.1.0
COMPAT_INSTALL_NAME ?= /System/Library/PrivateFrameworks/libAngleMetalCompat.dylib
LINK_TOOL := angle-metal-link
LINK_TOOL_ID := org.anglemetalfixup.angle-metal-link

VERSION := $(strip $(shell cat "$(KEXT_DIR)/VERSION"))
ifeq ($(VERSION),)
$(error Missing or empty VERSION file)
endif
BUILD_VERSION ?= $(VERSION)
BUILD_TAG ?= local
ARCHIVE_TAG ?=
ARCHIVE_STEM := $(PRODUCT)-$(BUILD_VERSION)$(if $(ARCHIVE_TAG),-$(ARCHIVE_TAG),)

UNAME_S := $(shell uname -s)
ifeq ($(UNAME_S),Darwin)
SDKROOT ?= $(shell xcrun --show-sdk-path)
CC := $(shell xcrun --find clang)
CXX := $(shell xcrun --find clang++)
STRIP := $(shell xcrun --find strip)
CODESIGN := /usr/bin/codesign
CLANG_RT_KEXT ?= $(shell "$(CXX)" -print-resource-dir)/lib/darwin/libclang_rt.cc_kext.a
HOST_PLATFORM_FLAGS := -arch x86_64 -isysroot "$(SDKROOT)" -mmacosx-version-min=12.0
else
ifeq ($(origin CC),default)
CC := clang
endif
ifeq ($(origin CXX),default)
CXX := clang++
endif
STRIP ?= strip
CODESIGN := /usr/bin/codesign
CLANG_RT_KEXT ?=
HOST_PLATFORM_FLAGS :=
endif

VERSION_STAMP := $(KEXT_BUILD_DIR)/build_version.stamp

# Kernel extension sources and flags
KEXT_CXX_SRCS := kext/src/plugin_entry.cpp kext/src/angle_hooks.cpp
KEXT_C_SRCS := kext/src/kmod_info.c common/angle_policy.c
LILU_START_SRC := $(LILU_RES)/Library/plugin_start.cpp

KEXT_COMMON_FLAGS := \
	-arch x86_64 \
	-mkernel \
	-mmacosx-version-min=11.0 \
	-nostdinc \
	-isystem "$(MACKERNELSDK)/Headers" \
	-isystem "$(MACKERNELSDK)/Headers/libkern" \
	-isystem "$(LILU_RES)" \
	-I"$(KEXT_DIR)/common" \
	-I"$(KEXT_DIR)/kext/src" \
	-DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT \
	-DPRODUCT_NAME=$(PRODUCT) \
	-DMODULE_VERSION=$(BUILD_VERSION) \
	-DAMF_BUILD_TAG='"$(BUILD_TAG)"' \
	-DLILU_KEXTPATCH_SUPPORT=1 \
	-fno-builtin \
	-fno-common \
	-fstack-protector-strong \
	-Wall -Wextra -Werror=return-type

KEXT_FRAME_FLAGS := -Wframe-larger-than=1536 -Werror=frame-larger-than
KEXT_CFLAGS := $(KEXT_COMMON_FLAGS) -std=c11
KEXT_CXXFLAGS := $(KEXT_COMMON_FLAGS) -std=c++17 -fapple-kext -fno-exceptions -fno-rtti -fno-threadsafe-statics
KEXT_LDFLAGS := \
	-arch x86_64 \
	-mkernel \
	-mmacosx-version-min=11.0 \
	-nostdlib \
	-Xlinker -kext \
	-Wl,-no_fixup_chains \
	-L"$(MACKERNELSDK)/Library/x86_64" \
	-L"$(SDKROOT)/usr/lib"
KEXT_LDLIBS := -lkmodc++ -lkmod "$(CLANG_RT_KEXT)"

# Userspace compat dylib flags
USER_COMMON_FLAGS := \
	-arch x86_64 \
	-isysroot "$(SDKROOT)" \
	-mmacosx-version-min=12.0 \
	-I"$(KEXT_DIR)/common" \
	-I"$(KEXT_DIR)/compat/include" \
	-DMODULE_VERSION=$(BUILD_VERSION) \
	-fstack-protector-strong \
	-Wall -Wextra -Werror

COMPAT_OBJCFLAGS := $(USER_COMMON_FLAGS) -fno-objc-arc -fno-omit-frame-pointer -fvisibility=hidden
COMPAT_CFLAGS := $(USER_COMMON_FLAGS) -std=c11 -fno-omit-frame-pointer -fvisibility=hidden
COMPAT_LDFLAGS := \
	-arch x86_64 \
	-isysroot "$(SDKROOT)" \
	-mmacosx-version-min=12.0 \
	-dynamiclib \
	-install_name "$(COMPAT_INSTALL_NAME)" \
	-current_version "$(BUILD_VERSION)" \
	-compatibility_version "$(COMPAT_ABI_VERSION)" \
	-Wl,-dead_strip \
	-lobjc

# Mach-O linker CLI flags
TOOL_CFLAGS := $(USER_COMMON_FLAGS) -std=c11 -I"$(REPO_ROOT)/tools"
TOOL_LDFLAGS := \
	-arch x86_64 \
	-isysroot "$(SDKROOT)" \
	-mmacosx-version-min=12.0 \
	-Wl,-dead_strip

# Test flags (ASan + UBSan; overridable e.g. for CodeQL extraction)
TEST_DIR := $(KEXT_BUILD_DIR)/test
SANITIZE_FLAGS ?= \
	-O1 -g -fno-omit-frame-pointer \
	-fsanitize=address,undefined \
	-Wall -Wextra -Werror
TEST_FLAGS := $(HOST_PLATFORM_FLAGS) $(SANITIZE_FLAGS)

.PHONY: FORCE all Release Debug kext compat tools test analyze verify checksums deps clean

all: Release Debug checksums

$(VERSION_STAMP): FORCE
	@mkdir -p "$(dir $@)"
	@stamp='$(BUILD_VERSION)|$(BUILD_TAG)|$(COMPAT_INSTALL_NAME)'; \
	if [ ! -f "$@" ] || [ "$$(cat "$@")" != "$$stamp" ]; then \
		printf '%s' "$$stamp" > "$@"; \
	fi

deps:
	@mkdir -p "$(DEPS_DIR)"
	@if [ ! -d "$(MACKERNELSDK)" ]; then \
		mkdir -p "$(MACKERNELSDK)"; \
		git -C "$(MACKERNELSDK)" init -q; \
		git -C "$(MACKERNELSDK)" remote add origin https://github.com/acidanthera/MacKernelSDK.git; \
		git -C "$(MACKERNELSDK)" fetch --depth 1 origin "$(MACKERNELSDK_COMMIT)"; \
		git -C "$(MACKERNELSDK)" checkout -q FETCH_HEAD; \
	fi
	@if [ ! -d "$(LILU_KEXT)" ]; then \
		tmpdir=$$(mktemp -d); \
		trap 'rm -rf "$$tmpdir"' EXIT; \
		curl -fsSL -o "$$tmpdir/Lilu.zip" "https://github.com/acidanthera/Lilu/releases/download/$(LILU_VERSION)/Lilu-$(LILU_VERSION)-DEBUG.zip"; \
		if command -v shasum >/dev/null 2>&1; then \
			printf '%s  %s\n' "$(LILU_SHA256)" "$$tmpdir/Lilu.zip" | shasum -a 256 -c -; \
		else \
			printf '%s  %s\n' "$(LILU_SHA256)" "$$tmpdir/Lilu.zip" | sha256sum -c -; \
		fi; \
		unzip -q "$$tmpdir/Lilu.zip" 'Lilu.kext/*' -d "$$tmpdir"; \
		mv "$$tmpdir/Lilu.kext" "$(LILU_KEXT)"; \
	fi

define CONFIG_RULES
$(1)_OPT := $(2)
$(1)_DIR := $(KEXT_BUILD_DIR)/$(1)
$(1)_OBJ := $(KEXT_BUILD_DIR)/obj/$(1)

$(1)_KEXT := $$($(1)_DIR)/$(PRODUCT).kext
$(1)_KEXT_BIN := $$($(1)_KEXT)/Contents/MacOS/$(PRODUCT)
$(1)_KEXT_PLIST := $$($(1)_KEXT)/Contents/Info.plist
$(1)_COMPAT := $$($(1)_DIR)/$(COMPAT_NAME)
$(1)_TOOL := $$($(1)_DIR)/$(LINK_TOOL)
$(1)_ZIP := $(KEXT_BUILD_DIR)/$(ARCHIVE_STEM)-$(1).zip

$(1)_KEXT_OBJS := \
	$$($(1)_OBJ)/kext_plugin_entry.o \
	$$($(1)_OBJ)/kext_angle_hooks.o \
	$$($(1)_OBJ)/kext_kmod_info.o \
	$$($(1)_OBJ)/kext_angle_policy.o \
	$$($(1)_OBJ)/kext_plugin_start.o

$$($(1)_OBJ)/kext_plugin_entry.o: kext/src/plugin_entry.cpp kext/src/angle_hooks.hpp common/angle_policy.h $(VERSION_STAMP)
	@mkdir -p "$$(dir $$@)"
	"$(CXX)" $(KEXT_CXXFLAGS) $(KEXT_FRAME_FLAGS) $$($(1)_OPT) -c "$$<" -o "$$@"

$$($(1)_OBJ)/kext_angle_hooks.o: kext/src/angle_hooks.cpp kext/src/angle_hooks.hpp common/angle_policy.h
	@mkdir -p "$$(dir $$@)"
	"$(CXX)" $(KEXT_CXXFLAGS) $(KEXT_FRAME_FLAGS) $$($(1)_OPT) -c "$$<" -o "$$@"

$$($(1)_OBJ)/kext_kmod_info.o: kext/src/kmod_info.c $(VERSION_STAMP)
	@mkdir -p "$$(dir $$@)"
	"$(CC)" $(KEXT_CFLAGS) $(KEXT_FRAME_FLAGS) $$($(1)_OPT) -c "$$<" -o "$$@"

$$($(1)_OBJ)/kext_angle_policy.o: common/angle_policy.c common/angle_policy.h
	@mkdir -p "$$(dir $$@)"
	"$(CC)" $(KEXT_CFLAGS) $(KEXT_FRAME_FLAGS) $$($(1)_OPT) -c "$$<" -o "$$@"

$$($(1)_OBJ)/kext_plugin_start.o: $(LILU_START_SRC)
	@mkdir -p "$$(dir $$@)"
	"$(CXX)" $(KEXT_CXXFLAGS) $$($(1)_OPT) -c "$$<" -o "$$@"

$$($(1)_KEXT_BIN): $$($(1)_KEXT_OBJS)
	@mkdir -p "$$(dir $$@)"
	"$(CXX)" $(KEXT_LDFLAGS) $$^ $(KEXT_LDLIBS) -o "$$@"
	$(if $(filter Release,$(1)),"$(STRIP)" -x "$$@",)

$$($(1)_KEXT_PLIST): Info.plist $(VERSION_STAMP)
	@mkdir -p "$$(dir $$@)"
	python3 -c 'import plistlib, sys; p = plistlib.loads(open(sys.argv[1], "rb").read()); p["CFBundleVersion"] = sys.argv[3]; p["CFBundleShortVersionString"] = sys.argv[3]; p["OSBundleCompatibleVersion"] = sys.argv[3]; p["AngleMetalFixupBuild"] = sys.argv[4]; open(sys.argv[2], "wb").write(plistlib.dumps(p))' "$$<" "$$@" "$(BUILD_VERSION)" "$(BUILD_TAG)"

$$($(1)_OBJ)/compat_runtime.o: compat/src/angle_metal_compat.m compat/include/angle_metal_compat.h common/angle_policy.h common/angle_shader.h $(VERSION_STAMP)
	@mkdir -p "$$(dir $$@)"
	"$(CC)" $(COMPAT_OBJCFLAGS) $$($(1)_OPT) -c "$$<" -o "$$@"

$$($(1)_OBJ)/compat_policy.o: common/angle_policy.c common/angle_policy.h
	@mkdir -p "$$(dir $$@)"
	"$(CC)" $(COMPAT_CFLAGS) $$($(1)_OPT) -c "$$<" -o "$$@"

$$($(1)_OBJ)/compat_shader.o: common/angle_shader.c common/angle_shader.h
	@mkdir -p "$$(dir $$@)"
	"$(CC)" $(COMPAT_CFLAGS) $$($(1)_OPT) -c "$$<" -o "$$@"

$$($(1)_COMPAT): $$($(1)_OBJ)/compat_runtime.o $$($(1)_OBJ)/compat_policy.o $$($(1)_OBJ)/compat_shader.o
	@mkdir -p "$$(dir $$@)"
	"$(CC)" $(COMPAT_LDFLAGS) $$^ -o "$$@"
	$(if $(filter Release,$(1)),"$(STRIP)" -x "$$@",)
	"$(CODESIGN)" -f -s - -i "$(COMPAT_BUNDLE_ID)" "$$@"

$$($(1)_OBJ)/tool_main.o: tools/main.c tools/angle_metal_link.h compat/include/angle_metal_compat.h
	@mkdir -p "$$(dir $$@)"
	"$(CC)" $(TOOL_CFLAGS) $$($(1)_OPT) -c "$$<" -o "$$@"

$$($(1)_OBJ)/tool_link.o: tools/angle_metal_link.c tools/angle_metal_link.h common/angle_policy.h
	@mkdir -p "$$(dir $$@)"
	"$(CC)" $(TOOL_CFLAGS) $$($(1)_OPT) -c "$$<" -o "$$@"

$$($(1)_OBJ)/tool_policy.o: common/angle_policy.c common/angle_policy.h
	@mkdir -p "$$(dir $$@)"
	"$(CC)" $(TOOL_CFLAGS) $$($(1)_OPT) -c "$$<" -o "$$@"

$$($(1)_TOOL): $$($(1)_OBJ)/tool_main.o $$($(1)_OBJ)/tool_link.o $$($(1)_OBJ)/tool_policy.o
	@mkdir -p "$$(dir $$@)"
	"$(CC)" $(TOOL_LDFLAGS) $$^ -o "$$@"
	$(if $(filter Release,$(1)),"$(STRIP)" -x "$$@",)
	"$(CODESIGN)" -f -s - -i "$(LINK_TOOL_ID)" "$$@"

$$($(1)_ZIP): $$($(1)_KEXT_BIN) $$($(1)_KEXT_PLIST) $$($(1)_COMPAT) $$($(1)_TOOL) $(REPO_ROOT)/LICENSE
	@rm -f "$$@"
	@cp "$(REPO_ROOT)/LICENSE" "$$($(1)_DIR)/LICENSE"
	cd "$$($(1)_DIR)" && zip -rq "../$$(notdir $$@)" "$(PRODUCT).kext" "$(COMPAT_NAME)" "$(LINK_TOOL)" LICENSE

.PHONY: $(1)
$(1): $$($(1)_ZIP)
endef

$(eval $(call CONFIG_RULES,Release,-Os -DNDEBUG))
$(eval $(call CONFIG_RULES,Debug,-O0 -g -DDEBUG=1))

kext: $(Release_KEXT_BIN) $(Release_KEXT_PLIST) $(Debug_KEXT_BIN) $(Debug_KEXT_PLIST)
compat: $(Release_COMPAT) $(Debug_COMPAT)
tools: $(Release_TOOL) $(Debug_TOOL)

checksums: Release Debug
	@cd "$(KEXT_BUILD_DIR)" && \
	if command -v shasum >/dev/null 2>&1; then \
		shasum -a 256 "$(ARCHIVE_STEM)-Release.zip" "$(ARCHIVE_STEM)-Debug.zip" > SHA256SUMS.txt; \
	else \
		sha256sum "$(ARCHIVE_STEM)-Release.zip" "$(ARCHIVE_STEM)-Debug.zip" > SHA256SUMS.txt; \
	fi

test:
	@mkdir -p "$(TEST_DIR)/callers"
	"$(CC)" $(TEST_FLAGS) -std=c11 -I"$(KEXT_DIR)/common" \
		common/angle_policy.c tests/test_policy.c \
		-o "$(TEST_DIR)/test_policy"
	"$(TEST_DIR)/test_policy"
	"$(CC)" $(TEST_FLAGS) -std=c11 -I"$(KEXT_DIR)/common" \
		common/angle_shader.c tests/test_shader.c -lm \
		-o "$(TEST_DIR)/test_shader"
	"$(TEST_DIR)/test_shader"
ifeq ($(UNAME_S),Darwin)
	"$(CC)" $(TEST_FLAGS) -std=c11 -I"$(KEXT_DIR)/common" -I"$(KEXT_DIR)/tools" -I"$(KEXT_DIR)/compat/include" \
		common/angle_policy.c tools/angle_metal_link.c tests/test_macho_link.c \
		-o "$(TEST_DIR)/test_macho_link"
	"$(TEST_DIR)/test_macho_link"

	# Build real caller-image dylibs to exercise dladdr(__builtin_return_address(0))
	for name in "Google Chrome Framework" "libANGLE-shared.dylib" "WebCore" "XUL" "WebGPU"; do \
		"$(CC)" $(TEST_FLAGS) -fno-objc-arc -dynamiclib \
			-install_name "@rpath/$$name" \
			tests/caller_probe.m -lobjc \
			-o "$(TEST_DIR)/callers/$$name"; \
	done

	# Build a test-path copy of libAngleMetalCompat.dylib with ASan/UBSan enabled
	"$(CC)" $(TEST_FLAGS) -fno-objc-arc -fvisibility=hidden -dynamiclib \
		-I"$(KEXT_DIR)/common" -I"$(KEXT_DIR)/compat/include" \
		-DMODULE_VERSION=$(BUILD_VERSION) \
		-install_name "$(TEST_DIR)/$(COMPAT_NAME)" \
		common/angle_policy.c common/angle_shader.c compat/src/angle_metal_compat.m -lobjc \
		-o "$(TEST_DIR)/$(COMPAT_NAME)"

	"$(CC)" $(TEST_FLAGS) -fno-objc-arc \
		-I"$(KEXT_DIR)/common" -I"$(KEXT_DIR)/compat/include" \
		common/angle_policy.c tests/test_compat_runtime.m \
		"$(TEST_DIR)/$(COMPAT_NAME)" -framework Foundation -lobjc \
		-o "$(TEST_DIR)/test_compat_runtime"
	"$(TEST_DIR)/test_compat_runtime" "$(TEST_DIR)/callers"
endif
	python3 "$(KEXT_DIR)/scripts/verify_artifacts.py" --self-test

analyze:
ifeq ($(UNAME_S),Darwin)
	@set -e; \
	for f in $(KEXT_CXX_SRCS); do \
		echo "Analyzing $$f"; \
		"$(CXX)" --analyze -Xanalyzer -analyzer-output=text -Xanalyzer -analyzer-werror $(KEXT_CXXFLAGS) -Os -DNDEBUG "$$f"; \
	done; \
	for f in $(KEXT_C_SRCS); do \
		echo "Analyzing $$f"; \
		"$(CC)" --analyze -Xanalyzer -analyzer-output=text -Xanalyzer -analyzer-werror $(KEXT_CFLAGS) -Os -DNDEBUG "$$f"; \
	done; \
	echo "Analyzing compat/src/angle_metal_compat.m"; \
	"$(CC)" --analyze -Xanalyzer -analyzer-output=text -Xanalyzer -analyzer-werror $(COMPAT_OBJCFLAGS) -Os -DNDEBUG compat/src/angle_metal_compat.m; \
	echo "Analyzing common/angle_shader.c"; \
	"$(CC)" --analyze -Xanalyzer -analyzer-output=text -Xanalyzer -analyzer-werror $(COMPAT_CFLAGS) -Os -DNDEBUG common/angle_shader.c; \
	for f in tools/angle_metal_link.c tools/main.c; do \
		echo "Analyzing $$f"; \
		"$(CC)" --analyze -Xanalyzer -analyzer-output=text -Xanalyzer -analyzer-werror $(TOOL_CFLAGS) -Os -DNDEBUG "$$f"; \
	done
else
	@set -e; \
	for f in common/angle_policy.c common/angle_shader.c tests/test_policy.c tests/test_shader.c; do \
		echo "Analyzing host-portable $$f"; \
		"$(CC)" --analyze -Xanalyzer -analyzer-output=text -Xanalyzer -analyzer-werror -std=c11 -Wall -Wextra -I"$(KEXT_DIR)/common" "$$f"; \
	done
endif

verify:
	python3 "$(KEXT_DIR)/scripts/verify_artifacts.py" \
		--repo-root "$(KEXT_DIR)" \
		--build-dir "$(KEXT_BUILD_DIR)" \
		--version "$(BUILD_VERSION)" \
		--archive-tag "$(ARCHIVE_TAG)" \
		--build-tag "$(BUILD_TAG)" \
		--compat-install-name "$(COMPAT_INSTALL_NAME)"

clean:
	rm -rf "$(KEXT_BUILD_DIR)"
