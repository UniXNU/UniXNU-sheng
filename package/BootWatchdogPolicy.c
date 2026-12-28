// SPDX-License-Identifier: MIT
// Explicit temporary bring-up policy for an unavailable watchdog backend.
// Runs after writable scratch Data mounts, before the unchanged launchd exec.
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/sysproto.h>
#include <sys/fcntl.h>
#include <sys/stat.h>
#include <pexpert/pexpert.h>

extern void boot_log_startup_result(const char *, int) __attribute__((weak_import));
static int policy_step(const char *stage, int result) {
 if (&boot_log_startup_result) boot_log_startup_result(stage, result);
 return result;
}
#define POLICY_CALL(stage, expression) (policy_step(stage " enter", 0), policy_step(stage " returned", (expression)))

static const char policy_head[] __attribute__((section("__DATA_CONST,__const"))) =
 "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
 "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
 "<plist version=\"1.0\"><dict>";
static const char policy_watchdogd[] __attribute__((section("__DATA_CONST,__const"))) = "<key>com.apple.watchdogd</key><true/>";
// Bring-up isolation: hardware stacks show identityservicesd, contextstored and locationd in a
// cycle of synchronous XPC waits. A disabled job makes its Mach service lookups fail instead of hang.
// disable-jobs=<label>[,<label>...] (restricted label characters, bounded length).
static const char policy_tail[] __attribute__((section("__DATA_CONST,__const"))) = "</dict></plist>\n";
// lite=1: jobs that only reach for the network, iCloud or the photo library and have nothing to do on this tablet (no radios, no accounts),
// all of which start at the first boot of a fresh Data and compete with SpringBoard for the CPU and for memory. The first three are the
// cycle of synchronous XPC waits the isolation work found. Labels are the ones in the target's own LaunchDaemons.
static const char lite_jobs[] __attribute__((section("__DATA_CONST,__const"))) =
 "com.apple.identityservicesd,com.apple.locationd,com.apple.CommCenter,"
 "com.apple.photoanalysisd,com.apple.mediaanalysisd,com.apple.mediastream.mstreamd,com.apple.icloud.searchpartyd,"
 "com.apple.findmy.findmybeaconingd,com.apple.financed,com.apple.softwareupdateservicesd,"
 "com.apple.ndoagent,com.apple.biomesyncd,com.apple.email.maild,com.apple.amsengagementd,com.apple.adid,com.apple.eyereliefd,"
 // Crash or respawn loops seen on hardware (int-176): fairplayd.A2 is KeepAlive and exits at once (22 launches in 6 minutes), passd crashes,
 // obliteration is a data-wipe daemon with nothing to do here. iconservicesagent also dies in CI::GLContext::init, but disabling it leaves
 // the icons missing (seen on hardware), so the usual lite policy keeps it enabled. coreduetd keeps one thread above 50 % of a core for the whole boot
 // (the kernel's "burning CPU" report in i480 to i556), holding a big core and the P domain at its top clock.
 "com.apple.fairplayd.A2,com.apple.passd,com.apple.mobile.obliteration,com.apple.coreduetd,"
 // Advice and statistics services with nothing to advise on here (untagged-3f2bd680: PerfPowerServices alone held 1.8 of 7 CPUs while it
 // wrote its power database, BackgroundShortcutRunner 0.3 to 0.5 all boot, duetexpertd 0.17 in Safari). Temporarily disabled to measure.
 "com.apple.PerfPowerServices,com.apple.PerfPowerServicesExtended,com.apple.perfpowermetricd,com.apple.siriinferenced,"
 "com.apple.siriknowledged,com.apple.siriactionsd,com.apple.duetexpertd,com.apple.modelcatalogd";
// The board's always-on switches (pexpert/gen/bootargs.c reads them after the command line, which wins), so the boot loader's line,
// at most 1000 bytes, carries only what changes between images: the staged system apps' view over /Applications (their icons), the
// data-protection class kept on the unencrypted Data volume (PosterBoard's wallpaper store), and the camera daemon off (no camera:
// it held a GPU client and wrote denied trace files every 5 s).
// The scheduler hygiene checks of a development kernel are off, as a shipping (release) kernel has none. Their default mode (2)
// panics: an interrupts-off window of 786 us in a work queue thread's priority change panicked the board (untagged-203fd45bf).
// Mode 1 (trace) reports only to kdebug and DTrace, which nothing on this board records, and keeps the whole measurement: every outermost
// preemption disable masks interrupts and takes a three-frame backtrace and a timestamp, every matching enable another timestamp
// (osfmk/arm/preemption_disable.c). The interrupt check of xnu-12377 takes a timestamp at every interrupt mask and unmask in any
// mode, as long as its static key is on (osfmk/arm/machine_routines_common.c; xnu-10063 takes it only while a mode is on). So both
// modes are 0 and validation_disables turns the two static keys off (0x10000 preemption, 0x40 interrupts; this takes a kernel whose
// static keys read the built-in arguments, otherwise only the modes apply). Its bit 0x1000 stops the development kernel from
// zero-filling every other page a process releases with madvise (madvise_free_debug_sometimes, osfmk/vm/vm_object.c), which a
// release kernel never does. The checks that find kernel defects (assertions 0x800, mapping list 0x4, process reference tracking
// 0x20000) stay on.
// The command line wins: validation_disables=0 sched_preemption_disable_debug_mode=1 interrupt-masked-debug-mode=1 traces again.
// macOS 27.3 also takes here the switches only its kernel reads, which do not fit the command line any more: userspace reads the
// scaled timebase itself, signatures are authenticated per block at first use, the cover touchpad takes a lone contact, the
// scheduler's two-cluster matrix, the boot payload's memory returned, the thermal probe (sampled every 100 ms) and the level macOS
// reads from it, the board clock, and CI_ENABLE_MPS=0 injected into iconservicesagent at execve before Core Image latches MPS.
// The Metal plugin reads its own switches from kern.bootargs, so they stay on the command line.
// gpu-owned-coherent=1 maps the GPU's own buffers on the IO-coherent path once the boot's coherence proof passes (GpuPowerProbe.cpp),
// and only then does the kernel report NativeAdrenoParamsOwnedCoherent. Turnip offers its cached coherent memory type on that flag
// alone, and the metal2vulkan runtime refuses a device without a HOST_VISIBLE, HOST_COHERENT and HOST_CACHED type: without the switch
// the plugin has no device and WindowServer aborts after waiting 30 s for one. gpu-owned-coherent=0 turns it off.
// vmm-hide names the processes that read kern.hv_vmm_present as 0 (UniXNU's macos-vmm-present-proc-filter patch; AMFI and every
// other reader still see /defaults/vmm-present): the Apple ID, push/IDS/iMessage, AirPlay and Continuity daemons then take the
// physical-Mac FairPlayIOKit, Anisette, APNS, IDS and network-profile monitoring paths. A kernel without the patch ignores it.
// ControlCenter hosts the AirPlay receiver: -[APRKStreamRenderingManager isAirPlayReceiverSupported] returns
// IsAppleInternalBuild() when APSIsVirtualMachine() reads kern.hv_vmm_present as 1, so the receiver never binds port 7000
// or advertises _airplay._tcp/_raop._tcp. wifip2pd checks kern.hv_vmm_present directly and rejects all XPC clients
// ("because virtual machine does not support Wi-Fi"), preventing AirDrop/mDNS/sharingd from activating awdl0 even when
// awdl=1 exposes the real daemon. Weather and WeatherWidget load VFX.framework, which reads kern.hv_vmm_present once
// during initialization and disables Metal Tier-2 argument-buffer encoding (newArgumentEncoderWithBufferBinding:)
// whenever it reads 1 (verified on both Apple silicon stock macOS and Adreno 740), leaving Weather's animated 3D sky
// background as a flat gradient with zero clouds or particles. AppleIDSettings, followupd, FollowUpUI (System Settings
// Apple Account & "Update Apple Account Settings" daemon/UI), along with cdpd, cloudd and accountsd, read
// kern.hv_vmm_present directly and display "macOS running on virtual machine can't be used to edit certain account
// information" or block iCloud/account setup when it reads 1.
// The kernel compares each name with proc_best_name and keeps 255 bytes of the list; a name with a space (the "AirPlay Receiver"
// app) cannot be listed, as the boot arguments are split at spaces.
// ReportMemoryException is off: small daemons cross their advisory memory limits here, and it wrote a diagnostic for each
// crossing at up to 62% of a CPU (macOS cd43/cd44).
char PE_builtin_boot_args[]="owner-staged-apps=1 owner-dataprotect=1 uefi-watchdog=1 "
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    "disable-jobs=com.apple.ReportMemoryException "
#else
    "disable-jobs=com.apple.cameracaptured,com.apple.ReportMemoryException "
#endif
    "sched_preemption_disable_debug_mode=0 interrupt-masked-debug-mode=0 validation_disables=0x11040"
#if XNU_TARGET_OS_OSX
    " timebase-user=1 cs-lazy=1 keyboard-lone=1 armcpu-edge=1 boot-payload-release=1 thermal=1 thermal-ms=500 thermal-level=1 cpufreq-boost=0 cpufreq-cap=1555 board-clock=7 gpu-pool=0 acm_fastsim=1 exec-env=iconservicesagent:CI_ENABLE_MPS=0 vmm-hide=adid,fairplayd,fairplaydeviceidentityd,akd,corebrightnessd,apsd,identityservicesd,imagent,AirPlayXPCHelper,AirPlayUIAgent,sharingd,rapportd,ControlCenter,wifip2pd,Weather,WeatherWidget,AppleIDSettings,followupd,FollowUpUI,cdpd,cloudd,accountsd"
    " gpu-owned-coherent=1 gpu-bundle-system=1 disable-watchdogd=1 offline-legacy-cpu-present=1 platform-sleep=1 cpufreq-bright-save=1 cpufreq-panel-off-park=2 gop-timed-present=1 kernel_stack_pages=2"
    " armcpu-psci-idle=2 native-ufs-ah8=20 wifi-sleep-off=1 disp-standby=2 gpu-ifpc=1 vsync-fixed=0 power-mode=1"
#endif
    ;
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
static const char macos_disabled_jobs[] __attribute__((section("__DATA_CONST,__const"))) =
 "com.apple.ReportMemoryException,com.apple.photoanalysisd,com.apple.mediaanalysisd,"
 "com.apple.siriinferenced,com.apple.siriknowledged,com.apple.siriactionsd,com.apple.modelcatalogd,"
 "com.apple.analyticsd,com.apple.osanalyticshelper,com.apple.SubmitDiagInfo,"
 "com.apple.spindump,com.apple.tailspind";
#endif
static char policy[16384],existing[8192],updates[8192],jobs[200],enable_jobs[200];
volatile int sheng_watchdog_policy_status=-1;

// setup=1 or data-reset=2 (the install entry's "show Hello" choice): remove Setup's completion flags once, so this boot shows the Hello page.
// iPadOS writes them again when Setup finishes, so later boots do not show it. Absent files are fine.
static int sheng_boot_setup_reset(proc_t p,uint64_t scratch) {
 static const char *const files[]={
  "/private/var/mobile/Library/Preferences/com.apple.purplebuddy.plist",
  "/private/var/mobile/Library/Preferences/com.apple.purplebuddy.notbackedup.plist"};
 for(unsigned i=0;i<sizeof(files)/sizeof(files[0]);++i) {
  int32_t result=0;
  int error=copyout(files[i],scratch,strlen(files[i])+1);
  if(error)return error;
  struct unlink_args rm={.path=scratch};
  error=unlink(p,&rm,&result);
  if(error && error!=ENOENT)return error;
 }
 return 0;
}

// Append one label with its launchd disabled state and advance past the comma.
static int append_job_state(const char **cursor,int disabled) {
 const char *c=*cursor,*e=c;while(*e && *e!=',')++e;
 if(e>c) {
  if(strlcat(updates,"<key>",sizeof(updates))>=sizeof(updates))return EINVAL;
  size_t at=strlen(updates);if(at+(size_t)(e-c)+1>=sizeof(updates))return EINVAL;
  memcpy(updates+at,c,(size_t)(e-c));updates[at+(size_t)(e-c)]=0;
  if(strlcat(updates,disabled?"</key><true/>":"</key><false/>",sizeof(updates))>=sizeof(updates))return EINVAL;
 }
 *cursor=*e?e+1:e;return 0;
}

static int append_job(const char **cursor) {return append_job_state(cursor,1);}

static int job_in_list(const char *list,const char *start,size_t len) {
 for(const char *p=list;*p;) {
  const char *q=p;while(*q && *q!=',')++q;
  if((size_t)(q-p)==len && !memcmp(p,start,len))return 1;
  p=*q?q+1:q;
 }
 return 0;
}

static char *sheng_find_substr(const char *s,const char *needle) {
 size_t n=strlen(needle);
 if(!n)return (char *)s;
 for(;*s;++s) {
  size_t i=0;
  while(i<n && s[i] && s[i]==needle[i])++i;
  if(i==n)return (char *)s;
 }
 return NULL;
}

// Merge one required <key>label</key><true|false/> pair into an existing XML
// plist: replace the value of an existing key in place, or insert the pair
// before the root </dict>. Every other entry is left exactly as it was.
static int merge_job_state(char *out,size_t cap,const char *label,size_t label_len,int disabled) {
 if(label_len+12>256)return EINVAL;
 char needle[256];
 memcpy(needle,"<key>",5);
 memcpy(needle+5,label,label_len);
 memcpy(needle+5+label_len,"</key>",7);
 size_t needle_len=11+label_len;
 const char *want=disabled?"<true/>":"<false/>";
 size_t want_len=disabled?7:8;
 int found=0;
 char *p=out;
 while((p=sheng_find_substr(p,needle))) {
  char *v=p+needle_len;
  while(*v==' '||*v=='\t'||*v=='\r'||*v=='\n')++v;
  int current;size_t current_len;
  if(!strncmp(v,"<true/>",7)){current=1;current_len=7;}
  else if(!strncmp(v,"<false/>",8)){current=0;current_len=8;}
  else return EINVAL;
  found=1;
  if(current!=disabled) {
   size_t out_len=strlen(out);
   size_t delta=want_len>current_len?want_len-current_len:0;
   if(out_len+delta+1>cap)return ENOSPC;
   if(current_len!=want_len)memmove(v+want_len,v+current_len,out_len-(size_t)(v-out)-current_len+1);
   memcpy(v,want,want_len);
  }
  p=v+want_len;
 }
 if(found)return 0;
 char *end=NULL;
 for(char *q=out;(q=sheng_find_substr(q,"</dict>"))!=NULL;++q)end=q;
 if(!end)return EINVAL;
 size_t out_len=strlen(out);
 if(out_len+needle_len+want_len+1>cap)return ENOSPC;
 memmove(end+needle_len+want_len,end,out_len-(size_t)(end-out)+1);
 memcpy(end,needle,needle_len);
 memcpy(end+needle_len,want,want_len);
 return 0;
}

static int merge_updates(char *out,size_t cap) {
 const char *u=updates;
 while(*u) {
  if(strncmp(u,"<key>",5))return EINVAL;
  const char *label=u+5;
  const char *end=sheng_find_substr(label,"</key>");
  if(!end)return EINVAL;
  size_t label_len=(size_t)(end-label);
  const char *value=end+6;
  int disabled,error;size_t value_len;
  if(!strncmp(value,"<true/>",7)){disabled=1;value_len=7;}
  else if(!strncmp(value,"<false/>",8)){disabled=0;value_len=8;}
  else return EINVAL;
  if((error=merge_job_state(out,cap,label,label_len,disabled)))return error;
  u=value+value_len;
 }
 return 0;
}

int sheng_boot_watchdog_policy(void *process, uint64_t scratch) {
#ifdef KERNEL
 extern void sheng_wait_display_ready(uint32_t timeout_ms) __attribute__((weak_import));
 if (&sheng_wait_display_ready) sheng_wait_display_ready(3000u);
#endif
 proc_t p=process;
 int enabled=0,error=0,fd=-1,read_fd=-1;int32_t result=0;
 PE_parse_boot_argn("disable-watchdogd",&enabled,sizeof(enabled));
 if(!PE_parse_boot_argn("disable-jobs",jobs,sizeof(jobs)))jobs[0]=0;jobs[sizeof(jobs)-1]=0;
 if(!PE_parse_boot_argn("enable-jobs",enable_jobs,sizeof(enable_jobs)))enable_jobs[0]=0;enable_jobs[sizeof(enable_jobs)-1]=0;
 int lite=0;PE_parse_boot_argn("lite",&lite,sizeof(lite));if(lite!=1 && lite!=2)lite=0;
 if(enabled!=1)enabled=0;
 for(const char *c=enable_jobs;*c;++c)if(!((*c>='a'&&*c<='z')||(*c>='A'&&*c<='Z')||(*c>='0'&&*c<='9')||*c=='.'||*c=='-'||*c==','))return EINVAL;
 for(const char *c=jobs;*c;++c)if(!((*c>='a'&&*c<='z')||(*c>='A'&&*c<='Z')||(*c>='0'&&*c<='9')||*c=='.'||*c=='-'||*c==','))return EINVAL;
 int setup=0,reset=0;
 PE_parse_boot_argn("setup",&setup,sizeof(setup));
 PE_parse_boot_argn("data-reset",&reset,sizeof(reset));   // 2 = erase Data and show the Hello page; 1 = erase Data, Setup stays skipped
 if(reset==2)setup=1;
 if(setup==1 && (error=sheng_boot_setup_reset(p,scratch))) {
  sheng_watchdog_policy_status=error;
  printf("sheng setup flags reset failed: %d\n",error);
  return error;
 }
 if(setup==1)printf("sheng setup flags reset: Hello page on this boot\n");
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
 const int has_macos_defaults=1;
#else
 const int has_macos_defaults=0;
#endif
 if(!enabled && !jobs[0] && !enable_jobs[0] && !lite && !has_macos_defaults)return 0;
 updates[0]=0;
 if(enabled && strlcat(updates,policy_watchdogd,sizeof(updates))>=sizeof(updates))return EINVAL;
 if(lite)for(const char *c=lite_jobs;*c;) {if((error=append_job(&c)))return error;}
 if(lite==2) {
  const char *icon_agent="com.apple.iconservices.iconservicesagent";
  if((error=append_job(&icon_agent)))return error;
 }
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
 for(const char *c=macos_disabled_jobs;*c;) {
  const char *e=c;while(*e && *e!=',')++e;
  if(e>c && (job_in_list(jobs,c,(size_t)(e-c)) || job_in_list(enable_jobs,c,(size_t)(e-c)))) {c=*e?e+1:e;continue;}
  if((error=append_job(&c)))return error;
 }
#endif
 for(const char *c=jobs;*c;) {
  const char *e=c;while(*e && *e!=',')++e;
  if(e>c && job_in_list(enable_jobs,c,(size_t)(e-c))) {c=*e?e+1:e;continue;}
  if((error=append_job(&c)))return error;
 }
 for(const char *c=enable_jobs;*c;) {if((error=append_job_state(&c,0)))return error;}
 const char *directory="/private/var/db/com.apple.xpc.launchd";
 const char *path="/private/var/db/com.apple.xpc.launchd/disabled.plist";
 const char *temp_path="/private/var/db/com.apple.xpc.launchd/disabled.plist.policy.tmp";
 if((error=copyout(directory,scratch,strlen(directory)+1)))goto done;
 struct mkdir_args md={.path=scratch,.mode=0755};
 error=POLICY_CALL("launch policy mkdir", mkdir(p,&md,&result));
 if(error && error!=EEXIST)goto done;
 if((error=copyout(path,scratch,strlen(path)+1)))goto done;
 // Read the previous file first: with persistent Data its entries are owned by launchd and the system settings.
 int have_existing=0;
 struct open_args ro={.path=scratch,.flags=O_RDONLY|O_NOFOLLOW,.mode=0};
 error=POLICY_CALL("launch policy read open", open(p,&ro,&result));
 if(error==ENOENT)error=0;
 else if(error)goto done;
 else {
  read_fd=result;
  struct fstat64_args rsa={.fd=read_fd,.ub=scratch+0x800};struct stat64 rst={0};
  if((error=POLICY_CALL("launch policy read stat", sys_fstat64(p,&rsa,&result))) || (error=copyin(rsa.ub,&rst,sizeof(rst))))goto done;
  if((uint64_t)rst.st_size>=sizeof(existing)){error=ENOSPC;goto done;}
  if(rst.st_uid!=0 || rst.st_gid!=0 || !S_ISREG(rst.st_mode) || (rst.st_mode&0777)!=0644 || rst.st_size<0){error=EINVAL;goto done;}
  size_t have=0;
  if(rst.st_size>0) {
   while(have<(size_t)rst.st_size) {
    size_t left=(size_t)rst.st_size-have;
    size_t piece=left<0x1f0?left:0x1f0;
    struct read_args rd={.fd=read_fd,.cbuf=scratch+0x200,.nbyte=piece};
    user_ssize_t got=0;
    if((error=POLICY_CALL("launch policy read", read(p,&rd,&got))))goto done;
    if(got<=0 || (size_t)got>piece || copyin(scratch+0x200,existing+have,(size_t)got)){error=EIO;goto done;}
    have+=(size_t)got;
   }
   have_existing=1;
  }
  existing[have]=0;
  struct close_args rcl={.fd=read_fd};error=POLICY_CALL("launch policy read close", sys_close(p,&rcl,&result));
  read_fd=-1;
  if(error)goto done;
  if(have_existing && strlen(existing)!=have){error=EINVAL;goto done;}
 }
 // Only merge the keys this policy requires; leave every existing override untouched.
 if(have_existing) {
  memcpy(policy,existing,strlen(existing)+1);
  if((error=merge_updates(policy,sizeof(policy))))goto done;
 } else {
  policy[0]=0;
  if(strlcat(policy,policy_head,sizeof(policy))>=sizeof(policy) || strlcat(policy,updates,sizeof(policy))>=sizeof(policy) || strlcat(policy,policy_tail,sizeof(policy))>=sizeof(policy)){error=ENOSPC;goto done;}
 }
 // Write the merged file to a temporary file and rename it into place, so a partial write cannot destroy the old file.
 if((error=copyout(temp_path,scratch,strlen(temp_path)+1)))goto done;
 struct open_args op={.path=scratch,.flags=O_WRONLY|O_CREAT|O_TRUNC|O_NOFOLLOW,.mode=0644};
 if((error=POLICY_CALL("launch policy open", open(p,&op,&result))))goto done;
 fd=result;
 // The scratch page keeps the cache-mount environment slots at +0x400, so the policy goes out in pieces through +0x200.
 for(size_t sent=0,total=strlen(policy);sent<total;) {
  size_t piece=total-sent<0x1f0?total-sent:0x1f0;
  if((error=copyout(policy+sent,scratch+0x200,piece)))goto done;
  struct write_args wr={.fd=fd,.cbuf=scratch+0x200,.nbyte=piece};
  user_ssize_t written=0;
  if((error=POLICY_CALL("launch policy write", write(p,&wr,&written))))goto done;
  if(written!=(user_ssize_t)piece){error=EIO;goto done;}
  sent+=piece;
 }
 struct fchown_args owner={.fd=fd,.uid=0,.gid=0};
 if((error=POLICY_CALL("launch policy chown", fchown(p,&owner,&result))))goto done;
 struct fchmod_args mode={.fd=fd,.mode=0644};
 if((error=POLICY_CALL("launch policy chmod", fchmod(p,&mode,&result))))goto done;
 struct fsync_args sync={.fd=fd};
 if((error=POLICY_CALL("launch policy fsync", fsync(p,&sync,&result))))goto done;
 // Preserve the cache-mount environment slots at +0x400, +0x500, +0x600.
 struct fstat64_args sa={.fd=fd,.ub=scratch+0x800};struct stat64 st={0};
 if((error=POLICY_CALL("launch policy stat", sys_fstat64(p,&sa,&result))) || (error=copyin(sa.ub,&st,sizeof(st))))goto done;
 if(st.st_uid!=0 || st.st_gid!=0 || !S_ISREG(st.st_mode) || (st.st_mode&0777)!=0644 || st.st_size!=(off_t)(strlen(policy)))error=EINVAL;
 if(error)goto done;
 {struct close_args cl={.fd=fd};error=POLICY_CALL("launch policy close", sys_close(p,&cl,&result));fd=-1;if(error)goto done;}
 if((error=copyout(path,scratch+0x100,strlen(path)+1)) || (error=copyout(temp_path,scratch+0x200,strlen(temp_path)+1)))goto done;
 struct rename_args rn={.from=scratch+0x200,.to=scratch+0x100};
 error=POLICY_CALL("launch policy rename", rename(p,&rn,&result));
 done:
 if(read_fd>=0){struct close_args rcl={.fd=read_fd};int e=POLICY_CALL("launch policy read close", sys_close(p,&rcl,&result));if(!error)error=e;}
 if(fd>=0){struct close_args cl={.fd=fd};int e=POLICY_CALL("launch policy close", sys_close(p,&cl,&result));if(!error)error=e;}
 // A real empty migration marker selects the qualified modern override loader.
 if(!error) {
  const char *marker="/private/var/db/com.apple.xpc.launchd/disabled.migrated";
  error=copyout(marker,scratch,strlen(marker)+1);
  if(!error) {
   struct open_args mark={.path=scratch,.flags=O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW,.mode=0644};
   error=POLICY_CALL("launch policy marker open", open(p,&mark,&result));
   if(!error){struct close_args cl={.fd=result};error=POLICY_CALL("launch policy close", sys_close(p,&cl,&result));}
   else if(error==EEXIST)error=0;
  }
 }
 sheng_watchdog_policy_status=error;
 if(lite==2 && !error)printf("sheng launch policy: disabled com.apple.iconservices.iconservicesagent\n");
 printf("sheng bring-up watchdogd launch policy: %d (hardware watchdog not implemented)\n",error);
 return error;
}
