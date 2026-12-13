LOCAL_PATH:= $(call my-dir)
include $(CLEAR_VARS)
LOCAL_MODULE := libtermux-bootstrap
LOCAL_SRC_FILES := termux-bootstrap-zip.S termux-bootstrap.c
include $(BUILD_SHARED_LIBRARY)

# modo Wayland: apresenta os quadros do compositor (AHardwareBuffer) na SurfaceView
include $(CLEAR_VARS)
LOCAL_MODULE := libtxwl
LOCAL_SRC_FILES := txwl/txwl.c
LOCAL_LDLIBS := -llog -landroid -ldl
include $(BUILD_SHARED_LIBRARY)
