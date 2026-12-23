/** @file
  SPDX-License-Identifier: BSD-2-Clause-Patent

  Read-only SM8550 UFSHCI LUN 0 BlockIo driver for sheng UEFI with SHENG_VENDOR_HW=0.
  Adopts the controller left powered/linked by ABL, installs an apps_smmu stream 0x60
  bypass mapping for a <4 GiB 136 KiB DMA region, reads LUN 0 cleanly (32-block chunks),
  and restores ABL's UTRLBA + SMMU state on ExitBootServices.
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiDriverEntryPoint.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>
#include <Guid/EventGroup.h>

#define GCC_BASE                      0x00100000ULL
#define GCC_UFS_PHY_GDSCR             0x77004U
#define GCC_UFS_PHY_AXI_ENABLE        0x77018U
#define GCC_UFS_PHY_AHB_ENABLE        0x77024U

#define UFS_HC_BASE                   0x01D84000ULL
#define UFS_REG_IS                    0x20U
#define UFS_REG_IE                    0x24U
#define UFS_REG_HCS                   0x30U
#define UFS_REG_HCE                   0x34U
#define UFS_REG_UTRLBA                0x50U
#define UFS_REG_UTRLBAU               0x54U
#define UFS_REG_UTRLDBR               0x58U
#define UFS_REG_UTRLRSR               0x60U
#define UFS_REG_UTMRLDBR              0x78U

#define SMMU_BASE                     0x15000000ULL
#define UFS_STREAM_ID                 0x60U

#define UFS_BLK_SIZE                  4096U
#define UFS_MAX_XFER_BLOCKS           32U
#define UFS_DMA_PAGES                 34U   /* 4K UTRD + 4K UCD/RSP/PRDT + 128K Data */
#define UFS_UCD_OFF                   4096U
#define UFS_RSP_OFF                   512U
#define UFS_PRDT_OFF                  1024U
#define UFS_DATA_OFF                  8192U

typedef struct {
  VENDOR_DEVICE_PATH          Vendor;
  EFI_DEVICE_PATH_PROTOCOL    End;
} SHENG_UFS_DEVICE_PATH;

STATIC SHENG_UFS_DEVICE_PATH  mUfsDevicePath = {
  {
    { HARDWARE_DEVICE_PATH, HW_VENDOR_DP, { sizeof (VENDOR_DEVICE_PATH), 0 } },
    { 0xE71F8C34, 0x4A29, 0x4E81, { 0x8F, 0x3C, 0x22, 0x91, 0x5B, 0xA0, 0x77, 0x19 } }
  },
  { END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, { sizeof (EFI_DEVICE_PATH_PROTOCOL), 0 } }
};

typedef struct {
  UINT32   Slot;
  UINT32   Bank;
  UINT32   Pages;
  BOOLEAN  Reuse;
  BOOLEAN  Valid;
} SMMU_PLAN;

STATIC EFI_PHYSICAL_ADDRESS  mDmaPhys       = 0;
STATIC UINT8                 *mDmaVirt      = NULL;
STATIC UINT32                mOrigUtrlba    = 0;
STATIC UINT32                mOrigUtrlbau   = 0;
STATIC BOOLEAN               mListAdopted   = FALSE;
STATIC BOOLEAN               mSmmuMapped    = FALSE;
STATIC SMMU_PLAN             mSmmuPlan;
STATIC UINT8                 mTaskTag       = 1;
STATIC EFI_EVENT             mExitEvent     = NULL;
STATIC EFI_HANDLE            mHandle        = NULL;

STATIC EFI_BLOCK_IO_MEDIA    mUfsMedia = {
  1,      // MediaId
  FALSE,  // RemovableMedia
  TRUE,   // MediaPresent
  FALSE,  // LogicalPartition
  TRUE,   // ReadOnly
  FALSE,  // WriteCaching
  UFS_BLK_SIZE,
  8,      // IoAlign
  0,      // LastBlock
  0, 0, 0
};

STATIC UINT32 Rd32 (UINTN Base, UINT32 Off) { return *(volatile UINT32 *)(Base + Off); }
STATIC VOID Wr32 (UINTN Base, UINT32 Off, UINT32 Val) { *(volatile UINT32 *)(Base + Off) = Val; MemoryFence (); }

STATIC VOID Be32 (UINT8 *Out, UINT32 Val)
{
  Out[0] = (UINT8)(Val >> 24);
  Out[1] = (UINT8)(Val >> 16);
  Out[2] = (UINT8)(Val >> 8);
  Out[3] = (UINT8)Val;
}

STATIC UINT32 GetBe32 (CONST UINT8 *In)
{
  return ((UINT32)In[0] << 24) | ((UINT32)In[1] << 16) | ((UINT32)In[2] << 8) | (UINT32)In[3];
}

STATIC
UINTN
CacheLineSize (
  VOID
  )
{
  UINT64  Ctr;

  __asm__ volatile ("mrs %0, ctr_el0" : "=r" (Ctr));
  return (UINTN)(4ULL << ((Ctr >> 16) & 0xFULL));
}

STATIC
VOID
CleanInvalidateRange (
  IN UINTN  Start,
  IN UINTN  Length
  )
{
  UINTN  Line;
  UINTN  Addr;
  UINTN  End;

  if (Length == 0) {
    return;
  }

  Line = CacheLineSize ();
  Addr = Start & ~(Line - 1);
  End  = Start + Length;
  for (; Addr < End; Addr += Line) {
    __asm__ volatile ("dc civac, %0" :: "r" (Addr) : "memory");
  }
  __asm__ volatile ("dsb sy" ::: "memory");
}

STATIC
UINT32
SmmuAddrBits (
  IN UINT32  Code
  )
{
  switch (Code) {
    case 0: return 32;
    case 1: return 36;
    case 2: return 40;
    case 3: return 42;
    case 4: return 44;
    case 5: return 48;
    default: return 0;
  }
}

STATIC
SMMU_PLAN
PlanSmmuBank (
  IN UINT16  Stream,
  IN UINT64  Dma,
  IN UINT64  Bytes,
  IN UINT32  BankFromTop
  )
{
  SMMU_PLAN  Plan;
  UINT32     Idr0, Idr1, Idr2, Count, Banks, Index, Shift, Bits;
  UINT32     Smr, S2cr, Mask, Cba2r, Cbar, Sctlr;
  UINT32     Matches;
  BOOLEAN    Match, OurBank;

  ZeroMem (&Plan, sizeof (Plan));
  Plan.Slot = 0xFFFFFFFFU;

  Idr0 = Rd32 (SMMU_BASE, 0x20);
  Idr2 = Rd32 (SMMU_BASE, 0x28);
  if (!(Idr0 & (1U << 30)) || !(Idr2 & (1U << 12))) {
    return Plan;
  }

  for (Shift = 0; Shift <= 8; Shift += 4) {
    Bits = SmmuAddrBits ((Idr2 >> Shift) & 0xFU);
    if ((Bits == 0) || (Bytes == 0)) {
      return Plan;
    }
    if ((Bits < 64) && ((Dma >= (1ULL << Bits)) || (Bytes > ((1ULL << Bits) - Dma)))) {
      return Plan;
    }
  }

  Idr1       = Rd32 (SMMU_BASE, 0x24);
  Count      = Idr0 & 255U;
  Banks      = Idr1 & 255U;
  Plan.Pages = 1U << (((Idr1 >> 28) & 7U) + 1U);
  if ((Idr1 >> 31) || (Count == 0) || (Plan.Pages > 128U) || (Banks < 2U) || (Banks > 128U) ||
      ((Plan.Pages + Banks) * 4096U > 0xD0000U))
  {
    return Plan;
  }

  if (Count > 128U) {
    Count = 128U;
  }
  if (BankFromTop >= (Banks - 1U)) {
    return Plan;
  }

  Plan.Bank = Banks - 1U - BankFromTop;
  Matches   = 0;

  for (Index = 0; Index < Count; Index++) {
    Smr = Rd32 (SMMU_BASE, 0x800U + 4U * Index);
    if (!(Smr & 0x80000000U)) {
      if (!Plan.Reuse && (Plan.Slot == 0xFFFFFFFFU)) {
        Plan.Slot = Index;
      }
      continue;
    }

    S2cr    = Rd32 (SMMU_BASE, 0xC00U + 4U * Index);
    Mask    = (Smr >> 16) & 0x7FFFU;
    Match   = (((Smr ^ (UINT32)Stream) & 0xFFFFU & ~Mask) == 0);
    OurBank = ((((S2cr >> 16) & 3U) == 0U) && ((S2cr & 255U) == Plan.Bank));
    if (Match) {
      Matches++;
      if ((Matches > 1U) || (Mask != 0U) || !OurBank) {
        return Plan;
      }
      Plan.Reuse = TRUE;
      Plan.Slot  = Index;
    } else if (OurBank) {
      return Plan;
    }
  }

  if (Plan.Slot == 0xFFFFFFFFU) {
    return Plan;
  }

  Sctlr = Rd32 (SMMU_BASE, (Plan.Pages + Plan.Bank) * 4096U);
  if (Sctlr & 1U) {
    return Plan;
  }

  if (Plan.Reuse) {
    Cbar  = Rd32 (SMMU_BASE, 0x1000U + 4U * Plan.Bank);
    Cba2r = Rd32 (SMMU_BASE, 0x1800U + 4U * Plan.Bank);
    if ((Sctlr != 0U) || (Cbar != 0x10000U) || ((Cba2r & ~1U) != 0U)) {
      return Plan;
    }
  }

  Plan.Valid = TRUE;
  return Plan;
}

STATIC
EFI_STATUS
ConfigureSmmu (
  IN UINT64  Dma,
  IN UINT64  Bytes
  )
{
  UINT32     Attempt;
  UINT32     Cb;

  for (Attempt = 0; Attempt < 8U; Attempt++) {
    mSmmuPlan = PlanSmmuBank (UFS_STREAM_ID, Dma, Bytes, Attempt);
    if (mSmmuPlan.Valid) {
      break;
    }
  }
  if (!mSmmuPlan.Valid) {
    return EFI_UNSUPPORTED;
  }

  Cb = (mSmmuPlan.Pages + mSmmuPlan.Bank) * 4096U;
  if (!mSmmuPlan.Reuse) {
    Wr32 (SMMU_BASE, Cb, 0);
  }
  if (Rd32 (SMMU_BASE, Cb) != 0) {
    return EFI_DEVICE_ERROR;
  }

  if (Rd32 (SMMU_BASE, 0x1800U + 4U * mSmmuPlan.Bank) != 1U) {
    Wr32 (SMMU_BASE, 0x1800U + 4U * mSmmuPlan.Bank, 1U);
  }
  if (!mSmmuPlan.Reuse) {
    Wr32 (SMMU_BASE, 0x1000U + 4U * mSmmuPlan.Bank, 0x10000U);
  }
  if ((Rd32 (SMMU_BASE, 0x1800U + 4U * mSmmuPlan.Bank) != 1U) ||
      (Rd32 (SMMU_BASE, 0x1000U + 4U * mSmmuPlan.Bank) != 0x10000U) ||
      (Rd32 (SMMU_BASE, Cb) != 0U))
  {
    return EFI_DEVICE_ERROR;
  }

  if (!mSmmuPlan.Reuse) {
    Wr32 (SMMU_BASE, 0xC00U + 4U * mSmmuPlan.Slot, mSmmuPlan.Bank);
    if (Rd32 (SMMU_BASE, 0xC00U + 4U * mSmmuPlan.Slot) != mSmmuPlan.Bank) {
      return EFI_DEVICE_ERROR;
    }
    Wr32 (SMMU_BASE, 0x800U + 4U * mSmmuPlan.Slot, 0x80000000U | UFS_STREAM_ID);
  }
  if ((Rd32 (SMMU_BASE, 0x800U + 4U * mSmmuPlan.Slot) != (0x80000000U | UFS_STREAM_ID)) ||
      (Rd32 (SMMU_BASE, 0xC00U + 4U * mSmmuPlan.Slot) != mSmmuPlan.Bank))
  {
    return EFI_DEVICE_ERROR;
  }

  mSmmuMapped = TRUE;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
UfsCommand (
  IN  UINT8        Lun,
  IN  CONST UINT8  *Cdb,
  IN  UINTN        CdbLen,
  IN  BOOLEAN      ToHost,
  IN  UINT32       Length,
  OUT UINT8        *OutScsi
  )
{
  UINT8   *Utrd;
  UINT8   *Ucd;
  UINT8   *Prd;
  UINT8   *Rsp;
  UINT64  UcdPhys;
  UINT64  DataPhys;
  UINT32  Direction;
  UINT32  PrdEntries;
  UINT32  Ocs;
  UINTN   WaitUs;

  if (Length > UFS_MAX_XFER_BLOCKS * UFS_BLK_SIZE) {
    return EFI_INVALID_PARAMETER;
  }

  Utrd = mDmaVirt;
  Ucd  = mDmaVirt + UFS_UCD_OFF;
  ZeroMem (Utrd, 32);
  ZeroMem (Ucd, 1024 + 16);
  if (Length > 0) {
    ZeroMem (mDmaVirt + UFS_DATA_OFF, Length);
  }

  Ucd[0] = 0x01;
  Ucd[1] = ToHost ? 0x40 : 0x00;
  Ucd[2] = Lun;
  Ucd[3] = mTaskTag++;
  Be32 (Ucd + 12, Length);
  CopyMem (Ucd + 16, Cdb, CdbLen);

  UcdPhys    = (UINT64)mDmaPhys + UFS_UCD_OFF;
  Direction  = (Length != 0) ? (ToHost ? 2U : 1U) : 0U;
  PrdEntries = (Length != 0) ? 1U : 0U;

  *(UINT32 *)(Utrd + 0)  = 0x10000000U | (Direction << 25);
  *(UINT32 *)(Utrd + 8)  = 0x0FU;
  *(UINT32 *)(Utrd + 16) = (UINT32)UcdPhys;
  *(UINT32 *)(Utrd + 20) = (UINT32)(UcdPhys >> 32);
  *(UINT32 *)(Utrd + 24) = (512U >> 2) | ((UFS_RSP_OFF >> 2) << 16);
  *(UINT32 *)(Utrd + 28) = PrdEntries | ((UFS_PRDT_OFF >> 2) << 16);

  if (Length != 0) {
    DataPhys              = (UINT64)mDmaPhys + UFS_DATA_OFF;
    Prd                   = Ucd + UFS_PRDT_OFF;
    *(UINT32 *)(Prd + 0)  = (UINT32)DataPhys;
    *(UINT32 *)(Prd + 4)  = (UINT32)(DataPhys >> 32);
    *(UINT32 *)(Prd + 12) = Length - 1U;
  }

  CleanInvalidateRange ((UINTN)mDmaVirt, UFS_DATA_OFF + Length);
  Wr32 (UFS_HC_BASE, UFS_REG_IS, 0xFFFFFFFFU);
  Wr32 (UFS_HC_BASE, UFS_REG_UTRLDBR, 1U);

  for (WaitUs = 0; WaitUs < 500000U; WaitUs++) {
    if ((Rd32 (UFS_HC_BASE, UFS_REG_UTRLDBR) & 1U) == 0U) {
      break;
    }
    gBS->Stall (1);
  }

  CleanInvalidateRange ((UINTN)mDmaVirt, UFS_DATA_OFF + Length);
  if ((Rd32 (UFS_HC_BASE, UFS_REG_UTRLDBR) & 1U) != 0U) {
    return EFI_TIMEOUT;
  }

  Ocs = *(volatile UINT32 *)(Utrd + 8) & 0xFFU;
  Rsp = Ucd + UFS_RSP_OFF;
  if (OutScsi != NULL) {
    *OutScsi = Rsp[7];
  }
  if ((Ocs != 0U) || (Rsp[6] != 0U) || (Rsp[7] != 0U)) {
    return EFI_DEVICE_ERROR;
  }

  return EFI_SUCCESS;
}

STATIC
VOID
RestoreHardware (
  VOID
  )
{
  UINTN  Wait;

  if (mListAdopted) {
    for (Wait = 0; Wait < 5000U; Wait++) {
      if (Rd32 (UFS_HC_BASE, UFS_REG_UTRLDBR) == 0U) {
        break;
      }
      gBS->Stall (10);
    }

    Wr32 (UFS_HC_BASE, UFS_REG_IE, 0U);
    Wr32 (UFS_HC_BASE, UFS_REG_UTRLRSR, 0U);
    for (Wait = 0; Wait < 5000U; Wait++) {
      if ((Rd32 (UFS_HC_BASE, UFS_REG_UTRLRSR) & 1U) == 0U) {
        break;
      }
      gBS->Stall (10);
    }

    Wr32 (UFS_HC_BASE, UFS_REG_UTRLBA, mOrigUtrlba);
    Wr32 (UFS_HC_BASE, UFS_REG_UTRLBAU, mOrigUtrlbau);
    Wr32 (UFS_HC_BASE, UFS_REG_IS, 0xFFFFFFFFU);
    mListAdopted = FALSE;
  }

  if (mSmmuMapped && !mSmmuPlan.Reuse) {
    Wr32 (SMMU_BASE, 0x800U + 4U * mSmmuPlan.Slot, 0U);
    Wr32 (SMMU_BASE, 0xC00U + 4U * mSmmuPlan.Slot, 0U);
    mSmmuMapped = FALSE;
  }
}

STATIC
VOID
EFIAPI
OnExitBootServices (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  (VOID)Event;
  (VOID)Context;
  RestoreHardware ();
}

STATIC
EFI_STATUS
EFIAPI
UfsReset (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN BOOLEAN                ExtendedVerification
  )
{
  (VOID)This;
  (VOID)ExtendedVerification;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
UfsReadBlocks (
  IN  EFI_BLOCK_IO_PROTOCOL  *This,
  IN  UINT32                 MediaId,
  IN  EFI_LBA                Lba,
  IN  UINTN                  BufferSize,
  OUT VOID                   *Buffer
  )
{
  UINTN       TotalBlocks;
  UINTN       Done;
  UINT32      Chunk;
  EFI_LBA     CurLba;
  UINT8       Cdb[10];
  EFI_STATUS  Status;

  if ((This == NULL) || (This->Media == NULL)) {
    return EFI_INVALID_PARAMETER;
  }
  if (MediaId != This->Media->MediaId) {
    return EFI_MEDIA_CHANGED;
  }
  if (Buffer == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  if (BufferSize == 0) {
    return EFI_SUCCESS;
  }
  if ((BufferSize % UFS_BLK_SIZE) != 0U) {
    return EFI_BAD_BUFFER_SIZE;
  }

  TotalBlocks = BufferSize / UFS_BLK_SIZE;
  if ((Lba > This->Media->LastBlock) || (TotalBlocks > (UINTN)(This->Media->LastBlock - Lba + 1ULL))) {
    return EFI_INVALID_PARAMETER;
  }

  Done   = 0;
  CurLba = Lba;
  while (Done < TotalBlocks) {
    Chunk  = (UINT32)((TotalBlocks - Done > UFS_MAX_XFER_BLOCKS) ? UFS_MAX_XFER_BLOCKS : (TotalBlocks - Done));
    ZeroMem (Cdb, sizeof (Cdb));
    Cdb[0] = 0x28;  // READ(10)
    Be32 (Cdb + 2, (UINT32)CurLba);
    Cdb[7] = (UINT8)(Chunk >> 8);
    Cdb[8] = (UINT8)Chunk;

    Status = UfsCommand (0U, Cdb, sizeof (Cdb), TRUE, Chunk * UFS_BLK_SIZE, NULL);
    if (EFI_ERROR (Status)) {
      return EFI_DEVICE_ERROR;
    }

    CopyMem ((UINT8 *)Buffer + Done * UFS_BLK_SIZE, mDmaVirt + UFS_DATA_OFF, Chunk * UFS_BLK_SIZE);
    Done   += Chunk;
    CurLba += Chunk;
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
UfsWriteBlocks (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN UINT32                 MediaId,
  IN EFI_LBA                Lba,
  IN UINTN                  BufferSize,
  IN VOID                   *Buffer
  )
{
  (VOID)This;
  (VOID)MediaId;
  (VOID)Lba;
  (VOID)BufferSize;
  (VOID)Buffer;
  return EFI_WRITE_PROTECTED;
}

STATIC
EFI_STATUS
EFIAPI
UfsFlushBlocks (
  IN EFI_BLOCK_IO_PROTOCOL  *This
  )
{
  (VOID)This;
  return EFI_SUCCESS;
}

STATIC EFI_BLOCK_IO_PROTOCOL  mBlockIo = {
  EFI_BLOCK_IO_PROTOCOL_REVISION,
  &mUfsMedia,
  UfsReset,
  UfsReadBlocks,
  UfsWriteBlocks,
  UfsFlushBlocks
};

EFI_STATUS
EFIAPI
ShengUfsBlockIoEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  UINT32      Gdsc, Axi, Ahb, Hcs, Hce;
  UINTN       Wait, Attempt;
  EFI_STATUS  Status;
  UINT8       Ssu[6] = { 0x1B, 0, 0, 0, 0x10, 0 };
  UINT8       Tur[6] = { 0, 0, 0, 0, 0, 0 };
  UINT8       Cap[10] = { 0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
  UINT32      LastLba, BlkSize;

  (VOID)ImageHandle;
  (VOID)SystemTable;

  Gdsc = Rd32 (GCC_BASE, GCC_UFS_PHY_GDSCR);
  Axi  = Rd32 (GCC_BASE, GCC_UFS_PHY_AXI_ENABLE);
  Ahb  = Rd32 (GCC_BASE, GCC_UFS_PHY_AHB_ENABLE);
  if (((Gdsc & 0x80000000U) == 0U) || ((Axi & 0x80000000U) != 0U) || ((Axi & 1U) == 0U) || ((Ahb & 1U) == 0U)) {
    DEBUG ((DEBUG_WARN, "SHENGUFS: clocks not ready gdsc=%x axi=%x ahb=%x\n", Gdsc, Axi, Ahb));
    return EFI_UNSUPPORTED;
  }

  Hce = Rd32 (UFS_HC_BASE, UFS_REG_HCE);
  Hcs = Rd32 (UFS_HC_BASE, UFS_REG_HCS);
  if (((Hce & 1U) == 0U) || ((Hcs & 1U) == 0U) ||
      (Rd32 (UFS_HC_BASE, UFS_REG_UTRLDBR) != 0U) ||
      (Rd32 (UFS_HC_BASE, UFS_REG_UTMRLDBR) != 0U))
  {
    DEBUG ((DEBUG_WARN, "SHENGUFS: controller not idle hce=%x hcs=%x\n", Hce, Hcs));
    return EFI_UNSUPPORTED;
  }

  mDmaPhys = 0xFFFFFFFFULL;
  Status   = gBS->AllocatePages (AllocateMaxAddress, EfiBootServicesData, UFS_DMA_PAGES, &mDmaPhys);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "SHENGUFS: DMA alloc failed: %r\n", Status));
    return EFI_UNSUPPORTED;
  }

  mDmaVirt = (UINT8 *)(UINTN)mDmaPhys;
  ZeroMem (mDmaVirt, UFS_DMA_PAGES * 4096U);
  CleanInvalidateRange ((UINTN)mDmaVirt, UFS_DMA_PAGES * 4096U);

  Status = ConfigureSmmu ((UINT64)mDmaPhys, (UINT64)UFS_DMA_PAGES * 4096ULL);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "SHENGUFS: SMMU setup failed: %r\n", Status));
    goto Fail;
  }

  mOrigUtrlba  = Rd32 (UFS_HC_BASE, UFS_REG_UTRLBA);
  mOrigUtrlbau = Rd32 (UFS_HC_BASE, UFS_REG_UTRLBAU);

  Wr32 (UFS_HC_BASE, UFS_REG_IE, 0U);
  Wr32 (UFS_HC_BASE, UFS_REG_UTRLRSR, 0U);
  for (Wait = 0; Wait < 10000U; Wait++) {
    if ((Rd32 (UFS_HC_BASE, UFS_REG_UTRLRSR) & 1U) == 0U) {
      break;
    }
    gBS->Stall (10);
  }
  if ((Rd32 (UFS_HC_BASE, UFS_REG_UTRLRSR) & 1U) != 0U) {
    DEBUG ((DEBUG_WARN, "SHENGUFS: UTRLRSR did not stop\n"));
    goto Fail;
  }

  Wr32 (UFS_HC_BASE, UFS_REG_UTRLBA, (UINT32)mDmaPhys);
  Wr32 (UFS_HC_BASE, UFS_REG_UTRLBAU, (UINT32)(mDmaPhys >> 32));
  Wr32 (UFS_HC_BASE, UFS_REG_IS, 0xFFFFFFFFU);
  Wr32 (UFS_HC_BASE, UFS_REG_UTRLRSR, 1U);
  mListAdopted = TRUE;

  for (Wait = 0; Wait < 10000U; Wait++) {
    if ((Rd32 (UFS_HC_BASE, UFS_REG_HCS) & 2U) != 0U) {
      break;
    }
    gBS->Stall (10);
  }
  if ((Rd32 (UFS_HC_BASE, UFS_REG_HCS) & 2U) == 0U) {
    DEBUG ((DEBUG_WARN, "SHENGUFS: UTRLRDY timeout\n"));
    goto Fail;
  }

  // Wake UFS device from UFS-PowerDown (0x33) to ACTIVE (power condition 1 -> 0x10 in CDB[4]).
  (VOID)UfsCommand (0xD0U, Ssu, sizeof (Ssu), FALSE, 0U, NULL);
  gBS->Stall (50000U);

  Status = EFI_DEVICE_ERROR;
  for (Attempt = 0; Attempt < 5U; Attempt++) {
    Status = UfsCommand (0U, Tur, sizeof (Tur), FALSE, 0U, NULL);
    if (!EFI_ERROR (Status)) {
      break;
    }
    gBS->Stall (10000U);
  }
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "SHENGUFS: LUN0 TUR failed: %r\n", Status));
    goto Fail;
  }

  Status = UfsCommand (0U, Cap, sizeof (Cap), TRUE, 8U, NULL);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "SHENGUFS: LUN0 READ CAPACITY(10) failed: %r\n", Status));
    goto Fail;
  }

  LastLba = GetBe32 (mDmaVirt + UFS_DATA_OFF);
  BlkSize = GetBe32 (mDmaVirt + UFS_DATA_OFF + 4U);
  if ((BlkSize != UFS_BLK_SIZE) || (LastLba == 0U)) {
    DEBUG ((DEBUG_WARN, "SHENGUFS: unexpected LUN0 geom blk=%u last=%u\n", BlkSize, LastLba));
    goto Fail;
  }

  mUfsMedia.LastBlock = LastLba;

  Status = gBS->CreateEventEx (
                  EVT_NOTIFY_SIGNAL,
                  TPL_CALLBACK,
                  OnExitBootServices,
                  NULL,
                  &gEfiEventExitBootServicesGuid,
                  &mExitEvent
                  );
  if (EFI_ERROR (Status)) {
    goto Fail;
  }

  Status = gBS->InstallMultipleProtocolInterfaces (
                  &mHandle,
                  &gEfiDevicePathProtocolGuid, &mUfsDevicePath,
                  &gEfiBlockIoProtocolGuid, &mBlockIo,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    goto Fail;
  }

  DEBUG ((DEBUG_INFO, "SHENGUFS: LUN0 online, %u x %u-byte blocks (read-only)\n", LastLba + 1U, BlkSize));
  return EFI_SUCCESS;

Fail:
  if (mExitEvent != NULL) {
    gBS->CloseEvent (mExitEvent);
    mExitEvent = NULL;
  }
  RestoreHardware ();
  if (mDmaPhys != 0) {
    gBS->FreePages (mDmaPhys, UFS_DMA_PAGES);
    mDmaPhys = 0;
    mDmaVirt = NULL;
  }
  return EFI_UNSUPPORTED;
}
