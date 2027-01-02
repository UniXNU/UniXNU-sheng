// Host-only regression tests. No block-device access.
#include <array>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <vector>
#include "../SlotSwitch.h"

constexpr unsigned N=100, B=4096;
using Block=std::array<uint8_t,B>;
using Disk=std::array<Block,N>;
static std::array<Disk,8> disks;
static std::array<bool,8> present;
static std::array<uint8_t,B> staging;
static std::vector<unsigned> writes;
static unsigned faultAt=0, corruptAt=0;
static bool shortCapacity=false;
struct { bool ready=true, poisoned=false; } gHost;
static bool gHostPanic=false;
constexpr uint32_t kDataMax=4096;
using IOReturn=int;
constexpr IOReturn kIOReturnSuccess=0,kIOReturnBadArgument=1;
struct UfsSlot { uint8_t *data; };
static UfsSlot hostSlotTake(bool *pooled) { *pooled=true; return {staging.data()}; }
static void hostSlotGive(const UfsSlot&,bool) {}
static void IOLog(const char *,...) {}
static void putBe(uint8_t *p,uint32_t x) { for (unsigned i=0;i<4;++i) p[i]=uint8_t(x>>(24-i*8)); }
static IOReturn hostRead4k(uint8_t lun,uint64_t lba,uint32_t n,void *out) {
  if (!present[lun] || lba+n>N) return kIOReturnBadArgument;
  for(unsigned i=0;i<n;++i) memcpy(static_cast<uint8_t*>(out)+B*i,disks[lun][lba+i].data(),B);
  return 0;
}
static IOReturn hostScsiDir(const UfsSlot &s,uint8_t lun,const uint8_t *cdb,unsigned len,
                           unsigned dir,uint32_t bytes,uint32_t,uint32_t *status) {
  assert(len==10);
  *status=0;
  if(!present[lun]) return kIOReturnBadArgument;
  if(cdb[0]==0x25) {
    assert(dir==2 && bytes==8);
    putBe(s.data,N-1-(shortCapacity?1:0)); putBe(s.data+4,B);
    return 0;
  }
  assert(cdb[0]==0x2a && cdb[1]==8 && dir==1 && bytes==B && cdb[7]==0 && cdb[8]==1);
  const unsigned lba=(uint32_t(cdb[2])<<24)|(uint32_t(cdb[3])<<16)|(uint32_t(cdb[4])<<8)|cdb[5];
  assert(lun==4 || lun==5); assert(lba==1 || (lba>=2 && lba<=5) || (lba>=95 && lba<=99));
  writes.push_back(lba);
  if(faultAt && writes.size()==faultAt) {
    // Model a partial write reported as failed, even if some data changed.
    memcpy(disks[lun][lba].data(),s.data,128);
    return kIOReturnBadArgument;
  }
  memcpy(disks[lun][lba].data(),s.data,B);
  if(corruptAt && writes.size()==corruptAt) disks[lun][lba][0]^=1;
  return 0;
}
#include "../SlotSwitchNative.inc"

static void le64(uint8_t *p,uint64_t x) { ss_put_le32(p,uint32_t(x)); ss_put_le32(p+4,uint32_t(x>>32)); }
static void entry(uint8_t *e,const char *name,uint64_t first,uint64_t last,uint8_t id,uint8_t attr) {
  e[0]=1;e[16]=id;le64(e+32,first);le64(e+40,last);e[54]=attr;
  for(unsigned i=0;name[i];++i)e[56+2*i]=uint8_t(name[i]);
}
static void header(Block &h,unsigned current,unsigned alt,unsigned entries,uint32_t crc) {
  memcpy(h.data(),"EFI PART",8);ss_put_le32(h.data()+8,0x10000);ss_put_le32(h.data()+12,92);
  le64(h.data()+24,current);le64(h.data()+32,alt);le64(h.data()+40,6);le64(h.data()+48,94);
  h[56]=9;le64(h.data()+72,entries);ss_put_le32(h.data()+80,128);ss_put_le32(h.data()+84,128);
  ss_put_le32(h.data()+88,crc);ss_put_le32(h.data()+16,ss_crc32(h.data(),92,true));
}
static void setup(unsigned lun=4) {
  present.fill(false);present[lun]=true;writes.clear();faultAt=corruptAt=0;shortCapacity=false;
  disks={};gHost.ready=true;gHost.poisoned=false;gHostPanic=false;
  std::array<uint8_t,4*B> array{};
  entry(array.data(),"boot_a",10,19,1,0x7f);entry(array.data()+128,"boot_b",30,39,2,0x02);
  entry(array.data()+256,"init_boot_a",40,49,3,0x7f);entry(array.data()+384,"init_boot_b",50,59,4,0x02);
  entry(array.data()+512,"misc",60,69,5,0x00);
  const uint32_t crc=ss_crc32(array.data(),array.size());
  for(unsigned i=0;i<4;++i) {
    memcpy(disks[lun][2+i].data(),array.data()+i*B,B);
    memcpy(disks[lun][95+i].data(),array.data()+i*B,B);
  }
  header(disks[lun][1],1,99,2,crc);header(disks[lun][99],99,1,95,crc);
}
static bool valid(unsigned h,unsigned e,unsigned lun=4) {
  uint32_t hs,ec,es,crc;uint64_t alt,lba;std::array<uint8_t,4*B> entries{};
  if(!ss_header_ok(disks[lun][h].data(),&hs,&alt,&lba,&ec,&es,&crc)||lba!=e) return false;
  if(hostRead4k(lun,e,4,entries.data()))return false;
  return ss_crc32(entries.data(),ec*es)==crc;
}
int main() {
  setup();assert(native_ufs_set_active_slot(1)==0);
  assert((writes==std::vector<unsigned>{95,96,97,98,99,2,3,4,5,1}));
  assert(valid(1,2)&&valid(99,95));
  assert(disks[4][2][54]==0x42 && disks[4][2][128+54]==0x3f);
  assert(disks[4][2][256+54]==0x42 && disks[4][2][384+54]==0x3f);
  assert(disks[4][2][512+54]==0x00);
  assert(disks[4][95]==disks[4][2]);writes.clear();assert(native_ufs_set_active_slot(1)==0&&writes.empty());
  puts("PASS valid nonzero LUN, all _a/_b synced, non-slotted untouched, backup-first, both CRCs, already-selected no writes");
  setup();disks[4][95][5]^=1;assert(native_ufs_set_active_slot(1)==-14&&writes.empty());
  setup();disks[4][99][16]^=1;assert(native_ufs_set_active_slot(1)==-3&&writes.empty());
  setup();shortCapacity=true;assert(native_ufs_set_active_slot(1)==-11&&writes.empty());
  setup(0);assert(native_ufs_set_active_slot(1)==-11&&writes.empty());
  setup();present[5]=true;disks[5]=disks[4];assert(native_ufs_set_active_slot(1)==-12&&writes.empty());
  setup();assert(native_ufs_set_active_slot(0)==-18&&writes.empty());
  setup();
  entry(disks[4][2].data()+256,"other",12,16,3,0);
  std::array<uint8_t,4*B> altered{};
  for (unsigned i=0;i<4;++i) {
    memcpy(altered.data()+i*B,disks[4][2+i].data(),B);
    disks[4][95+i]=disks[4][2+i];
  }
  header(disks[4][1],1,99,2,ss_crc32(altered.data(),altered.size()));
  header(disks[4][99],99,1,95,ss_crc32(altered.data(),altered.size()));
  assert(native_ufs_set_active_slot(1)==-13&&writes.empty());
  puts("PASS mirror corruption, header corruption, wrong capacity, LUN0, ambiguous pair, wrong target, overlapping partition all refuse before writing");
  for(unsigned attempt=1;attempt<=10;++attempt) {
    setup();faultAt=attempt;assert(native_ufs_set_active_slot(1)!=0);
    assert(writes.size()==attempt);
    assert(valid(1,2)||valid(99,95));
    if(attempt<=5) assert(valid(1,2));
    else assert(valid(99,95));
  }
  puts("PASS ten injected partial-write failures; no continued writes; at least one valid GPT");
  setup();corruptAt=5;assert(native_ufs_set_active_slot(1)==-16);assert(writes.size()==5&&valid(1,2));
  setup();corruptAt=10;assert(native_ufs_set_active_slot(1)==-10);assert(writes.size()==10&&valid(99,95));
  puts("PASS both backup and primary read-back failure injection");
  setup();gHost.poisoned=true;assert(native_ufs_set_active_slot(1)==-18&&writes.empty());
  setup();gHostPanic=true;assert(native_ufs_set_active_slot(1)==-18&&writes.empty());
  puts("PASS poisoned and panic hosts rejected");
}
