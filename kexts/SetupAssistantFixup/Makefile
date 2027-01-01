PRODUCT := SetupAssistantFixup
BUNDLE_ID := org.legacymackexts.SetupAssistantFixup

POLICY_SRCS := src/setup_policy.cpp
CXX_SRCS := \
	src/setup_policy.cpp \
	src/setup_hooks.cpp \
	src/plugin_entry.cpp
C_SRCS := src/kmod_info.c
TEST_SRCS := tests/test_policy.cpp

include ../../mk/kext.mk
