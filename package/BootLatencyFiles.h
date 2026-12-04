/* SPDX-License-Identifier: MIT */
#ifndef BOOT_LATENCY_FILES_H
#define BOOT_LATENCY_FILES_H
#include <string.h>
#ifdef _KERNEL_BUILD
#define BL_DC_STR __attribute__((section("__DATA_CONST,__const")))
#else
#define BL_DC_STR
#endif
static inline int bl_latency_contains(const char *text,size_t size,const char *term) {
 size_t length=strlen(term);
 for(size_t at=0;at+length<=size;++at)if(!memcmp(text+at,term,length))return 1;
 return 0;
}
static const char bl_crash_proc_buf[][28] BL_DC_STR = {
 "STExtractionService","dasd","WidgetRenderer","FitnessWidget","CalendarWidget",
 "WindowServer","Finder","loginwindow","System Settings","WallpaperAgent","WallpaperVideoExtension",
 "WallpaperDynamicExtension","VTDecoderXPCService","iconservicesagent","iconservicesd","icon-probe","Aerials",
 "Google Chrome","Obs5Bench","java","NmShaderCachePrecompile"
};
enum {BlCrashProcessCount=sizeof bl_crash_proc_buf/sizeof bl_crash_proc_buf[0]};
static inline int bl_crash_process(const char *path) {
 const char *name=path;for(const char *at=path;*at;++at)if(*at=='/')name=at+1;
 for(unsigned i=0;i<BlCrashProcessCount;++i) {
  size_t n=strlen(bl_crash_proc_buf[i]);
  if(!strncmp(name,bl_crash_proc_buf[i],n) && (name[n]=='-' || name[n]=='_' || !strncmp(name+n,"Extension-",10)))return (int)i;
 }
 return -1;
}
static const char bl_lat_p0[] BL_DC_STR = "/private/var/mobile/Library/Caches/com.apple.backboardd/m2v/frames.trace";
static const char bl_lat_p1[] BL_DC_STR = "/private/var/root/Library/Caches/com.apple.backboardd/m2v/frames.trace";
static const char bl_lat_p2[] BL_DC_STR = "/private/var/tmp/NativeAdrenoMetal.trace/frames.trace";
static const char bl_lat_p3[] BL_DC_STR = "/Library/Logs/CrashReporter/";
static const char bl_lat_p4[] BL_DC_STR = "/Library/Logs/DiagnosticReports/";
static inline int bl_latency_file(const char *path) {
 return !strcmp(path,bl_lat_p0) || !strcmp(path,bl_lat_p1) || !strcmp(path,bl_lat_p2) ||
        ((bl_latency_contains(path,strlen(path),bl_lat_p3) ||
          bl_latency_contains(path,strlen(path),bl_lat_p4)) && bl_crash_process(path)>=0);
}
static const char bl_phase1_paths[][68] BL_DC_STR = {
 "/private/var/tmp/NativeAdrenoMetal.trace/phase1.ring",
 "/private/var/tmp/NativeAdrenoMetal.cache/phase1.ring",
 "/private/var/tmp/NativeAdrenoMetal.trace/phase1.ws.corr.bin",
 "/private/var/tmp/NativeAdrenoMetal.cache/phase1.ws.corr.bin",
 "/Users/Shared/unixnu-test/obs5/phase1.obs5.ring",
 "/Users/Shared/unixnu-test/obs5/phase1.obs5.corr.bin",
 "/Users/Shared/unixnu-test/obs5/obs5-scenes.jsonl",
 "/Users/Shared/unixnu-test/graphics-events.log",
 "/private/var/tmp/NativeAdrenoMetal.trace/phase1.ws.corr.drag.bin",
 "/private/var/tmp/NativeAdrenoMetal.cache/phase1.ws.corr.drag.bin",
 "/private/var/tmp/NativeAdrenoMetal.trace/phase1.ws.corr.cc.bin",
 "/private/var/tmp/NativeAdrenoMetal.cache/phase1.ws.corr.cc.bin",
 "/private/var/tmp/NativeAdrenoMetal.trace/phase1.ws.im.json",
 "/private/var/tmp/NativeAdrenoMetal.cache/phase1.ws.im.json",
 "/private/var/tmp/NativeAdrenoMetal.trace/pipelines-ws.log",
 "/private/var/tmp/NativeAdrenoMetal.cache/pipelines-ws.log",
 "/Users/Shared/unixnu-test/obs5/pipelines-obs5.log",
 "/private/var/tmp/NativeAdrenoMetal.trace/phase1.ws.pf.json",
 "/private/var/tmp/NativeAdrenoMetal.cache/phase1.ws.pf.json",
 "/Users/Shared/unixnu-test/obs5/phase1.obs5.pf.json",
 "/private/var/tmp/NativeAdrenoMetal.trace/phase1.ws.cpuprof.json",
 "/private/var/tmp/NativeAdrenoMetal.cache/phase1.ws.cpuprof.json",
 "/Users/Shared/unixnu-test/obs5/phase1.obs5.cpuprof.json",
 "/Users/Shared/unixnu-test/obs5/phase1.obs5.im.json",
 "/Users/Shared/unixnu-test/nativemetal-oslog.log",
 "/Users/Shared/unixnu-test/chrome-gpu.log",
 "/Users/Shared/unixnu-test/nm-shader-precompile.json"
};
static const char bl_session_prefix[] BL_DC_STR = "/Users/Shared/unixnu-test/";
static inline unsigned bl_phase1_limit(const char *path) {
 if(!strcmp(path,bl_phase1_paths[0]) || !strcmp(path,bl_phase1_paths[1]) || !strcmp(path,bl_phase1_paths[4]))
  return 128*4096;
 if(!strcmp(path,bl_phase1_paths[2]) || !strcmp(path,bl_phase1_paths[3]) || !strcmp(path,bl_phase1_paths[5]) ||
    !strcmp(path,bl_phase1_paths[8]) || !strcmp(path,bl_phase1_paths[9]) ||
    !strcmp(path,bl_phase1_paths[10]) || !strcmp(path,bl_phase1_paths[11]))
  return 400*1024;
 if(!strcmp(path,bl_phase1_paths[6]) || !strcmp(path,bl_phase1_paths[7]) || !strcmp(path,bl_phase1_paths[24]) ||
    !strcmp(path,bl_phase1_paths[25]) || !strcmp(path,bl_phase1_paths[26]))
  return 256*1024;
 if(!strcmp(path,bl_phase1_paths[12]) || !strcmp(path,bl_phase1_paths[13]) ||
    !strcmp(path,bl_phase1_paths[17]) || !strcmp(path,bl_phase1_paths[18]) ||
    !strcmp(path,bl_phase1_paths[19]) || !strcmp(path,bl_phase1_paths[20]) ||
    !strcmp(path,bl_phase1_paths[21]) || !strcmp(path,bl_phase1_paths[22]) ||
    !strcmp(path,bl_phase1_paths[23]))
  return 128*1024;
 if(!strcmp(path,bl_phase1_paths[14]) || !strcmp(path,bl_phase1_paths[15]))
  return 1024*1024;
 if(!strcmp(path,bl_phase1_paths[16]))
  return 512*1024;
 return 0;
}
static inline int bl_phase1_path(const char *path) {
 return bl_phase1_limit(path) != 0;
}
static inline int bl_phase1_uid_ok(const char *path, unsigned uid) {
 if(!strncmp(path,bl_session_prefix,sizeof bl_session_prefix - 1))
  return uid==0 || uid==88 || uid>=500;
 return uid==0 || uid==88;
}
static inline unsigned bl_macos_file_limit(const char *path) {
 static const char cache[] BL_DC_STR = "/private/var/tmp/NativeAdrenoMetal.cache/";
 static const char prime[][16] BL_DC_STR = {"prime.log","prime-done","prime-fn2","prime-refused2","prime-bad","prime-current"};
 static const char cache_n[][20] BL_DC_STR = {"timing.log","runtime-policy.log","prime-resume"};
 static const char sess_n[][32] BL_DC_STR = {
  "daemon.log","agent.log","graphics-events.log","graphics-events-previous.log",
  "graphics-state.log","video-probe.log","previous-video-probe.log","icon-probe.log",
  "previous-icon-probe.log","icons.png","previous-icons.png","desktop-180.png","desktop-270.png",
  "nativemetal-oslog.log","chrome-gpu.log","nm-shader-precompile.json"
 };
 if(!strncmp(path,cache,sizeof cache-1)) {
  const char *name=path+sizeof cache-1;
  if(!strcmp(name,cache_n[0]))return 512*1024;
  if(!strcmp(name,cache_n[1]))return 256*1024;
  if(!strcmp(name,cache_n[2]))return 1024;
  if(!strncmp(name,"emit-fail-",10))return 256*1024;
  for(unsigned i=0;i<sizeof prime/sizeof prime[0];++i)if(!strcmp(name,prime[i]))return i==2?4*1024*1024:512*1024;
 }
 if(!strncmp(path,bl_session_prefix,sizeof bl_session_prefix-1)) {
  const char *name=path+sizeof bl_session_prefix-1;
  if(!strcmp(name,sess_n[0]) || !strcmp(name,sess_n[1]))return 256*1024;
  if(!strcmp(name,sess_n[2]) || !strcmp(name,sess_n[3]))return 2*1024*1024;
  if(!strcmp(name,sess_n[4]))return 512*1024;
  if(!strcmp(name,sess_n[5]) || !strcmp(name,sess_n[6]))return 128*1024;
  if(!strcmp(name,sess_n[7]) || !strcmp(name,sess_n[8]))return 256*1024;
  if(!strcmp(name,sess_n[9]) || !strcmp(name,sess_n[10]))return 2*1024*1024;
  if(!strcmp(name,sess_n[11]) || !strcmp(name,sess_n[12]))return 2*1024*1024;
  if(!strcmp(name,sess_n[13]) || !strcmp(name,sess_n[14]) || !strcmp(name,sess_n[15]))return 256*1024;
 }
 return 0;
}
static inline int bl_latency_message(const char *line,size_t size) {
 static const char terms[][24] BL_DC_STR = {"panic","EXC_","memorystatus:","watermark","STExtractionService",
  "dasd","WidgetRenderer","FitnessWidget","CalendarWidget","GPU fault","GPU hang","PAC exception",
  "WindowServer","loginwindow","NativeAdrenoMetal","memory outside","swap file","vm: Demand swap","unixnu-exit:"};
 for(unsigned i=0;i<sizeof terms/sizeof terms[0];++i) {
  if(bl_latency_contains(line,size,terms[i]))return 1;
 }
 return 0;
}
static inline unsigned bl_latency_messages(char *text,unsigned bytes) {
 unsigned out=0;
 for(unsigned at=0;at<bytes;) {
  unsigned end=at;while(end<bytes && text[end]!='\n')++end;
  unsigned size=end-at+(end<bytes);
  if(bl_latency_message(text+at,size)){memmove(text+out,text+at,size);out+=size;}
  at+=size;
 }
 return out;
}
#endif
