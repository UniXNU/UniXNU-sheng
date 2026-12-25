#!/usr/bin/env python3
"""Run the macOS launchd job lists of package/BootWatchdogPolicy.c against a small in-memory file system."""
import plistlib
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/launchd-job-lists'
OUT.mkdir(parents=True, exist_ok=True)
source = (ROOT / 'package/BootWatchdogPolicy.c').read_text()
body = source[source.index('static const char policy'):]

ORIGINAL = '''<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
\t<key>RemovableServices</key>
\t<dict>
\t\t<key>com.apple.Finder</key>
\t\t<true/>
\t\t<key>com.openssh.sshd</key>
\t\t<true/>
\t</dict>
\t<key>InstallerRemovableServices</key>
\t<dict>
\t\t<key>com.apple.usbmuxd</key>
\t\t<true/>
\t</dict>
</dict>
</plist>
'''
USER = '''<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0">
<dict>
\t<key>com.apple.agent.one</key>
\t<false/>
\t<key>com.example.mine</key>
\t<true/>
</dict>
</plist>
'''


def c_string(text):
    return '\n'.join('"' + line.replace('\\', '\\\\').replace('"', '\\"').replace('\t', '\\t') + '\\n"'
                     for line in text.splitlines())


PREFIX = r'''
#define XNU_TARGET_OS_OSX 1
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#undef strlcat
#define strlcat k_strlcat
static size_t k_strlcat(char *d,const char *s,size_t n){size_t dl=strnlen(d,n),sl=strlen(s);if(dl==n)return n+sl;size_t c=sl<n-dl-1?sl:n-dl-1;memcpy(d+dl,s,c);d[dl+c]=0;return dl+sl;}
#define open k_open
#define read k_read
#define write k_write
#define mkdir k_mkdir
#define fchown k_fchown
#define fchmod k_fchmod
#define fsync k_fsync
#define unlink k_unlink
#define printf(...) ((void)0)
#define stat64 stat
static int policy_step(const char *stage,int result){(void)stage;return result;}
#define POLICY_CALL(stage, expression) (policy_step(stage " enter", 0), policy_step(stage " returned", (expression)))
typedef void *proc_t;
struct mkdir_args {user_addr_t path;int mode;};
struct open_args {user_addr_t path;int flags,mode;};
struct read_args {int fd;user_addr_t cbuf;size_t nbyte;};
struct write_args {int fd;user_addr_t cbuf;size_t nbyte;};
struct fchown_args {int fd,uid,gid;};struct fchmod_args {int fd,mode;};
struct unlink_args {user_addr_t path;};struct fsync_args {int fd;};struct fstat64_args {int fd;user_addr_t ub;};struct close_args {int fd;};

/* The files, and one injected failure: call number fail_at on a path that contains fail_path. */
struct file {char path[128];char data[40000];size_t size;int mode,used;};
static struct file files[24];
static struct {struct file *file;size_t at;int used,flags;} fds[8];
static const char *fail_path,*fail_call;static int fail_error,writes_to_user,link_path_used;static const char *link_path;
static char arg_jobs[200],arg_agents[256];static int arg_view=-1,has_agents;
static struct file *find(const char *path){for(unsigned i=0;i<24;++i)if(files[i].used&&!strcmp(files[i].path,path))return &files[i];return NULL;}
static struct file *put(const char *path,const char *text){struct file *f=find(path);if(!f)for(unsigned i=0;i<24&&!f;++i)if(!files[i].used)f=&files[i];assert(f);f->used=1;strcpy(f->path,path);f->size=strlen(text);assert(f->size<sizeof(f->data));memcpy(f->data,text,f->size+1);f->mode=0644;return f;}
static int failing(const char *call,const char *path){return fail_call&&!strcmp(fail_call,call)&&strstr(path,fail_path)?fail_error:0;}
static int PE_parse_boot_argn(const char *key,void *out,int n){
 if(!strcmp(key,"disable-jobs")){assert(n==200);memcpy(out,arg_jobs,200);return arg_jobs[0]!=0;}
 if(!strcmp(key,"disable-agents")){assert(n==256);memcpy(out,arg_agents,256);return has_agents;}
 if(!strcmp(key,"launchd-removable")){assert(n==4);if(arg_view<0)return 0;memcpy(out,&arg_view,4);return 1;}
 return 0;}
static int copyout(const void *s,uintptr_t d,size_t n){memcpy((void *)d,s,n);return 0;}
static int copyin(uintptr_t s,void *d,size_t n){memcpy(d,(void *)s,n);return 0;}
static int copyinstr(uintptr_t s,void *d,size_t n,size_t *done){size_t l=strlen((char *)s)+1;if(l>n)return ENAMETOOLONG;memcpy(d,(void *)s,l);*done=l;return 0;}
static int k_unlink(proc_t p,struct unlink_args *a,int32_t *r){(void)p;(void)a;(void)r;return ENOENT;}
static int k_mkdir(proc_t p,struct mkdir_args *a,int32_t *r){(void)p;(void)a;(void)r;return EEXIST;}
static int k_open(proc_t p,struct open_args *a,int32_t *r){(void)p;const char *path=(char *)a->path;int e=failing("open",path);if(e)return e;
 assert(a->flags&O_NOFOLLOW);if(link_path&&!strcmp(path,link_path)){link_path_used=1;return ELOOP;}
 struct file *f=find(path);if(!f){if(!(a->flags&O_CREAT))return ENOENT;f=put(path,"");f->mode=a->mode;}else if(a->flags&O_EXCL)return EEXIST;
 if(a->flags&O_TRUNC){f->size=0;f->data[0]=0;if(strstr(path,"/disabled.5"))++writes_to_user;}
 for(int i=0;i<8;++i)if(!fds[i].used){fds[i].used=1;fds[i].file=f;fds[i].at=0;fds[i].flags=a->flags;*r=i+3;return 0;}
 return EMFILE;}
static int k_read(proc_t p,struct read_args *a,user_ssize_t *r){(void)p;struct file *f=fds[a->fd-3].file;int e=failing("read",f->path);if(e)return e;
 assert(a->nbyte<=0x200);size_t n=f->size-fds[a->fd-3].at;if(n>a->nbyte)n=a->nbyte;if(n>100)n=100;memcpy((void *)a->cbuf,f->data+fds[a->fd-3].at,n);fds[a->fd-3].at+=n;*r=(user_ssize_t)n;return 0;}
static int k_write(proc_t p,struct write_args *a,user_ssize_t *r){(void)p;struct file *f=fds[a->fd-3].file;int e=failing("write",f->path);if(e)return e;
 assert(a->nbyte<=0x1f0&&f->size+a->nbyte<sizeof(f->data));memcpy(f->data+f->size,(void *)a->cbuf,a->nbyte);f->size+=a->nbyte;f->data[f->size]=0;*r=(user_ssize_t)a->nbyte;return 0;}
static int k_fchown(proc_t p,struct fchown_args *a,int32_t *r){(void)p;(void)r;assert(!a->uid&&!a->gid);return failing("fchown",fds[a->fd-3].file->path);}
static int k_fchmod(proc_t p,struct fchmod_args *a,int32_t *r){(void)p;(void)r;fds[a->fd-3].file->mode=a->mode;return 0;}
static int k_fsync(proc_t p,struct fsync_args *a,int32_t *r){(void)p;(void)r;return failing("fsync",fds[a->fd-3].file->path);}
static int sys_fstat64(proc_t p,struct fstat64_args *a,int32_t *r){(void)p;(void)r;struct file *f=fds[a->fd-3].file;struct stat st={.st_mode=(mode_t)(0100000|f->mode),.st_size=(off_t)f->size};memcpy((void *)a->ub,&st,sizeof(st));return 0;}
static int sys_close(proc_t p,struct close_args *a,int32_t *r){(void)p;(void)r;assert(fds[a->fd-3].used);fds[a->fd-3].used=0;return 0;}
'''

MAIN = r'''
#define LIST "/System/Library/Sandbox/com.apple.xpc.launchd.rootless.plist"
#define DB "/private/var/db/com.apple.xpc.launchd/"
static const char original[]=@ORIGINAL@;
static const char user_file[]=@USER@;
static unsigned char scratch[4096];
static void reset(void){
 memset(files,0,sizeof(files));memset(fds,0,sizeof(fds));fail_path=fail_call=NULL;fail_error=writes_to_user=link_path_used=0;link_path=NULL;
 arg_jobs[0]=arg_agents[0]=0;has_agents=0;arg_view=-1;sheng_launchd_view_status=-1;sheng_launchd_view_served=0;launchd_view_pending=0;
 put(LIST,original);}
static void agents(const char *labels){strcpy(arg_agents,labels);has_agents=1;}
static int run(void){memset(scratch+0x400,0x5a,0x400);int e=sheng_boot_watchdog_policy(NULL,(uintptr_t)scratch);
 for(unsigned i=0x400;i<0x800;++i)assert(scratch[i]==0x5a);for(unsigned i=0;i<8;++i)assert(!fds[i].used);return e;}
static const char *view(const char *path){return sheng_launchd_open_view((uintptr_t)path);}
static const char *text(const char *path){struct file *f=find(path);assert(f);return f->data;}
static int count(const char *s,const char *key){int n=0;for(const char *c=s;(c=strstr(c,key));c+=strlen(key))++n;return n;}
static void dump(const char *name,const char *s){char path[256];snprintf(path,sizeof(path),"%s/%s",getenv("LISTS_OUT"),name);FILE *f=fopen(path,"w");assert(f);fputs(s,f);fclose(f);}
int main(void){
 /* The view adds the disabled jobs and agents to Apple's list, once each, and leaves Apple's file alone. */
 reset();agents("com.apple.agent.one,com.apple.agent.two");strcpy(arg_jobs,"com.apple.ReportMemoryException,com.apple.Finder");
 assert(!run()&&!sheng_launchd_view_status);
 const char *v=view(LIST);assert(v&&!strcmp(v,DB "removable.plist")&&find(v)->mode==0600&&sheng_launchd_view_served==1);
 assert(count(text(v),"<key>com.apple.agent.one</key><true/>")==1&&count(text(v),"<key>com.apple.agent.two</key><true/>")==1);
 assert(count(text(v),"com.apple.ReportMemoryException")==1&&count(text(v),"<key>com.apple.Finder</key>")==1);
 assert(!strcmp(text(LIST),original));dump("view.plist",text(v));dump("user.plist",text(DB "disabled.501.plist"));
 /* It is given once, so a process that later becomes root cannot feed launchd its own list. */
 assert(!view(LIST));
 /* Other paths get nothing and do not use it up. */
 reset();agents("com.apple.agent.one");assert(!run()&&!view("/System/Library/Sandbox/rootless.conf")&&!view(DB "disabled.plist")&&view(LIST));
 /* A path too long to copy is not an error for launchd. */
 {static char longer[5000];memset(longer,'a',sizeof(longer)-1);reset();agents("com.apple.agent.one");assert(!run()&&!view(longer)&&view(LIST));}
 /* The agents reach the per-user file: uid 501 always, other users when they have one. */
 reset();agents("com.apple.agent.one,com.apple.agent.two");put(DB "disabled.502.plist",user_file);
 assert(!run()&&count(text(DB "disabled.501.plist"),"<true/>")==2&&!find(DB "disabled.503.plist"));
 /* The user's own choices stay: an enabled agent stays enabled, other entries are untouched. */
 {const char *u=text(DB "disabled.502.plist");assert(count(u,"com.apple.agent.one")==1&&strstr(u,"<key>com.apple.agent.one</key>\n\t<false/>")&&count(u,"com.apple.agent.two</key><true/>")==1&&strstr(u,"com.example.mine"));dump("user502.plist",u);}
 /* A second boot changes nothing and does not write the users' files again. */
 writes_to_user=0;assert(!run()&&!writes_to_user&&view(LIST));
 /* An empty dictionary is opened up. */
 reset();agents("com.apple.agent.one");put(DB "disabled.501.plist","<plist version=\"1.0\">\n<dict/>\n</plist>\n");
 assert(!run()&&!strcmp(text(DB "disabled.501.plist"),"<plist version=\"1.0\">\n<dict><key>com.apple.agent.one</key><true/></dict>\n</plist>\n"));
 /* A user file that is not an XML property list is left as it is. */
 reset();agents("com.apple.agent.one");put(DB "disabled.501.plist","bplist00rubbish");assert(!run()&&!strcmp(text(DB "disabled.501.plist"),"bplist00rubbish")&&!sheng_launchd_view_status);
 /* A symbolic link in place of a user file is refused. */
 reset();agents("com.apple.agent.one");link_path=DB "disabled.501.plist";assert(!run()&&link_path_used&&!find(link_path)&&view(LIST));
 /* disable-agents=0 drops the agents; launchd then clears their old entries itself, as they are not in the view. */
 reset();agents("0");assert(!run()&&!find(DB "disabled.501.plist"));v=view(LIST);assert(v&&!strstr(text(v),"agent"));
 /* launchd-removable=0 turns the whole mechanism off and keeps disable-jobs as it was. */
 reset();agents("com.apple.agent.one");arg_view=0;assert(!run()&&!view(LIST)&&!find(DB "removable.plist")&&!find(DB "disabled.501.plist")&&strstr(text(DB "disabled.plist"),"ReportMemoryException"));
 /* A label that begins another one is a label of its own. */
 reset();agents("com.apple.Find,com.apple.agent.one,com.apple.agent.on");assert(!run());v=view(LIST);assert(v&&count(text(v),"<key>com.apple.Find</key><true/>")==1&&count(text(v),"<key>com.apple.agent.on</key><true/>")==1);
 /* Labels are checked like those of disable-jobs. */
 reset();agents("bad<label");assert(!run()&&!view(LIST)&&sheng_launchd_view_status==EINVAL&&!find(DB "disabled.501.plist"));
 /* Every failure on the way to the view leaves launchd with Apple's file and the boot unharmed. */
 static const struct {const char *call,*path;} faults[]={{"open","rootless.plist"},{"read","rootless.plist"},{"open","removable.plist"},{"write","removable.plist"},{"fchown","removable.plist"},{"fsync","removable.plist"}};
 for(unsigned i=0;i<sizeof(faults)/sizeof(faults[0]);++i){reset();agents("com.apple.agent.one");fail_call=faults[i].call;fail_path=faults[i].path;fail_error=EIO;assert(!run()&&!view(LIST)&&sheng_launchd_view_status==EIO&&!strcmp(text(LIST),original));}
 static const char *const broken[]={"","bplist00","<plist><dict></dict></plist>","<key>RemovableServices</key>","<key>RemovableServices</key><true/><dict></dict>"};
 for(unsigned i=0;i<sizeof(broken)/sizeof(broken[0]);++i){reset();agents("com.apple.agent.one");put(LIST,broken[i]);assert(!run()&&!view(LIST)&&sheng_launchd_view_status);}
 /* Too large to extend, and exactly at the limit of the buffer. */
 {static char big[39000];memset(big,' ',sizeof(big)-1);memcpy(big,original,strlen(original));reset();agents("com.apple.agent.one");put(LIST,big);assert(!run()&&!view(LIST)&&sheng_launchd_view_status==EFBIG);
  for(size_t n=sizeof(launchd_text)-80;n<sizeof(launchd_text)+4;++n){memset(big,' ',sizeof(big)-1);memcpy(big,original,strlen(original));big[n]=0;reset();agents("com.apple.agent.one");put(LIST,big);assert(!run());const char *w=view(LIST);assert(!w==!!sheng_launchd_view_status);if(w)assert(strlen(text(w))==find(w)->size&&strstr(text(w),"agent.one"));}}
 /* A user file that fails to write does not take the view away. */
 reset();agents("com.apple.agent.one");fail_call="write";fail_path="disabled.501.plist";fail_error=ENOSPC;assert(!run()&&view(LIST));
 /* The longest argument. */
 reset();for(unsigned i=0;i<255;++i)arg_agents[i]=(i&1)?',':(char)('a'+(i/2)%26);arg_agents[255]=0;has_agents=1;assert(!run()&&view(LIST));
 return 0;
}
'''

test = OUT / 'test.c'
test.write_text(PREFIX + f'#include "{ROOT / "package/LaunchdJobLists.h"}"\n' + body +
                MAIN.replace('@ORIGINAL@', c_string(ORIGINAL)).replace('@USER@', c_string(USER)))
subprocess.run(['clang', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-O1', '-g',
                '-fsanitize=address,undefined', str(test), '-o', str(OUT / 'test')], check=True, timeout=45)
subprocess.run([str(OUT / 'test')], check=True, timeout=30, env={'LISTS_OUT': str(OUT)})

# The text the kernel writes must be what a property list reader sees.
view = plistlib.loads((OUT / 'view.plist').read_bytes())
want = plistlib.loads(ORIGINAL.encode())
want['RemovableServices'].update({label: True for label in (
    'com.apple.ReportMemoryException', 'com.apple.agent.one', 'com.apple.agent.two')})
assert view == want, view
assert plistlib.loads((OUT / 'user.plist').read_bytes()) == {'com.apple.agent.one': True, 'com.apple.agent.two': True}
assert plistlib.loads((OUT / 'user502.plist').read_bytes()) == {
    'com.apple.agent.one': False, 'com.apple.agent.two': True, 'com.example.mine': True}

# Only launchd (pid 1) may be given the view, and Apple's file is the fallback when it cannot be opened.
patch = (ROOT / 'patches/xnu-12377/sheng-launchd-removable-view.patch').read_text()
added = ' '.join(re.findall(r'(?m)^\+(?!\+\+)(.*)$', patch))
for part in ('proc_getpid(p) == 1', 'O_ACCMODE) == O_RDONLY', 'UIO_SYSSPACE', 'weak_import'):
    if part not in added:
        sys.exit(f'FAIL: the kernel patch lost "{part}"')
if 'sheng-launchd-removable-view.patch' not in (ROOT / 'patches/xnu-12377/series').read_text().split():
    sys.exit('FAIL: the kernel patch is not in the series')
print('PASS: launchd job lists: view for launchd alone, once per boot; per-user entries; user choices kept; Apple\'s file on every failure')
