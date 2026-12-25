PRODUCT := CoreTrustAnchor
BUNDLE_ID := org.legacymackexts.CoreTrustAnchor

POLICY_SRCS := src/trust_store.cpp
CXX_SRCS := \
	src/trust_store.cpp \
	src/coretrust_hooks.cpp \
	src/anchor_provider.cpp \
	src/plugin_entry.cpp
C_SRCS := src/kmod_info.c
TEST_SRCS := tests/test_trust_store.cpp

include ../../mk/kext.mk
