/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SHENG_FP_AUTH_VIEW_H
#define SHENG_FP_AUTH_VIEW_H

#include <Security/AuthorizationPlugin.h>

void *sheng_fp_ui_create(const AuthorizationCallbacks *cb, AuthorizationEngineRef engine, int is_admin);
OSStatus sheng_fp_ui_invoke(void *handle);
OSStatus sheng_fp_ui_deactivate(void *handle);
void sheng_fp_ui_destroy(void *handle);

#endif /* SHENG_FP_AUTH_VIEW_H */
