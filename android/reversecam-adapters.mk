#
# SPDX-License-Identifier: Apache-2.0
#
# Reverse-camera device adapter contract for product makefiles (android/README.md "Device adapter variants").
#
# The shipped modules `vendor.librehu.reversecam-service` and `reverseview` are the fail-closed builds. A real
# adapter ships only as the fixed variant module below, which `overrides` its fail-closed default (the same
# pattern as fytmcud_fmwl1). No variant exists yet: REVERSECAM_ADAPTER_MODULES_DEFINED is empty, so turning on
# any gate stops the build here instead of shipping a fail-closed binary under a gate that claims otherwise.
#
# Input (set before including; empty means false, anything other than true/false is an error):
#   REVERSECAM_GATE_CAPTURE   RV-IOC1 + C-2-heap + C-2: DcamCapture, capture heap, DCAM -> gralloc copy
#   REVERSECAM_GATE_DISPLAY   RV-SF1 + RV-PM1: libgui layer + libpowermanager request in reverseview
#   REVERSECAM_GATE_EARLY_KMS G-CAM-2 S3 + RV-KMS1: early-KMS fallback (reverse-service §5.3)
# Output:
#   REVERSECAM_ADAPTER_PACKAGES  fixed module names to add to PRODUCT_PACKAGES (empty while every gate is off)
#
# Products never name adapter modules themselves.

ifndef REVERSECAM_ADAPTERS_MK_INCLUDED
REVERSECAM_ADAPTERS_MK_INCLUDED := true

# Fixed variant names. Do not rename: the product, VINTF and policy reviews refer to them.
REVERSECAM_CAPTURE_ADAPTER_MODULE := vendor.librehu.reversecam-service_dcam
REVERSECAM_DISPLAY_ADAPTER_MODULE := reverseview_sf

# Variant modules that android/Android.bp defines. Add a name only in the change that defines the module and
# removes its gate's #error (hal/CaptureWorker.cpp, view/android/main.cpp); tests/android/test_static.py checks
# that this list and Android.bp agree.
REVERSECAM_ADAPTER_MODULES_DEFINED :=

REVERSECAM_ADAPTER_PACKAGES :=

ifneq ($(filter-out true false,$(REVERSECAM_GATE_CAPTURE))$(word 2,$(REVERSECAM_GATE_CAPTURE)),)
$(error reversecam: REVERSECAM_GATE_CAPTURE must be true or false, not '$(REVERSECAM_GATE_CAPTURE)')
endif
ifneq ($(filter-out true false,$(REVERSECAM_GATE_DISPLAY))$(word 2,$(REVERSECAM_GATE_DISPLAY)),)
$(error reversecam: REVERSECAM_GATE_DISPLAY must be true or false, not '$(REVERSECAM_GATE_DISPLAY)')
endif
ifneq ($(filter-out true false,$(REVERSECAM_GATE_EARLY_KMS))$(word 2,$(REVERSECAM_GATE_EARLY_KMS)),)
$(error reversecam: REVERSECAM_GATE_EARLY_KMS must be true or false, not '$(REVERSECAM_GATE_EARLY_KMS)')
endif

ifeq ($(REVERSECAM_GATE_CAPTURE),true)
ifeq ($(filter $(REVERSECAM_CAPTURE_ADAPTER_MODULE),$(REVERSECAM_ADAPTER_MODULES_DEFINED)),)
$(error reversecam: REVERSECAM_GATE_CAPTURE := true, but $(REVERSECAM_CAPTURE_ADAPTER_MODULE) does not exist yet (needs RV-IOC1, C-2-heap, C-2))
endif
REVERSECAM_ADAPTER_PACKAGES += $(REVERSECAM_CAPTURE_ADAPTER_MODULE)
endif

ifeq ($(REVERSECAM_GATE_DISPLAY),true)
ifeq ($(filter $(REVERSECAM_DISPLAY_ADAPTER_MODULE),$(REVERSECAM_ADAPTER_MODULES_DEFINED)),)
$(error reversecam: REVERSECAM_GATE_DISPLAY := true, but $(REVERSECAM_DISPLAY_ADAPTER_MODULE) does not exist yet (needs RV-SF1, RV-PM1))
endif
REVERSECAM_ADAPTER_PACKAGES += $(REVERSECAM_DISPLAY_ADAPTER_MODULE)
endif

# The early-KMS fallback has no module contract: reverse-service §5.3 has not fixed how the HAL's DRM-master
# code, the vendor.reversecam-kmsdeadline oneshot and the board composer override are split into modules.
ifeq ($(REVERSECAM_GATE_EARLY_KMS),true)
$(error reversecam: REVERSECAM_GATE_EARLY_KMS := true, but the early-KMS fallback has no module contract yet (G-CAM-2 S3, RV-KMS1, reverse-service §5.3))
endif

REVERSECAM_ADAPTER_PACKAGES := $(strip $(REVERSECAM_ADAPTER_PACKAGES))

endif # REVERSECAM_ADAPTERS_MK_INCLUDED
