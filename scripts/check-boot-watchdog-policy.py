#!/usr/bin/env python3
"""Execute the production scratch-Data policy initializer with syscall stand-ins."""
import hashlib,json,subprocess
from pathlib import Path
root=Path(__file__).resolve().parents[1];out=root/'build/cpu-desktop/watchdog-policy';out.mkdir(parents=True,exist_ok=True)
s=(root/'package/BootWatchdogPolicy.c').read_text();body=f'#include "{root/"package/LaunchdJobLists.h"}"\n'+s[s.index('static const char policy'):]
prefix=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <errno.h>
#undef strlcat
#define strlcat k_strlcat
static size_t k_strlcat(char *d,const char *s,size_t n){size_t dl=strnlen(d,n),sl=strlen(s);if(dl==n)return n+sl;size_t c=sl<n-dl-1?sl:n-dl-1;memcpy(d+dl,s,c);d[dl+c]=0;return dl+sl;}
#include <fcntl.h>
#define open k_open
#define write k_write
#define read k_read
#define mkdir k_mkdir
#define fchown k_fchown
#define fchmod k_fchmod
#define fsync k_fsync
#define unlink k_unlink
#define printf(...) ((void)0)
#define stat64 stat
// The policy wraps its calls in POLICY_CALL, which with policy_step sits above the extracted body: the boot log stand-in
// records nothing and passes the call's result through.
static int policy_step(const char *stage,int result){(void)stage;return result;}
#define POLICY_CALL(stage, expression) (policy_step(stage " enter", 0), policy_step(stage " returned", (expression)))
typedef void *proc_t;
struct mkdir_args {user_addr_t path;int mode;};
struct open_args {user_addr_t path;int flags,mode;};
struct write_args {int fd;user_addr_t cbuf;size_t nbyte;};struct read_args {int fd;user_addr_t cbuf;size_t nbyte;};
struct fchown_args {int fd,uid,gid;};struct fchmod_args {int fd,mode;};
struct unlink_args {user_addr_t path;};struct fsync_args {int fd;};struct fstat64_args {int fd;user_addr_t ub;};struct close_args {int fd;};
static char jobs[200];static int enabled,calls,opens,closes,md_error,open_error,short_write,chown_error,bad_owner,close_error,marker_exists;
static unsigned char written_data[8192];static size_t written_size;
static int setup_arg,reset_arg,lite_arg,unlink_error,unlinks;static char unlinked[2][128];static char enable_arg[200];
// The job lists of macOS have their own check, check-launchd-job-lists-host.py.
static int PE_parse_boot_argn(const char *key,void *out,int n){if(!strcmp(key,"launchd-removable")){assert(n==4);memset(out,0,4);return 1;}if(!strcmp(key,"lite")){assert(n==4);memcpy(out,&lite_arg,4);return lite_arg!=0;}if(!strcmp(key,"setup")){assert(n==4);memcpy(out,&setup_arg,4);return setup_arg!=0;}if(!strcmp(key,"data-reset")){assert(n==4);memcpy(out,&reset_arg,4);return reset_arg!=0;}if(!strcmp(key,"disable-jobs")){assert(n==200);memcpy(out,jobs,200);return jobs[0]!=0;}if(!strcmp(key,"enable-jobs")){assert(n==200);memcpy(out,enable_arg,200);return enable_arg[0]!=0;}assert(!strcmp(key,"disable-watchdogd")&&n==4);memcpy(out,&enabled,4);return enabled!=0;}
static int copyout(const void *s,uintptr_t d,size_t n){++calls;memcpy((void *)d,s,n);return 0;}
__attribute__((unused)) static int copyinstr(uintptr_t s,void *d,size_t n,size_t *l){(void)s;(void)d;(void)n;(void)l;return EFAULT;}
__attribute__((unused)) static int k_read(proc_t p,struct read_args *a,user_ssize_t *r){(void)p;(void)a;(void)r;return EIO;}
static int copyin(uintptr_t s,void *d,size_t n){++calls;memcpy(d,(void *)s,n);return 0;}
static int k_unlink(proc_t p,struct unlink_args *a,int32_t *r){(void)p;(void)r;++calls;assert(unlinks<2);strcpy(unlinked[unlinks++],(char*)a->path);return unlink_error;}
static int k_mkdir(proc_t p,struct mkdir_args *a,int32_t *r){(void)p;(void)r;++calls;assert(!strcmp((char*)a->path,"/private/var/db/com.apple.xpc.launchd")&&a->mode==0755);return md_error;}
static int k_open(proc_t p,struct open_args *a,int32_t *r){(void)p;++calls;++opens;assert(a->mode==0644);if(strstr((char*)a->path,"disabled.migrated")){assert(a->flags==(O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW));if(marker_exists)return EEXIST;*r=8;return 0;}assert(a->flags==(O_WRONLY|O_CREAT|O_TRUNC|O_NOFOLLOW)&&strstr((char*)a->path,"/disabled.plist"));if(open_error)return open_error;*r=7;return 0;}
static int k_write(proc_t p,struct write_args *a,user_ssize_t *r){(void)p;++calls;assert(a->fd==7&&a->nbyte<=0x1f0&&written_size+a->nbyte<sizeof(written_data));memcpy(written_data+written_size,(void*)a->cbuf,a->nbyte);written_size+=a->nbyte;written_data[written_size]=0;*r=(user_ssize_t)a->nbyte-short_write;return 0;}
static int k_fchown(proc_t p,struct fchown_args *a,int32_t *r){(void)p;(void)r;++calls;assert(a->fd==7&&!a->uid&&!a->gid);return chown_error;}
static int k_fchmod(proc_t p,struct fchmod_args *a,int32_t *r){(void)p;(void)r;++calls;assert(a->fd==7&&a->mode==0644);return 0;}
static int k_fsync(proc_t p,struct fsync_args *a,int32_t *r){(void)p;(void)r;++calls;assert(a->fd==7);return 0;}
static int sys_fstat64(proc_t p,struct fstat64_args *a,int32_t *r){(void)p;(void)r;++calls;assert(a->fd==7);struct stat st={.st_uid=bad_owner?502:0,.st_gid=0,.st_mode=0100644,.st_size=(off_t)written_size};memcpy((void*)a->ub,&st,sizeof(st));return 0;}
static int sys_close(proc_t p,struct close_args *a,int32_t *r){(void)p;(void)r;++calls;++closes;assert(a->fd==7||a->fd==8);return close_error;}
'''
main=r'''
static unsigned char scratch[4096];
static void reset(void){enabled=1;jobs[0]=0;calls=opens=closes=md_error=open_error=short_write=chown_error=bad_owner=close_error=marker_exists=0;written_size=0;setup_arg=reset_arg=lite_arg=unlink_error=unlinks=0;enable_arg[0]=0;}
static int run(void){return sheng_boot_watchdog_policy(NULL,(uintptr_t)scratch);}
int main(void){
 reset();enabled=0;assert(!run()&&!calls);
 reset();enabled=0;strcpy(jobs,"com.apple.identityservicesd,com.apple.locationd");assert(!run()&&strstr((char*)written_data,"<key>com.apple.identityservicesd</key><true/><key>com.apple.locationd</key><true/>")&&!strstr((char*)written_data,"watchdogd"));
 reset();strcpy(jobs,"com.apple.locationd");assert(!run()&&strstr((char*)written_data,"watchdogd")&&strstr((char*)written_data,"com.apple.locationd"));
 reset();strcpy(jobs,"bad<label");assert(run()==EINVAL&&!opens);
 reset();memset(jobs,'a',199);assert(!run()&&written_size<sizeof(written_data));
 reset();memset(scratch+0x400,0x5a,0x400);assert(!run()&&!sheng_watchdog_policy_status&&opens==2&&closes==2&&written_size==strlen(policy)&&!memcmp(written_data,policy,written_size));
 for(unsigned i=0x400;i<0x800;++i)assert(scratch[i]==0x5a);
 reset();md_error=EEXIST;assert(!run()&&closes==2);
 reset();md_error=EACCES;assert(run()==EACCES&&!opens);
 reset();open_error=ELOOP;assert(run()==ELOOP&&!written_size&&!closes);   /* a symlink is refused */
 reset();short_write=1;assert(run()==EIO&&closes==1&&opens==1);
 reset();chown_error=EPERM;assert(run()==EPERM&&closes==1&&opens==1);
 reset();bad_owner=1;assert(run()==EINVAL&&closes==1&&opens==1);
 reset();close_error=EIO;assert(run()==EIO&&closes==1&&opens==1);
 reset();marker_exists=1;assert(!run()&&opens==2&&closes==1);
 /* lite=1 adds the built-in jobs, with or without other options. */
 reset();enabled=0;lite_arg=1;assert(!run()&&strstr((char*)written_data,"<key>com.apple.photoanalysisd</key><true/>")&&strstr((char*)written_data,"<key>com.apple.identityservicesd</key><true/>")&&!strstr((char*)written_data,"watchdogd")&&written_size<sizeof(written_data));
 reset();lite_arg=1;strcpy(jobs,"com.apple.locationd");assert(!run()&&strstr((char*)written_data,"watchdogd")&&strstr((char*)written_data,"com.apple.eyereliefd"));
 /* Compare the complete sch3 and sch4 policy bytes, including the default camera job. */
 reset();lite_arg=1;strcpy(jobs,"com.apple.cameracaptured");assert(!run());
 char baseline[sizeof(written_data)];memcpy(baseline,written_data,written_size);baseline[written_size]=0;
 reset();lite_arg=2;strcpy(jobs,"com.apple.cameracaptured");assert(!run());
 const char *extra="<key>com.apple.iconservices.iconservicesagent</key><true/>";
 char *key=strstr((char*)written_data,extra);assert(key);
 memmove(key,key+strlen(extra),strlen(key+strlen(extra))+1);
 assert(!strcmp(baseline,(char*)written_data) && !strstr(baseline,extra));
 reset();enabled=0;lite_arg=3;assert(!run()&&!opens);
 /* setup=1 removes Setup's completion flags (both files) before the policy, and works without any other option. */
 reset();enabled=0;setup_arg=1;assert(!run()&&unlinks==2&&!strcmp(unlinked[0],"/private/var/mobile/Library/Preferences/com.apple.purplebuddy.plist")&&!strcmp(unlinked[1],"/private/var/mobile/Library/Preferences/com.apple.purplebuddy.notbackedup.plist")&&!opens);
 reset();setup_arg=1;assert(!run()&&unlinks==2&&opens==2);
 reset();setup_arg=1;unlink_error=ENOENT;assert(!run()&&unlinks==2);   /* already absent is fine */
 reset();setup_arg=1;unlink_error=EACCES;assert(run()==EACCES&&unlinks==1&&!opens);
 reset();setup_arg=0;assert(!run()&&!unlinks);setup_arg=2;enabled=0;assert(!run()&&!unlinks);
 reset();enabled=0;reset_arg=2;assert(!run()&&unlinks==2);   /* erase Data and show Hello */
 reset();enabled=0;reset_arg=1;assert(!run()&&!unlinks);   /* erase Data, Setup stays skipped */
 /* enable-jobs=<label>[,...] writes each label as enabled (false), alone or beside disabled jobs. */
 reset();enabled=0;strcpy(enable_arg,"com.openssh.sshd");assert(!run()&&strstr((char*)written_data,"<key>com.openssh.sshd</key><false/>")&&!strstr((char*)written_data,"<true/>"));
 reset();enabled=0;strcpy(jobs,"com.apple.cameracaptured");strcpy(enable_arg,"com.openssh.sshd,com.example.two");assert(!run()&&strstr((char*)written_data,"<key>com.apple.cameracaptured</key><true/>")&&strstr((char*)written_data,"<key>com.openssh.sshd</key><false/><key>com.example.two</key><false/>"));
 reset();enabled=0;strcpy(enable_arg,"bad<label");assert(run()==EINVAL&&!opens);
 return 0;
}
'''
(out/'test.c').write_text(prefix+body+main)
subprocess.run(['clang','-std=c11','-Wall','-Wextra','-Werror','-O1','-g','-fsanitize=address,undefined',str(out/'test.c'),'-o',str(out/'test')],check=True,timeout=45)
subprocess.run([str(out/'test')],check=True,timeout=10)
osx_main=r'''
static unsigned char scratch[4096];
static void reset(void){enabled=1;jobs[0]=0;calls=opens=closes=md_error=open_error=short_write=chown_error=bad_owner=close_error=marker_exists=0;written_size=0;setup_arg=reset_arg=lite_arg=unlink_error=unlinks=0;enable_arg[0]=0;}
static int run(void){return sheng_boot_watchdog_policy(NULL,(uintptr_t)scratch);}
int main(void){
 /* macOS keeps ReportMemoryException disabled and leaves cameracaptured enabled for pure-kernel Virtual UVC 1.1. */
 reset();strcpy(jobs,"com.apple.CSCSupportd,com.apple.mdmclient.daemon.runatboot");
 assert(!run()&&!strstr((char*)written_data,"com.apple.cameracaptured")&&strstr((char*)written_data,"<key>com.apple.ReportMemoryException</key><true/>")&&strstr((char*)written_data,"<key>com.apple.CSCSupportd</key><true/>"));
 /* Explicit enable-jobs overrides a default disabled job without duplicate keys. */
 reset();strcpy(jobs,"com.apple.CSCSupportd");strcpy(enable_arg,"com.apple.ReportMemoryException,com.openssh.sshd");
 assert(!run()&&!strstr((char*)written_data,"<key>com.apple.ReportMemoryException</key><true/>")&&strstr((char*)written_data,"<key>com.apple.ReportMemoryException</key><false/>"));
 /* Full lite=2 + maximum legal disable-jobs + enable-jobs fits cleanly in policy[6144] with intact XML tail. */
 reset();lite_arg=2;
 for(unsigned i=0;i<199;++i){jobs[i]=(i&1)?',':(char)('a'+(i/2)%26);enable_arg[i]=(i&1)?',':(char)('A'+(i/2)%26);}
 jobs[199]=0;enable_arg[199]=0;
 assert(!run()&&written_size>2048&&written_size<sizeof(policy)&&!strcmp((char*)written_data+written_size-strlen(policy_tail),policy_tail));
 return 0;
}
'''
(out/'test_osx.c').write_text(prefix+body+osx_main)
subprocess.run(['clang','-std=c11','-DXNU_TARGET_OS_OSX=1','-Wall','-Wextra','-Werror','-O1','-g','-fsanitize=address,undefined',str(out/'test_osx.c'),'-o',str(out/'test_osx')],check=True,timeout=45)
subprocess.run([str(out/'test_osx')],check=True,timeout=10)
(out/'report.json').write_text(json.dumps(dict(passed=True,source_body_sha256=hashlib.sha256(body.encode()).hexdigest(),syscalls_substituted=True,hardware_policy_accepted=False),indent=2)+'\n')
print('PASS: production policy initializer; opt-in gate, exact content, ownership/mode checks, no overwrite, partial-write/close failures, marker and cleanup')
