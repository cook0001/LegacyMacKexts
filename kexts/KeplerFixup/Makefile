PRODUCT := KeplerFixup
BUNDLE_ID := org.legacymackexts.KeplerFixup

POLICY_SRCS := src/kepler_policy.cpp
CXX_SRCS := \
	src/kepler_policy.cpp \
	src/kepler_hooks.cpp \
	src/plugin_entry.cpp
C_SRCS := src/kmod_info.c
TEST_SRCS := tests/test_policy.cpp

include ../../mk/kext.mk
