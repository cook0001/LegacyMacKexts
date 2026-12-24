PRODUCT := AppleHDAResourceProvider
BUNDLE_ID := org.legacymackexts.AppleHDAResourceProvider
USE_LILU := 0
KEXT_KIND := library
REQUIRED_EXPORTS := _HDAReadLocalResources _HDACancelResourceOp

POLICY_SRCS := src/resource_policy.cpp
CXX_SRCS := \
	src/resource_policy.cpp \
	src/resource_provider.cpp
C_SRCS := src/kmod_info.c
TEST_SRCS := tests/test_resource_policy.cpp

include ../../mk/kext.mk
