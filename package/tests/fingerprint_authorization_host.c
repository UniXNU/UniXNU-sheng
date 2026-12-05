/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdio.h>
#include "../../scripts/fp/FingerprintAuthorization.c"
static AuthorizationResult result=kAuthorizationResultAllow;
static OSStatus set_result(AuthorizationEngineRef engine,AuthorizationResult value){(void)engine;result=value;return errAuthorizationSuccess;}
static OSStatus did_deactivate(AuthorizationEngineRef engine){(void)engine;return errAuthorizationSuccess;}
void *sheng_fp_ui_create(const AuthorizationCallbacks *cb,AuthorizationEngineRef engine){(void)cb;(void)engine;return NULL;}
OSStatus sheng_fp_ui_invoke(void *ctx){(void)ctx;return errAuthorizationInternal;}
OSStatus sheng_fp_ui_deactivate(void *ctx){(void)ctx;return errAuthorizationInternal;}
void sheng_fp_ui_destroy(void *ctx){(void)ctx;}
void sheng_fp_ui_configure(void *ctx,int console,void (*done)(void *,int),void *raw){(void)ctx;(void)console;(void)done;(void)raw;}
int main(void){
 assert(sheng_fp_unlock_allowed(0,501,501,1,0));
 assert(!sheng_fp_unlock_allowed(501,501,501,1,0));
 assert(!sheng_fp_unlock_allowed(0,501,502,1,0));
 assert(!sheng_fp_unlock_allowed(0,501,501,0,0));
 assert(!sheng_fp_unlock_allowed(0,501,501,1,1));
 assert(!sheng_fp_unlock_allowed(0,0,0,1,0));
 assert(!sheng_fp_unlock_allowed(0,65534,65534,1,0));
 assert(geteuid()!=0); // Never run this host check as root.
 AuthorizationCallbacks cb={0};cb.SetResult=set_result;cb.DidDeactivate=did_deactivate;
 AuthorizationPluginRef plugin=NULL;const AuthorizationPluginInterface *api=NULL;
 int token=0;AuthorizationEngineRef engine=(AuthorizationEngineRef)&token;
 assert(!AuthorizationPluginCreate(&cb,&plugin,&api));
 AuthorizationMechanismRef mechanism=NULL;
 assert(api->MechanismCreate(plugin,engine,"other",&mechanism)==errAuthorizationInternal);
 assert(!api->MechanismCreate(plugin,engine,"unlock",&mechanism));
 assert(!api->MechanismInvoke(mechanism));assert(result==kAuthorizationResultDeny);
 assert(!api->MechanismDeactivate(mechanism));assert(!api->MechanismDestroy(mechanism));
 assert(!api->MechanismCreate(plugin,engine,"ui",&mechanism));
 assert(!api->MechanismInvoke(mechanism));assert(result==kAuthorizationResultDeny);
 assert(!api->MechanismDeactivate(mechanism));assert(!api->MechanismDestroy(mechanism));
 assert(!api->PluginDestroy(plugin));
 puts("PASS actual authorization-plugin interface: unsupported mechanisms rejected and non-root denied without TA access");return 0;
}
