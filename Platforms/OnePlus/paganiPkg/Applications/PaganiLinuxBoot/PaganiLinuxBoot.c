/** @file
  Pagani RAM-only Linux boot application.

  This application is part of the M5.1 zero-write validation path.  It reads a
  tightly packed payload handed over by BootShim (Linux arm64 Image + optional
  initrd + cmdline), exposes the initrd through the LINUX_EFI_INITRD_MEDIA_GUID
  LoadFile2 device path expected by the Linux EFI stub, installs the mainline
  pagani FDT as the EFI device-tree configuration table, and starts the EFI
  stub with the embedded command line.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Pi/PiDxeCis.h>
#include <Pi/PiFirmwareFile.h>
#include <Pi/PiHob.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/DxeServicesLib.h>
#include <Library/HobLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiApplicationEntryPoint.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>

#include <Protocol/DevicePath.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/LoadFile2.h>

#include <Guid/DtPlatformDefaultDtbFile.h>
#include <Guid/Fdt.h>
#include <Guid/PaganiLinuxBoot.h>

#define LINUX_EFI_INITRD_MEDIA_GUID_VALUE \
  { 0x5568E427, 0x68FC, 0x4F3D, { 0xAC, 0x74, 0xCA, 0x55, 0x52, 0x31, 0xCC, 0x68 } }

#pragma pack (1)
typedef struct {
  VENDOR_DEVICE_PATH          Vendor;
  EFI_DEVICE_PATH_PROTOCOL    End;
} PAGANI_INITRD_DEVICE_PATH;
#pragma pack ()

STATIC PAGANI_INITRD_DEVICE_PATH  mInitrdDevicePath = {
  {
    {
      MEDIA_DEVICE_PATH,
      MEDIA_VENDOR_DP,
      {
        (UINT8)(sizeof (VENDOR_DEVICE_PATH)),
        (UINT8)((sizeof (VENDOR_DEVICE_PATH)) >> 8)
      }
    },
    LINUX_EFI_INITRD_MEDIA_GUID_VALUE
  },
  {
    END_DEVICE_PATH_TYPE,
    END_ENTIRE_DEVICE_PATH_SUBTYPE,
    {
      (UINT8)(END_DEVICE_PATH_LENGTH),
      (UINT8)((END_DEVICE_PATH_LENGTH) >> 8)
    }
  }
};

STATIC EFI_DEVICE_PATH_PROTOCOL  mEndDevicePath = {
  END_DEVICE_PATH_TYPE,
  END_ENTIRE_DEVICE_PATH_SUBTYPE,
  {
    (UINT8)(END_DEVICE_PATH_LENGTH),
    (UINT8)((END_DEVICE_PATH_LENGTH) >> 8)
  }
};

STATIC UINT64  mInitrdBase;
STATIC UINT64  mInitrdSize;

STATIC
BOOLEAN
RangeValid (
  IN UINT64  Total,
  IN UINT64  Offset,
  IN UINT64  Size
  )
{
  if (Offset > Total) {
    return FALSE;
  }

  if (Size > Total - Offset) {
    return FALSE;
  }

  return TRUE;
}

STATIC
EFI_STATUS
EFIAPI
PaganiInitrdLoadFile (
  IN     EFI_LOAD_FILE2_PROTOCOL  *This,
  IN     EFI_DEVICE_PATH_PROTOCOL *FilePath,
  IN     BOOLEAN                  BootPolicy,
  IN OUT UINTN                    *BufferSize,
  IN     VOID                     *Buffer OPTIONAL
  )
{
  if ((BufferSize == NULL) || (mInitrdSize == 0)) {
    return EFI_INVALID_PARAMETER;
  }

  if (Buffer == NULL) {
    DEBUG ((EFI_D_ERROR, "PAGANI_M51: initrd LoadFile2 size query 0x%lx\n", mInitrdSize));
    *BufferSize = (UINTN)mInitrdSize;
    return EFI_BUFFER_TOO_SMALL;
  }

  if ((UINT64)*BufferSize < mInitrdSize) {
    DEBUG ((EFI_D_ERROR, "PAGANI_M51: initrd LoadFile2 short buffer 0x%lx < 0x%lx\n",
            (UINT64)*BufferSize, mInitrdSize));
    *BufferSize = (UINTN)mInitrdSize;
    return EFI_BUFFER_TOO_SMALL;
  }

  DEBUG ((EFI_D_ERROR, "PAGANI_M51: initrd LoadFile2 copy 0x%lx bytes -> %p\n",
          mInitrdSize, Buffer));
  CopyMem (Buffer, (VOID *)(UINTN)mInitrdBase, (UINTN)mInitrdSize);
  *BufferSize = (UINTN)mInitrdSize;
  return EFI_SUCCESS;
}

STATIC EFI_LOAD_FILE2_PROTOCOL  mInitrdLoadFile2 = {
  PaganiInitrdLoadFile
};

STATIC
EFI_STATUS
InstallInitrdLoadFile2 (
  VOID
  )
{
  EFI_HANDLE  Handle;
  EFI_STATUS  Status;

  Handle = NULL;
  Status = gBS->InstallMultipleProtocolInterfaces (
                  &Handle,
                  &gEfiDevicePathProtocolGuid,
                  &mInitrdDevicePath,
                  &gEfiLoadFile2ProtocolGuid,
                  &mInitrdLoadFile2,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    /* M5.1h diagnostic: Print/ConOut disabled */  }

  DEBUG ((EFI_D_ERROR, "PAGANI_M51: initrd LoadFile2 installed status=%r\n", Status));
  return Status;
}

STATIC
EFI_STATUS
InstallMainlineFdt (
  OUT VOID   **FdtOut,
  OUT UINTN  *FdtSizeOut
  )
{
  EFI_STATUS  Status;
  VOID        *Fdt;
  UINTN       FdtSize;
  UINT32      Magic;
  UINT32      TotalSize;

  Fdt     = NULL;
  FdtSize = 0;
  Status  = GetSectionFromAnyFv (
              &gDtPlatformDefaultDtbFileGuid,
              EFI_SECTION_RAW,
              0,
              &Fdt,
              &FdtSize
              );
  if (EFI_ERROR (Status) || (Fdt == NULL) || (FdtSize < 8)) {
    /* M5.1h diagnostic: Print/ConOut disabled */    DEBUG ((EFI_D_ERROR, "PAGANI_M51: FDT blob missing status=%r\n", Status));
    return EFI_NOT_FOUND;
  }

  DEBUG ((EFI_D_ERROR, "PAGANI_M51: FDT blob found ptr=%p size=0x%lx\n", Fdt, (UINT64)FdtSize));

  CopyMem (&Magic, Fdt, sizeof (Magic));
  CopyMem (&TotalSize, (UINT8 *)Fdt + 4, sizeof (TotalSize));
  Magic     = SwapBytes32 (Magic);
  TotalSize = SwapBytes32 (TotalSize);
  if ((Magic != 0xD00DFEEDU) || (TotalSize > FdtSize)) {
    /* M5.1h diagnostic: Print/ConOut disabled */    DEBUG ((EFI_D_ERROR, "PAGANI_M51: invalid FDT blob magic=0x%x total=%u fdt=%lu\n",
            Magic, TotalSize, (UINT64)FdtSize));
    FreePool (Fdt);
    return EFI_LOAD_ERROR;
  }

  Status = gBS->InstallConfigurationTable (&gFdtTableGuid, Fdt);
  if (EFI_ERROR (Status)) {
    /* M5.1h diagnostic: Print/ConOut disabled */    FreePool (Fdt);
    return Status;
  }

  *FdtOut     = Fdt;
  *FdtSizeOut = FdtSize;
  DEBUG ((EFI_D_ERROR, "PAGANI_M51: FDT config table installed\n"));
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
SetLinuxCommandLine (
  IN EFI_HANDLE                  LinuxHandle,
  IN CONST PAGANI_LINUX_PAYLOAD_HEADER *Header,
  IN UINT64                      PayloadBase
  )
{
  EFI_STATUS                 Status;
  EFI_LOADED_IMAGE_PROTOCOL  *LoadedImage;
  CHAR16                     *Options;
  CHAR8                      *Cmdline;
  UINT64                     Index;

  if (Header->CmdlineSize == 0) {
    return EFI_SUCCESS;
  }

  Status = gBS->HandleProtocol (
                  LinuxHandle,
                  &gEfiLoadedImageProtocolGuid,
                  (VOID **)&LoadedImage
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Options = AllocateZeroPool ((UINTN)(Header->CmdlineSize + 1) * sizeof (CHAR16));
  if (Options == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Cmdline = (CHAR8 *)(UINTN)(PayloadBase + Header->CmdlineOffset);
  for (Index = 0; Index < Header->CmdlineSize; Index++) {
    Options[Index] = (CHAR16)(UINT8)Cmdline[Index];
  }

  Options[Header->CmdlineSize] = L'\0';
  LoadedImage->LoadOptions     = Options;
  LoadedImage->LoadOptionsSize = (UINT32)((Header->CmdlineSize + 1) * sizeof (CHAR16));
  DEBUG ((EFI_D_ERROR, "PAGANI_M51: Linux cmdline set (%lu chars)\n", Header->CmdlineSize));
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
PaganiLinuxBootMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS                    Status;
  EFI_HOB_GUID_TYPE             *GuidHob;
  PAGANI_EMBEDDED_PAYLOAD_HOB   *PayloadHob;
  PAGANI_LINUX_PAYLOAD_HEADER   *Header;
  UINT64                        PayloadBase;
  EFI_HANDLE                    LinuxHandle;
  EFI_LOADED_IMAGE_PROTOCOL     *SelfLoadedImage;
  EFI_DEVICE_PATH_PROTOCOL      *AppPath;
  VOID                          *Fdt;
  UINTN                         FdtSize;

  DEBUG ((EFI_D_ERROR, "PAGANI_M51: app start\n"));
  /* M5.1h diagnostic: Print/ConOut disabled */
  GuidHob = GetFirstGuidHob (&gPaganiEmbeddedPayloadHobGuid);
  if (GuidHob == NULL) {
    /* M5.1h diagnostic: Print/ConOut disabled */    DEBUG ((EFI_D_ERROR, "PAGANI_M51: payload HOB missing\n"));
    return EFI_NOT_FOUND;
  }

  PayloadHob = (PAGANI_EMBEDDED_PAYLOAD_HOB *)GET_GUID_HOB_DATA (GuidHob);
  if ((PayloadHob->Base == 0) || (PayloadHob->Size < sizeof (PAGANI_LINUX_PAYLOAD_HEADER))) {
    /* M5.1h diagnostic: Print/ConOut disabled */    DEBUG ((EFI_D_ERROR, "PAGANI_M51: invalid payload HOB base=0x%lx size=0x%lx\n",
            PayloadHob->Base, PayloadHob->Size));
    return EFI_LOAD_ERROR;
  }

  DEBUG ((EFI_D_ERROR, "PAGANI_M51: payload HOB base=0x%lx size=0x%lx\n",
          PayloadHob->Base, PayloadHob->Size));
  PayloadBase = PayloadHob->Base;
  Header      = (PAGANI_LINUX_PAYLOAD_HEADER *)(UINTN)PayloadBase;
  if ((Header->Magic != PAGANI_EMBEDDED_PAYLOAD_MAGIC) ||
      (Header->Version != PAGANI_LINUX_PAYLOAD_VERSION) ||
      (Header->HeaderSize < sizeof (PAGANI_LINUX_PAYLOAD_HEADER)) ||
      (Header->HeaderSize > PayloadHob->Size) ||
      (Header->TotalSize > PayloadHob->Size) ||
      (Header->TotalSize < Header->HeaderSize))
  {
    /* M5.1h diagnostic: Print/ConOut disabled */    DEBUG ((EFI_D_ERROR, "PAGANI_M51: bad payload header magic=0x%lx ver=%u hdr=%u total=0x%lx\n",
            Header->Magic, Header->Version, Header->HeaderSize, Header->TotalSize));
    return EFI_LOAD_ERROR;
  }

  if ((Header->ImageSize == 0) ||
      !RangeValid (Header->TotalSize, Header->ImageOffset, Header->ImageSize) ||
      !RangeValid (Header->TotalSize, Header->InitrdOffset, Header->InitrdSize) ||
      !RangeValid (Header->TotalSize, Header->CmdlineOffset, Header->CmdlineSize))
  {
    /* M5.1h diagnostic: Print/ConOut disabled */    DEBUG ((EFI_D_ERROR, "PAGANI_M51: payload ranges invalid\n"));
    return EFI_LOAD_ERROR;
  }

  DEBUG ((EFI_D_ERROR, "PAGANI_M51: payload ok image=0x%lx/0x%lx initrd=0x%lx/0x%lx cmdline=%lu\n",
          PayloadBase + Header->ImageOffset, Header->ImageSize,
          PayloadBase + Header->InitrdOffset, Header->InitrdSize,
          Header->CmdlineSize));
  /* M5.1h diagnostic: Print/ConOut disabled */
  Status = InstallMainlineFdt (&Fdt, &FdtSize);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  DEBUG ((EFI_D_ERROR, "PAGANI_M51: FDT installed ptr=%p size=0x%lx\n", Fdt, (UINT64)FdtSize));
  /* M5.1h diagnostic: Print/ConOut disabled */
  if (Header->InitrdSize != 0) {
    mInitrdBase = PayloadBase + Header->InitrdOffset;
    mInitrdSize = Header->InitrdSize;
    Status      = InstallInitrdLoadFile2 ();
    if (EFI_ERROR (Status)) {
      return Status;
    }

    DEBUG ((EFI_D_ERROR, "PAGANI_M51: initrd set base=0x%lx size=0x%lx\n", mInitrdBase, mInitrdSize));
    /* M5.1h diagnostic: Print/ConOut disabled */  }

  LinuxHandle = NULL;
  SelfLoadedImage = NULL;
  AppPath = &mEndDevicePath;
  Status = gBS->HandleProtocol (
                  ImageHandle,
                  &gEfiLoadedImageProtocolGuid,
                  (VOID **)&SelfLoadedImage
                  );
  if (!EFI_ERROR (Status) && (SelfLoadedImage != NULL) && (SelfLoadedImage->FilePath != NULL)) {
    AppPath = SelfLoadedImage->FilePath;
  }

  DEBUG ((EFI_D_ERROR, "PAGANI_M51: LoadImage begin app_path=%p self_status=%r\n", AppPath, Status));
  Status      = gBS->LoadImage (
                      FALSE,
                      ImageHandle,
                      AppPath,
                      (VOID *)(UINTN)(PayloadBase + Header->ImageOffset),
                      (UINTN)Header->ImageSize,
                      &LinuxHandle
                      );
  if (EFI_ERROR (Status)) {
    /* M5.1h diagnostic: Print/ConOut disabled */    DEBUG ((EFI_D_ERROR, "PAGANI_M51: LoadImage failed status=%r\n", Status));
    return Status;
  }

  DEBUG ((EFI_D_ERROR, "PAGANI_M51: LoadImage ok handle=%p\n", LinuxHandle));
  Status = SetLinuxCommandLine (LinuxHandle, Header, PayloadBase);
  if (EFI_ERROR (Status)) {
    /* M5.1h diagnostic: Print/ConOut disabled */    DEBUG ((EFI_D_ERROR, "PAGANI_M51: cmdline failed status=%r\n", Status));
    gBS->UnloadImage (LinuxHandle);
    return Status;
  }

  DEBUG ((EFI_D_ERROR, "PAGANI_M51: StartImage begin\n"));
  /* M5.1h diagnostic: Print/ConOut disabled */
  Status = gBS->StartImage (LinuxHandle, NULL, NULL);
  DEBUG ((EFI_D_ERROR, "PAGANI_M51: StartImage returned status=%r\n", Status));
  /* M5.1h diagnostic: Print/ConOut disabled */  return Status;
}
