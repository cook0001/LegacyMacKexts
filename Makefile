# Root build orchestrator for LegacyMacKexts

REPO_ROOT := $(CURDIR)
KEXTS ?= $(sort $(notdir $(patsubst %/,%,$(dir $(wildcard kexts/*/Makefile)))))

LILU_VERSION := 1.7.2
LILU_SHA256 := e95df95d82e8b151047abf359ecd9c853755c59293e19dfcc3907da8fbd8cf89
MACKERNELSDK_COMMIT := 3f750085caa17ec3a7880f11c11bf4f48cd6a164

DEPS_DIR := $(REPO_ROOT)/third_party
MACKERNELSDK ?= $(DEPS_DIR)/MacKernelSDK
LILU_KEXT ?= $(DEPS_DIR)/Lilu.kext
BUILD_ROOT := $(REPO_ROOT)/build

export REPO_ROOT MACKERNELSDK LILU_KEXT BUILD_ROOT

.PHONY: all Release Debug test analyze verify deps clean list

list:
	@printf '%s\n' $(KEXTS)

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

all Release Debug test analyze verify:
	@set -e; \
	for k in $(KEXTS); do \
		echo "==> [$$k] $@"; \
		$(MAKE) -C "kexts/$$k" $@; \
	done

clean:
	rm -rf "$(BUILD_ROOT)"
