/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * CameraProbe.cpp - Board entry point for SM8550 dual cameras (drivers/QcomCamera).
 *
 * Gated behind boot-arg cam=1 so default boots leave the camera subsystem untouched.
 */
#include <pexpert/pexpert.h>
#include "QcomCameraDarwin.h"

extern "C" void sheng_camera_probe(void)
{
    unsigned enabled = 0;
    PE_parse_boot_argn("cam", &enabled, sizeof(enabled));
    if (!enabled) return;
    (void)qcom_camera_probe();
}
