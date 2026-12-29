# AZenith GameSpace: prebuilt daemon binary and manager APK.
#
# The daemon is built from RomIntegratedAZenith (Rust, aarch64-linux-android)
# and dropped in as a prebuilt; the manager APK is the Compose app built from
# AZenithGameSpace/manager. Both install into vendor/system_ext.

LOCAL_PATH := $(call my-dir)

include $(CLEAR_VARS)
LOCAL_MODULE := vendor.azenith-service
LOCAL_MODULE_CLASS := EXECUTABLES
LOCAL_MODULE_OWNER := azenith
LOCAL_SRC_FILES := prebuilt/vendor.azenith-service
LOCAL_MODULE_PATH := $(TARGET_OUT_VENDOR_EXECUTABLES)/hw
LOCAL_MODULE_TAGS := optional
LOCAL_MODULE_SUFFIX := $(HOST_EXECUTABLE_SUFFIX)
include $(BUILD_PREBUILT)

include $(CLEAR_VARS)
LOCAL_MODULE := AZenithGameSpace
LOCAL_MODULE_CLASS := APPS
LOCAL_MODULE_OWNER := azenith
LOCAL_SRC_FILES := prebuilt/AZenithGameSpace.apk
LOCAL_CERTIFICATE := platform
LOCAL_PRIVILEGED_MODULE := true
LOCAL_MODULE_SUFFIX := $(COMMON_ANDROID_PACKAGE_SUFFIX)
LOCAL_SYSTEM_EXT_MODULE := true
LOCAL_MODULE_PATH := $(TARGET_OUT_SYSTEM_EXT)/priv-app
include $(BUILD_PREBUILT)
