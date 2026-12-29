#!/usr/bin/env python3
"""Execute the production scratch-Data policy initializer with syscall stand-ins."""
import hashlib,json,subprocess
from pathlib import Path
root=Path(__file__).resolve().parents[1];out=root/'build/cpu-desktop/watchdog-policy';out.mkdir(parents=True,exist_ok=True)
s=(root/'package/BootWatchdogPolicy.c').read_text();body=s[s.index('static const char policy'):]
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
#define read k_read
#define write k_write
#define mkdir k_mkdir
#define fchown k_fchown
#define fchmod k_fchmod
#define fsync k_fsync
#define unlink k_unlink
#define rename k_rename
#define printf(...) ((void)0)
#define stat64 stat
// The policy wraps its calls in POLICY_CALL, which with policy_step sits above the extracted body: the boot log stand-in
// records nothing and passes the call's result through.
static int policy_step(const char *stage,int result){(void)stage;return result;}
#define POLICY_CALL(stage, expression) (policy_step(stage " enter", 0), policy_step(stage " returned", (expression)))
typedef void *proc_t;
struct mkdir_args {user_addr_t path;int mode;};
struct open_args {user_addr_t path;int flags,mode;};
struct read_args {int fd;user_addr_t cbuf;size_t nbyte;};
struct write_args {int fd;user_addr_t cbuf;size_t nbyte;};
struct fchown_args {int fd,uid,gid;};struct fchmod_args {int fd,mode;};
struct unlink_args {user_addr_t path;};struct fsync_args {int fd;};struct fstat64_args {int fd;user_addr_t ub;};struct close_args {int fd;};
struct rename_args {user_addr_t from;user_addr_t to;};
static char jobs[200];static int enabled,calls,opens,closes,md_error,open_error,temp_open_error,short_write,chown_error,bad_owner,close_error,marker_exists,renamed;
static int old_present,old_open_error,old_bad_owner,read_error,rename_error;static unsigned char old_data[16384];static size_t old_size,read_offset;
static unsigned char written_data[16384];static size_t written_size;
static int setup_arg,reset_arg,lite_arg,unlink_error,unlinks;static char unlinked[2][128];static char enable_arg[200];
static int PE_parse_boot_argn(const char *key,void *out,int n){if(!strcmp(key,"lite")){assert(n==4);memcpy(out,&lite_arg,4);return lite_arg!=0;}if(!strcmp(key,"setup")){assert(n==4);memcpy(out,&setup_arg,4);return setup_arg!=0;}if(!strcmp(key,"data-reset")){assert(n==4);memcpy(out,&reset_arg,4);return reset_arg!=0;}if(!strcmp(key,"disable-jobs")){assert(n==200);memcpy(out,jobs,200);return jobs[0]!=0;}if(!strcmp(key,"enable-jobs")){assert(n==200);memcpy(out,enable_arg,200);return enable_arg[0]!=0;}assert(!strcmp(key,"disable-watchdogd")&&n==4);memcpy(out,&enabled,4);return enabled!=0;}
static int copyout(const void *s,uintptr_t d,size_t n){++calls;memcpy((void *)d,s,n);return 0;}
static int copyin(uintptr_t s,void *d,size_t n){++calls;memcpy(d,(void *)s,n);return 0;}
static int k_unlink(proc_t p,struct unlink_args *a,int32_t *r){(void)p;(void)r;++calls;assert(unlinks<2);strcpy(unlinked[unlinks++],(char*)a->path);return unlink_error;}
static int k_mkdir(proc_t p,struct mkdir_args *a,int32_t *r){(void)p;(void)r;++calls;assert(!strcmp((char*)a->path,"/private/var/db/com.apple.xpc.launchd")&&a->mode==0755);return md_error;}
static int k_open(proc_t p,struct open_args *a,int32_t *r){(void)p;++calls;++opens;const char *path=(const char*)a->path;
 if(strstr(path,"disabled.migrated")){assert(a->flags==(O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW)&&a->mode==0644);if(marker_exists)return EEXIST;*r=8;return 0;}
 if(strstr(path,"disabled.plist.policy.tmp")){assert(a->flags==(O_WRONLY|O_CREAT|O_TRUNC|O_NOFOLLOW)&&a->mode==0644);if(temp_open_error)return temp_open_error;*r=7;return 0;}
 assert(!strcmp(path,"/private/var/db/com.apple.xpc.launchd/disabled.plist")&&a->flags==(O_RDONLY|O_NOFOLLOW)&&a->mode==0);
 if(old_open_error)return old_open_error;
 if(open_error)return open_error;
 if(!old_present)return ENOENT;
 read_offset=0;*r=6;return 0;}
static int k_read(proc_t p,struct read_args *a,user_ssize_t *r){(void)p;++calls;assert(a->fd==6);if(read_error)return read_error;size_t left=old_size-read_offset;size_t n=left<a->nbyte?left:a->nbyte;if(n)memcpy((void*)a->cbuf,old_data+read_offset,n);read_offset+=n;*r=(user_ssize_t)n;return 0;}
static int k_write(proc_t p,struct write_args *a,user_ssize_t *r){(void)p;++calls;assert(a->fd==7&&a->nbyte<=0x1f0&&written_size+a->nbyte<sizeof(written_data));memcpy(written_data+written_size,(void*)a->cbuf,a->nbyte);written_size+=a->nbyte;written_data[written_size]=0;*r=(user_ssize_t)a->nbyte-short_write;return 0;}
static int k_fchown(proc_t p,struct fchown_args *a,int32_t *r){(void)p;(void)r;++calls;assert(a->fd==7&&!a->uid&&!a->gid);return chown_error;}
static int k_fchmod(proc_t p,struct fchmod_args *a,int32_t *r){(void)p;(void)r;++calls;assert(a->fd==7&&a->mode==0644);return 0;}
static int k_fsync(proc_t p,struct fsync_args *a,int32_t *r){(void)p;(void)r;++calls;assert(a->fd==7);return 0;}
static int sys_fstat64(proc_t p,struct fstat64_args *a,int32_t *r){(void)p;(void)r;++calls;if(a->fd==6){(void)r;struct stat st={.st_uid=old_bad_owner?502:0,.st_gid=0,.st_mode=0100644,.st_size=(off_t)old_size};memcpy((void*)a->ub,&st,sizeof(st));return 0;}assert(a->fd==7);struct stat st={.st_uid=bad_owner?502:0,.st_gid=0,.st_mode=0100644,.st_size=(off_t)written_size};memcpy((void*)a->ub,&st,sizeof(st));return 0;}
static int sys_close(proc_t p,struct close_args *a,int32_t *r){(void)p;(void)r;++calls;++closes;assert(a->fd==6||a->fd==7||a->fd==8);return close_error;}
static int k_rename(proc_t p,struct rename_args *a,int32_t *r){(void)p;(void)r;++calls;assert(!strcmp((char*)a->from,"/private/var/db/com.apple.xpc.launchd/disabled.plist.policy.tmp")&&!strcmp((char*)a->to,"/private/var/db/com.apple.xpc.launchd/disabled.plist"));if(rename_error)return rename_error;renamed=1;return 0;}
'''
main=r'''
static unsigned char scratch[4096];
static void reset(void){enabled=1;jobs[0]=0;calls=opens=closes=md_error=open_error=temp_open_error=short_write=chown_error=bad_owner=close_error=marker_exists=renamed=0;old_present=old_open_error=old_bad_owner=read_error=rename_error=0;old_size=read_offset=0;written_size=0;written_data[0]=0;setup_arg=reset_arg=lite_arg=unlink_error=unlinks=0;enable_arg[0]=0;}
static void set_old(const char *text){reset();old_present=1;old_size=strlen(text);assert(old_size<sizeof(old_data));memcpy(old_data,text,old_size+1);}
static int run(void){return sheng_boot_watchdog_policy(NULL,(uintptr_t)scratch);}
int main(void){
 reset();enabled=0;assert(!run()&&!calls);
 reset();enabled=0;strcpy(jobs,"com.apple.identityservicesd,com.apple.locationd");assert(!run()&&strstr((char*)written_data,"<key>com.apple.identityservicesd</key><true/><key>com.apple.locationd</key><true/>")&&!strstr((char*)written_data,"watchdogd"));
 reset();strcpy(jobs,"com.apple.locationd");assert(!run()&&strstr((char*)written_data,"watchdogd")&&strstr((char*)written_data,"com.apple.locationd"));
 reset();strcpy(jobs,"bad<label");assert(run()==EINVAL&&!opens);
 reset();memset(jobs,'a',199);assert(!run()&&written_size<sizeof(written_data));
 reset();memset(scratch+0x400,0x5a,0x400);assert(!run()&&!sheng_watchdog_policy_status&&opens==3&&closes==2&&renamed&&written_size==strlen(policy)&&!memcmp(written_data,policy,written_size));
 for(unsigned i=0x400;i<0x800;++i)assert(scratch[i]==0x5a);
 reset();md_error=EEXIST;assert(!run()&&closes==2);
 reset();md_error=EACCES;assert(run()==EACCES&&!opens);
 reset();open_error=ELOOP;assert(run()==ELOOP&&!written_size&&!closes);   /* a symlink is refused */
 reset();short_write=1;assert(run()==EIO&&closes==1&&opens==2&&!renamed);
 reset();chown_error=EPERM;assert(run()==EPERM&&closes==1&&opens==2&&!renamed);
 reset();bad_owner=1;assert(run()==EINVAL&&closes==1&&opens==2&&!renamed);
 reset();close_error=EIO;assert(run()==EIO&&closes==1&&opens==2&&!renamed);
 reset();marker_exists=1;assert(!run()&&opens==3&&closes==1&&renamed);
 reset();temp_open_error=EACCES;assert(run()==EACCES&&closes==0&&opens==2&&!renamed);
 reset();rename_error=EIO;assert(run()==EIO&&closes==1&&opens==2&&!renamed);
 /* existing plist: keep every unrelated override, only merge the required keys */
 set_old("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<plist version=\"1.0\"><dict><key>com.openssh.sshd</key><false/><key>com.example.keep</key><true/><key>com.apple.ReportMemoryException</key><true/></dict></plist>\n");
 strcpy(jobs,"com.apple.locationd");
 const size_t old_len=old_size;const char *old_prefix="<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<plist version=\"1.0\"><dict>";
 assert(!run()&&!sheng_watchdog_policy_status&&opens==3&&closes==3&&renamed);
 assert(!strncmp((char*)written_data,old_prefix,strlen(old_prefix)));
 assert(strstr((char*)written_data,"<key>com.openssh.sshd</key><false/><key>com.example.keep</key><true/><key>com.apple.ReportMemoryException</key><true/><key>com.apple.watchdogd</key><true/><key>com.apple.locationd</key><true/></dict></plist>\n"));
 assert(written_size==old_len+strlen("<key>com.apple.watchdogd</key><true/><key>com.apple.locationd</key><true/>"));
 /* existing true values flip to false, with whitespace preserved, and no duplicate keys */
 set_old("<plist><dict>\n  <key>com.openssh.sshd</key>\n  <true/>\n  <key>com.apple.ReportMemoryException</key><true/>\n  <key>com.example.keep</key><false/>\n</dict></plist>\n");
 strcpy(enable_arg,"com.openssh.sshd,com.apple.ReportMemoryException");enabled=0;
 assert(!run()&&strstr((char*)written_data,"<key>com.openssh.sshd</key>\n  <false/>")&&!strstr((char*)written_data,"<key>com.openssh.sshd</key>\n  <true/>")&&strstr((char*)written_data,"<key>com.apple.ReportMemoryException</key><false/>")&&strstr((char*)written_data,"<key>com.example.keep</key><false/>")&&!strstr((char*)written_data,"<true/>"));
 assert(!strstr((char*)written_data,"<key>com.apple.ReportMemoryException</key><false/><key>com.apple.ReportMemoryException</key>"));
 /* existing false value flips to true, shrinking in place */
 set_old("<plist><dict><key>com.apple.locationd</key><false/></dict></plist>");enabled=0;strcpy(jobs,"com.apple.locationd");
 assert(!run()&&strstr((char*)written_data,"<key>com.apple.locationd</key><true/>")&&!strstr((char*)written_data,"<false/>"));
 /* existing key with a non-boolean value is refused, not overwritten */
 set_old("<plist><dict><key>com.openssh.sshd</key><integer>1</integer></dict></plist>");
 strcpy(enable_arg,"com.openssh.sshd");
 assert(run()==EINVAL&&!written_size&&!renamed);
 /* malformed XML, oversized file and bad owner are refused without writing */
 set_old("<plist><dict><key>com.example.keep</key><true/>");
 assert(run()==EINVAL&&!written_size&&!renamed);
 set_old("<plist><dict></dict></plist>");old_size=sizeof(old_data);assert(run()==ENOSPC&&!written_size&&!renamed);
 set_old("<plist><dict><key>com.example.keep</key><true/></dict></plist>");old_bad_owner=1;assert(run()==EINVAL&&!written_size&&!renamed);
 /* a read failure keeps the old file untouched */
 set_old("<plist><dict><key>com.example.keep</key><true/></dict></plist>");read_error=EIO;assert(run()==EIO&&!written_size&&!renamed);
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
 reset();setup_arg=1;assert(!run()&&unlinks==2&&opens==3);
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
static void reset(void){enabled=1;jobs[0]=0;calls=opens=closes=md_error=open_error=temp_open_error=short_write=chown_error=bad_owner=close_error=marker_exists=renamed=0;old_present=old_open_error=old_bad_owner=read_error=rename_error=0;old_size=read_offset=0;written_size=0;written_data[0]=0;setup_arg=reset_arg=lite_arg=unlink_error=unlinks=0;enable_arg[0]=0;}
static void set_old(const char *text){reset();old_present=1;old_size=strlen(text);assert(old_size<sizeof(old_data));memcpy(old_data,text,old_size+1);}
static int run(void){return sheng_boot_watchdog_policy(NULL,(uintptr_t)scratch);}
int main(void){
 /* macOS keeps ReportMemoryException disabled and leaves cameracaptured enabled for pure-kernel Virtual UVC 1.1. */
 reset();strcpy(jobs,"com.apple.CSCSupportd,com.apple.mdmclient.daemon.runatboot");
 assert(!run()&&!strstr((char*)written_data,"com.apple.cameracaptured")&&strstr((char*)written_data,"<key>com.apple.ReportMemoryException</key><true/>")&&strstr((char*)written_data,"<key>com.apple.CSCSupportd</key><true/>"));
 /* Explicit enable-jobs overrides a default disabled job without duplicate keys. */
 reset();strcpy(jobs,"com.apple.CSCSupportd");strcpy(enable_arg,"com.apple.ReportMemoryException,com.openssh.sshd");
 assert(!run()&&!strstr((char*)written_data,"<key>com.apple.ReportMemoryException</key><true/>")&&strstr((char*)written_data,"<key>com.apple.ReportMemoryException</key><false/>"));
 /* Existing SSH enablement survives the boot policy: only the required jobs are merged. */
 set_old("<plist><dict><key>com.openssh.sshd</key><false/><key>com.example.keep</key><true/></dict></plist>\n");enabled=0;
 assert(!run()&&strstr((char*)written_data,"<key>com.openssh.sshd</key><false/><key>com.example.keep</key><true/>")&&strstr((char*)written_data,"<key>com.apple.ReportMemoryException</key><true/>")&&!strstr((char*)written_data,"com.apple.watchdogd"));
 /* Full lite=2 + maximum legal disable-jobs + enable-jobs fits cleanly with the XML tail. */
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
print('PASS: production policy initializer; opt-in gate, exact content, ownership/mode checks, merge without overwrite, partial-write/close failures, marker and cleanup')
