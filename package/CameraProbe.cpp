/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * CameraProbe.cpp - Board entry point for SM8550 dual cameras (drivers/QcomCamera).
 *
 * Enabled by default (no boot-arg required); pass cam=0 to disable.
 * Registers QcomCameraService / QcomCameraUserClient late (after __mod_init_func removal)
 * and publishes the service even if a sensor probe fails so qcom-camera-cli info can
 * report exact hardware diagnostics.
 */
#include <pexpert/pexpert.h>
#include "QcomCameraDarwin.h"
#include "QcomCameraService.h"

extern "C" void qcom_camera_service_static_init(void) __asm__("__GLOBAL__sub_I_QcomCameraService.cpp");

extern "C" void sheng_camera_probe(void)
{
    unsigned enabled = 1;
    PE_parse_boot_argn("cam", &enabled, sizeof(enabled));
    if (!enabled) return;

    (void)qcom_camera_probe();
    qcom_camera_service_static_init();
    qcom_camera_service_start();
}
