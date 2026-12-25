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
#include "LaunchdJobLists.h"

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
// background as a flat gradient with zero clouds or particles. The kernel compares each name with proc_best_name and
// keeps 255 bytes of the list; a name with a space (the "AirPlay Receiver" app) cannot be listed, as the boot arguments
// are split at spaces.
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
    " timebase-user=1 cs-lazy=1 keyboard-lone=1 armcpu-edge=1 boot-payload-release=1 thermal=1 thermal-ms=100 thermal-level=1 cpufreq-boost=1 board-clock=7 gpu-pool=0 acm_fastsim=1 exec-env=iconservicesagent:CI_ENABLE_MPS=0 vmm-hide=adid,fairplayd,fairplaydeviceidentityd,akd,corebrightnessd,apsd,identityservicesd,imagent,AirPlayXPCHelper,AirPlayUIAgent,sharingd,rapportd,ControlCenter,wifip2pd,Weather,WeatherWidget"
    " gpu-owned-coherent=1 gpu-bundle-system=1 disable-watchdogd=1 offline-legacy-cpu-present=1 platform-sleep=1 gop-timed-present=1 kernel_stack_pages=2"
#endif
    ;
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
static const char macos_disabled_jobs[] __attribute__((section("__DATA_CONST,__const"))) =
 "com.apple.ReportMemoryException";
#endif
static char policy[6144],jobs[200],enable_jobs[200];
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
  if(strlcat(policy,"<key>",sizeof(policy))>=sizeof(policy))return EINVAL;
  size_t at=strlen(policy);if(at+(size_t)(e-c)+1>=sizeof(policy))return EINVAL;
  memcpy(policy+at,c,(size_t)(e-c));policy[at+(size_t)(e-c)]=0;
  if(strlcat(policy,disabled?"</key><true/>":"</key><false/>",sizeof(policy))>=sizeof(policy))return EINVAL;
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

static int labels_valid(const char *labels) {
 for(const char *c=labels;*c;++c)if(!((*c>='a'&&*c<='z')||(*c>='A'&&*c<='Z')||(*c>='0'&&*c<='9')||*c=='.'||*c=='-'||*c==','))return 0;
 return 1;
}

// Replace a root-owned file of launchd's database. Symlinks are refused (O_NOFOLLOW) and the fstat check insists on a root-owned regular
// file. The scratch page keeps the cache-mount environment slots at +0x400, +0x500 and +0x600, so the text goes out in pieces through
// the 0x200 bytes at +0x200.
static int policy_write_file(proc_t p,uint64_t scratch,const char *path,const char *text,int mode_bits) {
 int fd=-1;int32_t result=0;
 int error=copyout(path,scratch,strlen(path)+1);
 if(error)return error;
 struct open_args op={.path=scratch,.flags=O_WRONLY|O_CREAT|O_TRUNC|O_NOFOLLOW,.mode=mode_bits};
 if((error=POLICY_CALL("launch policy open", open(p,&op,&result))))return error;
 fd=result;
 for(size_t sent=0,total=strlen(text);sent<total;) {
  size_t piece=total-sent<0x1f0?total-sent:0x1f0;
  if((error=copyout(text+sent,scratch+0x200,piece)))goto done;
  struct write_args wr={.fd=fd,.cbuf=scratch+0x200,.nbyte=piece};
  user_ssize_t written=0;
  if((error=POLICY_CALL("launch policy write", write(p,&wr,&written))))goto done;
  if(written!=(user_ssize_t)piece){error=EIO;goto done;}
  sent+=piece;
 }
 struct fchown_args owner={.fd=fd,.uid=0,.gid=0};
 if((error=POLICY_CALL("launch policy chown", fchown(p,&owner,&result))))goto done;
 struct fchmod_args mode={.fd=fd,.mode=mode_bits};
 if((error=POLICY_CALL("launch policy chmod", fchmod(p,&mode,&result))))goto done;
 struct fsync_args sync={.fd=fd};
 if((error=POLICY_CALL("launch policy fsync", fsync(p,&sync,&result))))goto done;
 struct fstat64_args sa={.fd=fd,.ub=scratch+0x800};struct stat64 st={0};
 if((error=POLICY_CALL("launch policy stat", sys_fstat64(p,&sa,&result))) || (error=copyin(sa.ub,&st,sizeof(st))))goto done;
 if(st.st_uid!=0 || st.st_gid!=0 || !S_ISREG(st.st_mode) || (st.st_mode&0777)!=mode_bits || st.st_size!=(off_t)(strlen(text)))error=EINVAL;
 done:;
 struct close_args cl={.fd=fd};int e=POLICY_CALL("launch policy close", sys_close(p,&cl,&result));
 return error?error:e;
}

#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
// With System Integrity Protection on, launchd ignores the disabled state of Apple's own jobs and deletes it from its files, unless
// RemovableServices in launchd_list names the job. So disable-jobs, and `launchctl disable` for a user's agents, had no effect on them.
// launchd therefore gets a copy of that list with the labels of disable-jobs and disable-agents added; every other process, and every
// other protection, keeps Apple's. SIP with CSR_ALLOW_UNRESTRICTED_FS would do it too, but it unprotects the whole system volume.
// disable-agents=<label>[,...] also writes each label into the users' files, where `launchctl enable gui/<uid>/<label>` still wins;
// disable-agents=0 drops a built-in list. launchd-removable=0 leaves launchd with Apple's list.
static const char launchd_list[] __attribute__((section("__DATA_CONST,__const"))) = "/System/Library/Sandbox/com.apple.xpc.launchd.rootless.plist";
static const char launchd_view[] __attribute__((section("__DATA_CONST,__const"))) = "/private/var/db/com.apple.xpc.launchd/removable.plist";
static char agent_jobs[256],launchd_text[16384];
static int launchd_view_pending;
volatile int sheng_launchd_view_status=-1,sheng_launchd_view_served,sheng_launchd_view_labels,sheng_launchd_user_files;

static int policy_read_file(proc_t p,uint64_t scratch,const char *path,char *text,size_t capacity) {
 int32_t result=0;size_t length=0;
 int error=copyout(path,scratch,strlen(path)+1);
 if(error)return error;
 struct open_args op={.path=scratch,.flags=O_RDONLY|O_NOFOLLOW};
 if((error=open(p,&op,&result)))return error;
 const int fd=result;
 for(;;) {
  struct read_args rd={.fd=fd,.cbuf=scratch+0x200,.nbyte=0x200};
  user_ssize_t got=0;
  if((error=read(p,&rd,&got)) || got<=0)break;
  if(length+(size_t)got>=capacity){error=EFBIG;break;}
  if((error=copyin(rd.cbuf,text+length,(size_t)got)))break;
  length+=(size_t)got;
 }
 struct close_args cl={.fd=fd};const int e=sys_close(p,&cl,&result);
 if(!error)error=e;
 text[error?0:length]=0;
 return !error && strlen(text)!=length?EINVAL:error;
}

static void launchd_user_lists(proc_t p,uint64_t scratch) {
 for(unsigned uid=501;uid<=516;++uid) {
  char path[80];
  snprintf(path,sizeof(path),"/private/var/db/com.apple.xpc.launchd/disabled.%u.plist",uid);
  int error=policy_read_file(p,scratch,path,launchd_text,sizeof(launchd_text));
  if(error==ENOENT) {
   if(uid!=501)continue;
   strlcpy(launchd_text,policy_head,sizeof(launchd_text));
   strlcat(launchd_text,policy_tail,sizeof(launchd_text));
   error=0;
  }
  const int added=error?-1:launchd_job_list_add(launchd_text,sizeof(launchd_text),NULL,agent_jobs);
  if(added>0)error=policy_write_file(p,scratch,path,launchd_text,0644);
  if(!error && added>=0)++sheng_launchd_user_files;
  printf("sheng launchd list: uid %u added %d error %d\n",uid,added,error);
 }
}

// Never fatal: without the view launchd opens Apple's list.
static void launchd_lists_prepare(proc_t p,uint64_t scratch) {
 int wanted=1,added=0,error;
 launchd_view_pending=0;
 sheng_launchd_view_labels=sheng_launchd_user_files=0;
 PE_parse_boot_argn("launchd-removable",&wanted,sizeof(wanted));
 if(!wanted)return;
 if(!PE_parse_boot_argn("disable-agents",agent_jobs,sizeof(agent_jobs)))agent_jobs[0]=0;
 agent_jobs[sizeof(agent_jobs)-1]=0;
 if(!strcmp(agent_jobs,"0"))agent_jobs[0]=0;
 error=labels_valid(agent_jobs)?policy_read_file(p,scratch,launchd_list,launchd_text,sizeof(launchd_text)):EINVAL;
 const char *const lists[]={macos_disabled_jobs,jobs,agent_jobs};
 for(unsigned i=0;!error && i<sizeof(lists)/sizeof(lists[0]);++i) {
  const int more=launchd_job_list_add(launchd_text,sizeof(launchd_text),"<key>RemovableServices</key>",lists[i]);
  if(more<0)error=more==-1?EINVAL:EFBIG;
  added+=more;
 }
 if(!error)error=policy_write_file(p,scratch,launchd_view,launchd_text,0600);
 sheng_launchd_view_status=error;
 printf("sheng launchd list: view %d, %d labels added\n",error,added);
 if(error)return;
 sheng_launchd_view_labels=added;
 if(agent_jobs[0])launchd_user_lists(p,scratch);
 __atomic_store_n(&launchd_view_pending,1,__ATOMIC_RELEASE);
}

// The path to open in place of launchd_list, or NULL. Given once, at launchd's start: root could change the file later in the boot.
const char *sheng_launchd_open_view(uint64_t user_path) {
 char path[sizeof(launchd_list)];size_t length=0;
 if(!__atomic_load_n(&launchd_view_pending,__ATOMIC_ACQUIRE))return NULL;
 if(copyinstr(user_path,path,sizeof(path),&length) || strcmp(path,launchd_list))return NULL;
 if(!__atomic_exchange_n(&launchd_view_pending,0,__ATOMIC_ACQ_REL))return NULL;
 ++sheng_launchd_view_served;
 return launchd_view;
}
#endif

int sheng_boot_watchdog_policy(void *process, uint64_t scratch) {
#ifdef KERNEL
 extern void sheng_wait_display_ready(uint32_t timeout_ms) __attribute__((weak_import));
 if (&sheng_wait_display_ready) sheng_wait_display_ready(3000u);
#endif
 proc_t p=process;
 int enabled=0,error=0;int32_t result=0;
 PE_parse_boot_argn("disable-watchdogd",&enabled,sizeof(enabled));
 if(!PE_parse_boot_argn("disable-jobs",jobs,sizeof(jobs)))jobs[0]=0;jobs[sizeof(jobs)-1]=0;
 if(!PE_parse_boot_argn("enable-jobs",enable_jobs,sizeof(enable_jobs)))enable_jobs[0]=0;enable_jobs[sizeof(enable_jobs)-1]=0;
 int lite=0;PE_parse_boot_argn("lite",&lite,sizeof(lite));if(lite!=1 && lite!=2)lite=0;
 if(enabled!=1)enabled=0;
 if(!labels_valid(enable_jobs))return EINVAL;
 if(!labels_valid(jobs))return EINVAL;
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
 policy[0]=0;if(strlcat(policy,policy_head,sizeof(policy))>=sizeof(policy))return EINVAL;
 if(enabled && strlcat(policy,policy_watchdogd,sizeof(policy))>=sizeof(policy))return EINVAL;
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
 if(strlcat(policy,policy_tail,sizeof(policy))>=sizeof(policy))return EINVAL;
 const char *directory="/private/var/db/com.apple.xpc.launchd";
 const char *path="/private/var/db/com.apple.xpc.launchd/disabled.plist";
 if((error=copyout(directory,scratch,strlen(directory)+1)))goto done;
 struct mkdir_args md={.path=scratch,.mode=0755};
 error=POLICY_CALL("launch policy mkdir", mkdir(p,&md,&result));
 if(error && error!=EEXIST)goto done;
 // With persistent Data the previous boot's file is there: this policy is rewritten in place on every boot (it must follow the
 // boot arguments).
 error=policy_write_file(p,scratch,path,policy,0644);
 done:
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
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
 if(!error)launchd_lists_prepare(p,scratch);
#endif
 sheng_watchdog_policy_status=error;
 if(lite==2 && !error)printf("sheng launch policy: disabled com.apple.iconservices.iconservicesagent\n");
 printf("sheng bring-up watchdogd launch policy: %d (hardware watchdog not implemented)\n",error);
 return error;
}
