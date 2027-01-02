PRODUCT := BluetoothDaemonFixup
BUNDLE_ID := org.legacymackexts.BluetoothDaemonFixup

POLICY_SRCS := src/bt_policy.cpp
CXX_SRCS := \
	src/bt_policy.cpp \
	src/bt_hooks.cpp \
	src/plugin_entry.cpp
C_SRCS := src/kmod_info.c
TEST_SRCS := tests/test_policy.cpp

include ../../mk/kext.mk
