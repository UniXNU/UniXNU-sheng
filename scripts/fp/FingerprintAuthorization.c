/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Privileged, headless screensaver mechanism. No password or GUI privileges. */
#include <Security/AuthorizationPlugin.h>
#include <Security/AuthorizationTags.h>
#include <IOKit/IOKitLib.h>
#include <CoreFoundation/CoreFoundation.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <spawn.h>
#include <signal.h>
#include <time.h>
#include <pwd.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>
#include "FingerprintPolicy.h"
#include "FingerprintUnlockPolicy.h"
typedef struct { const AuthorizationCallbacks *cb; } Plugin;
typedef struct { Plugin *plugin; AuthorizationEngineRef engine; } Mechanism;
static int locked(void) {
 io_registry_entry_t root=IORegistryEntryFromPath(kIOMainPortDefault,"IOService:/");
 if(!root)return 0;
 CFTypeRef value=IORegistryEntryCreateCFProperty(root,CFSTR("IOConsoleLocked"),kCFAllocatorDefault,0);
 IOObjectRelease(root);int result=value && CFGetTypeID(value)==CFBooleanGetTypeID() && CFBooleanGetValue(value);
 if(value)CFRelease(value);return result;
}
static int verify(Mechanism *m) {
 uid_t owner;struct stat console,db;
 if(geteuid()!=0 || fp_owner_uid(&owner) || stat("/dev/console",&console) ||
    !sheng_fp_unlock_allowed(geteuid(),owner,console.st_uid,locked(),access("/var/db/sheng-fp/lockscreen_disabled",F_OK)==0) ||
    lstat("/var/db/sheng-fp/db.bin",&db) || !sheng_fp_db_enrolled(&db)){
  syslog(LOG_NOTICE,"ShengFingerprint: unlock precheck denied (euid=%u locked=%d)",(unsigned)geteuid(),locked());
  return 0;
 }
 const AuthorizationValue *name=NULL;AuthorizationContextFlags flags=0;
 if(m->plugin->cb->GetContextValue(m->engine,kAuthorizationEnvironmentUsername,&flags,&name)==errAuthorizationSuccess && name && name->length) {
  if(!name->data || name->length>256)return 0;
  char text[257];memcpy(text,name->data,name->length);text[name->length]=0;
  if(strnlen(text,name->length)<name->length-1)return 0;
  struct passwd *pw=getpwnam(text);if(!pw || pw->pw_uid!=owner){
   syslog(LOG_NOTICE,"ShengFingerprint: username context mismatch");
   return 0;
  }
 }
 const char *cli="/Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint/sheng-fp-cli";
 struct stat st;if(lstat(cli,&st)||!S_ISREG(st.st_mode)||st.st_uid!=0||(st.st_mode&022)||st.st_nlink!=1)return 0;
 char *args[]={(char*)cli,"identify","12000",NULL};char *env[]={"PATH=/usr/bin:/bin:/usr/sbin:/sbin",NULL};
 posix_spawn_file_actions_t actions;posix_spawn_file_actions_init(&actions);
 posix_spawn_file_actions_addopen(&actions,0,"/dev/null",O_RDONLY,0);
 posix_spawn_file_actions_addopen(&actions,1,"/dev/null",O_WRONLY,0);
 posix_spawn_file_actions_addopen(&actions,2,"/dev/null",O_WRONLY,0);
 pid_t pid;int rc=posix_spawn(&pid,cli,&actions,NULL,args,env);posix_spawn_file_actions_destroy(&actions);
 if(rc){syslog(LOG_NOTICE,"ShengFingerprint: spawn cli failed rc=%d",rc);return 0;}
 struct timespec start,now;clock_gettime(CLOCK_MONOTONIC,&start);
 for(;;){
  int status=0;pid_t done=waitpid(pid,&status,WNOHANG);
  if(done==pid){
   int ok=WIFEXITED(status)&&WEXITSTATUS(status)==0 && locked() &&
     stat("/dev/console",&console)==0 && console.st_uid==owner;
   syslog(LOG_NOTICE,"ShengFingerprint: identify finished ok=%d exit=%d",ok,WIFEXITED(status)?WEXITSTATUS(status):-1);
   return ok;
  }
  if(done<0)return 0;
  clock_gettime(CLOCK_MONOTONIC,&now);
  if(now.tv_sec-start.tv_sec>=16){kill(pid,SIGKILL);(void)waitpid(pid,NULL,WNOHANG);syslog(LOG_NOTICE,"ShengFingerprint: identify timed out");return 0;}
  usleep(25000);
 }
}
static OSStatus destroy_plugin(AuthorizationPluginRef p){free(p);return errAuthorizationSuccess;}
static OSStatus create(AuthorizationPluginRef p,AuthorizationEngineRef e,AuthorizationMechanismId id,AuthorizationMechanismRef *out){
 if(strcmp(id,"unlock"))return errAuthorizationInternal;
 Mechanism *m=calloc(1,sizeof(*m));if(!m)return errAuthorizationInternal;m->plugin=p;m->engine=e;*out=m;return errAuthorizationSuccess;
}
static OSStatus invoke(AuthorizationMechanismRef ref){Mechanism *m=ref;return m->plugin->cb->SetResult(m->engine,verify(m)?kAuthorizationResultAllow:kAuthorizationResultDeny);}
static OSStatus deactivate(AuthorizationMechanismRef ref){Mechanism *m=ref;return m->plugin->cb->DidDeactivate(m->engine);}
static OSStatus destroy_mechanism(AuthorizationMechanismRef ref){free(ref);return errAuthorizationSuccess;}
static const AuthorizationPluginInterface interface={kAuthorizationPluginInterfaceVersion,destroy_plugin,create,invoke,deactivate,destroy_mechanism};
OSStatus AuthorizationPluginCreate(const AuthorizationCallbacks *cb,AuthorizationPluginRef *out,const AuthorizationPluginInterface **api){
 if(!cb || !out || !api)return errAuthorizationInternal;Plugin *p=calloc(1,sizeof(*p));if(!p)return errAuthorizationInternal;p->cb=cb;*out=p;*api=&interface;return errAuthorizationSuccess;
}
