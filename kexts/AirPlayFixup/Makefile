PRODUCT := AirPlayFixup
BUNDLE_ID := org.legacymackexts.AirPlayFixup

POLICY_SRCS := src/airplay_policy.cpp
CXX_SRCS := \
	src/airplay_policy.cpp \
	src/airplay_hooks.cpp \
	src/plugin_entry.cpp
C_SRCS := src/kmod_info.c
TEST_SRCS := tests/test_policy.cpp

include ../../mk/kext.mk
