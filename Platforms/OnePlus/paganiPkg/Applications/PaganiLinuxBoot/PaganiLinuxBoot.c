/** @file
  Pagani Linux boot application.

  Loads kernel.efi, initrd and cmdline from the internal FAT ESP at
  \EFI\pagani\{kernel.efi,initrd,cmdline}.  If the ESP files are not
  present, falls back to the legacy BootShim embedded payload (Linux arm64
  Image + optional initrd + cmdline).  In both cases it installs the mainline
  pagani FDT as the EFI device-tree configuration table, exposes the initrd
  through the LINUX_EFI_INITRD_MEDIA_GUID LoadFile2 device path expected by the
  Linux EFI stub, and starts the EFI stub with the command line.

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
#include <Library/UefiBootManagerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>

#include <Protocol/DevicePath.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/LoadFile2.h>
#include <Protocol/SimpleFileSystem.h>

#include <Guid/DtPlatformDefaultDtbFile.h>
#include <Guid/FileInfo.h>
#include <Guid/Fdt.h>
#include <Guid/PaganiLinuxBoot.h>

#define LINUX_EFI_INITRD_MEDIA_GUID_VALUE \
  { 0x5568E427, 0x68FC, 0x4F3D, { 0xAC, 0x74, 0xCA, 0x55, 0x52, 0x31, 0xCC, 0x68 } }

#define PAGANI_ESP_KERNEL_PATH    L"\\EFI\\pagani\\kernel.efi"
#define PAGANI_ESP_INITRD_PATH    L"\\EFI\\pagani\\initrd"
#define PAGANI_ESP_CMDLINE_PATH   L"\\EFI\\pagani\\cmdline"
#define PAGANI_ESP_FILE_MAX_SIZE  (512U * 1024U * 1024U)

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
    DEBUG ((EFI_D_ERROR, "PAGANI: initrd LoadFile2 size query 0x%lx\n", mInitrdSize));
    *BufferSize = (UINTN)mInitrdSize;
    return EFI_BUFFER_TOO_SMALL;
  }

  if ((UINT64)*BufferSize < mInitrdSize) {
    DEBUG ((EFI_D_ERROR, "PAGANI: initrd LoadFile2 short buffer 0x%lx < 0x%lx\n",
            (UINT64)*BufferSize, mInitrdSize));
    *BufferSize = (UINTN)mInitrdSize;
    return EFI_BUFFER_TOO_SMALL;
  }

  DEBUG ((EFI_D_ERROR, "PAGANI: initrd LoadFile2 copy 0x%lx bytes -> %p\n",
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
    }

  DEBUG ((EFI_D_ERROR, "PAGANI: initrd LoadFile2 installed status=%r\n", Status));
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
      DEBUG ((EFI_D_ERROR, "PAGANI: FDT blob missing status=%r\n", Status));
    return EFI_NOT_FOUND;
  }

  DEBUG ((EFI_D_ERROR, "PAGANI: FDT blob found ptr=%p size=0x%lx\n", Fdt, (UINT64)FdtSize));

  CopyMem (&Magic, Fdt, sizeof (Magic));
  CopyMem (&TotalSize, (UINT8 *)Fdt + 4, sizeof (TotalSize));
  Magic     = SwapBytes32 (Magic);
  TotalSize = SwapBytes32 (TotalSize);
  if ((Magic != 0xD00DFEEDU) || (TotalSize > FdtSize)) {
      DEBUG ((EFI_D_ERROR, "PAGANI: invalid FDT blob magic=0x%x total=%u fdt=%lu\n",
            Magic, TotalSize, (UINT64)FdtSize));
    FreePool (Fdt);
    return EFI_LOAD_ERROR;
  }

  Status = gBS->InstallConfigurationTable (&gFdtTableGuid, Fdt);
  if (EFI_ERROR (Status)) {
      FreePool (Fdt);
    return Status;
  }

  *FdtOut     = Fdt;
  *FdtSizeOut = FdtSize;
  DEBUG ((EFI_D_ERROR, "PAGANI: FDT config table installed\n"));
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
SetLinuxCommandLineBuffer (
  IN EFI_HANDLE  LinuxHandle,
  IN CONST CHAR8  *Cmdline,
  IN UINTN        CmdlineSize
  )
{
  EFI_STATUS                 Status;
  EFI_LOADED_IMAGE_PROTOCOL  *LoadedImage;
  CHAR16                     *Options;
  UINTN                      Index;

  if ((Cmdline == NULL) || (CmdlineSize == 0)) {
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

  Options = AllocateZeroPool ((CmdlineSize + 1) * sizeof (CHAR16));
  if (Options == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  for (Index = 0; Index < CmdlineSize; Index++) {
    Options[Index] = (CHAR16)(UINT8)Cmdline[Index];
  }

  Options[CmdlineSize] = L'\0';
  LoadedImage->LoadOptions     = Options;
  LoadedImage->LoadOptionsSize = (UINT32)((CmdlineSize + 1) * sizeof (CHAR16));
  DEBUG ((EFI_D_ERROR, "PAGANI: Linux cmdline set (%lu chars)\n", CmdlineSize));
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
ReadEspFile (
  IN  EFI_FILE_PROTOCOL  *Root,
  IN  CONST CHAR16       *Path,
  IN  BOOLEAN            Optional,
  OUT VOID               **DataOut,
  OUT UINTN              *SizeOut
  )
{
  EFI_STATUS       Status;
  EFI_FILE_HANDLE  File;
  EFI_FILE_INFO    *Info;
  UINTN            InfoSize;
  UINT64           FileSize;
  UINTN            TotalRead;
  UINTN            ReadSize;
  VOID             *Buffer;
  UINT8            *Cursor;

  *DataOut = NULL;
  *SizeOut = 0;
  File     = NULL;
  Info     = NULL;
  Buffer   = NULL;

  Status = Root->Open (Root, &File, (CHAR16 *)Path, EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (Status)) {
    if (Optional && (Status == EFI_NOT_FOUND)) {
      return EFI_SUCCESS;
    }

    DEBUG ((EFI_D_ERROR, "PAGANI: open %s failed: %r\n", Path, Status));
    return Status;
  }

  InfoSize = 0;
  Status   = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, NULL);
  if (Status != EFI_BUFFER_TOO_SMALL) {
    DEBUG ((EFI_D_ERROR, "PAGANI: %s GetInfo size query failed: %r\n", Path, Status));
    goto Done;
  }

  Info = AllocatePool (InfoSize);
  if (Info == NULL) {
    Status = EFI_OUT_OF_RESOURCES;
    goto Done;
  }

  Status = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, Info);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "PAGANI: %s GetInfo failed: %r\n", Path, Status));
    goto Done;
  }

  FileSize = Info->FileSize;
  if ((FileSize > PAGANI_ESP_FILE_MAX_SIZE) ||
      ((UINT64)(UINTN)FileSize != FileSize))
  {
    DEBUG ((EFI_D_ERROR, "PAGANI: %s size out of range: 0x%lx\n", Path, FileSize));
    Status = EFI_BAD_BUFFER_SIZE;
    goto Done;
  }

  if (FileSize == 0) {
    *DataOut = NULL;
    *SizeOut = 0;
    Status   = EFI_SUCCESS;
    goto Done;
  }

  Buffer = AllocatePool ((UINTN)FileSize);
  if (Buffer == NULL) {
    Status = EFI_OUT_OF_RESOURCES;
    goto Done;
  }

  TotalRead = 0;
  Cursor    = (UINT8 *)Buffer;
  while (TotalRead < (UINTN)FileSize) {
    ReadSize = (UINTN)FileSize - TotalRead;
    Status   = File->Read (File, &ReadSize, Cursor + TotalRead);
    if (EFI_ERROR (Status) || (ReadSize == 0)) {
      DEBUG ((EFI_D_ERROR, "PAGANI: read %s failed at 0x%lx: %r\n", Path, (UINT64)TotalRead, Status));
      if (!EFI_ERROR (Status)) {
        Status = EFI_DEVICE_ERROR;
      }
      goto Done;
    }

    TotalRead += ReadSize;
  }

  *DataOut = Buffer;
  *SizeOut = (UINTN)FileSize;
  Buffer   = NULL;
  Status   = EFI_SUCCESS;
  DEBUG ((EFI_D_ERROR, "PAGANI: loaded %s (%lu bytes)\n", Path, *SizeOut));

Done:
  if (Buffer != NULL) {
    FreePool (Buffer);
  }

  if (Info != NULL) {
    FreePool (Info);
  }

  if (File != NULL) {
    File->Close (File);
  }

  return Status;
}

STATIC
VOID
TrimCmdline (
  IN VOID   *Data,
  IN UINTN  *Size
  )
{
  CHAR8  *Cmdline;
  UINTN  Length;

  if ((Data == NULL) || (Size == NULL)) {
    return;
  }

  Cmdline = (CHAR8 *)Data;
  Length  = *Size;
  while (Length > 0) {
    if ((Cmdline[Length - 1] == '\0') ||
        (Cmdline[Length - 1] == '\r') ||
        (Cmdline[Length - 1] == '\n') ||
        (Cmdline[Length - 1] == ' ') ||
        (Cmdline[Length - 1] == '\t'))
    {
      Length--;
      continue;
    }

    break;
  }

  *Size = Length;
}

STATIC
EFI_STATUS
LoadEspBootFiles (
  OUT VOID   **KernelOut,
  OUT UINTN  *KernelSizeOut,
  OUT VOID   **InitrdOut,
  OUT UINTN  *InitrdSizeOut,
  OUT VOID   **CmdlineOut,
  OUT UINTN  *CmdlineSizeOut
  )
{
  EFI_STATUS                        Status;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Sfs;
  EFI_FILE_PROTOCOL                 *Root;
  EFI_HANDLE                        *Handles;
  UINTN                             HandleCount;
  UINTN                             Index;

  *KernelOut     = NULL;
  *KernelSizeOut = 0;
  *InitrdOut     = NULL;
  *InitrdSizeOut = 0;
  *CmdlineOut    = NULL;
  *CmdlineSizeOut = 0;

  Handles     = NULL;
  HandleCount = 0;
  Status      = gBS->LocateHandleBuffer (
                      ByProtocol,
                      &gEfiSimpleFileSystemProtocolGuid,
                      NULL,
                      &HandleCount,
                      &Handles
                      );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  DEBUG ((EFI_D_ERROR, "PAGANI: scanning %lu SimpleFileSystem handles for ESP\n", (UINT64)HandleCount));

  for (Index = 0; Index < HandleCount; Index++) {
    Sfs  = NULL;
    Root = NULL;
    Status = gBS->HandleProtocol (
                    Handles[Index],
                    &gEfiSimpleFileSystemProtocolGuid,
                    (VOID **)&Sfs
                    );
    if (EFI_ERROR (Status) || (Sfs == NULL)) {
      continue;
    }

    Status = Sfs->OpenVolume (Sfs, &Root);
    if (EFI_ERROR (Status) || (Root == NULL)) {
      continue;
    }

    Status = ReadEspFile (Root, PAGANI_ESP_KERNEL_PATH, FALSE, KernelOut, KernelSizeOut);
    if (EFI_ERROR (Status)) {
      Root->Close (Root);
      continue;
    }

    Status = ReadEspFile (Root, PAGANI_ESP_INITRD_PATH, TRUE, InitrdOut, InitrdSizeOut);
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR, "PAGANI: optional initrd failed: %r\n", Status));
    }

    Status = ReadEspFile (Root, PAGANI_ESP_CMDLINE_PATH, TRUE, CmdlineOut, CmdlineSizeOut);
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR, "PAGANI: optional cmdline failed: %r\n", Status));
      *CmdlineOut     = NULL;
      *CmdlineSizeOut = 0;
    } else {
      TrimCmdline (*CmdlineOut, CmdlineSizeOut);
    }

    Root->Close (Root);
    break;
  }

  if (Handles != NULL) {
    FreePool (Handles);
  }

  if (*KernelOut != NULL) {
    return EFI_SUCCESS;
  }

  return EFI_NOT_FOUND;
}

STATIC
EFI_STATUS
BootLinuxImage (
  IN EFI_HANDLE       ImageHandle,
  IN VOID             *Kernel,
  IN UINTN            KernelSize,
  IN VOID             *Initrd,
  IN UINTN            InitrdSize,
  IN CONST CHAR8      *Cmdline,
  IN UINTN            CmdlineSize
  )
{
  EFI_STATUS                 Status;
  EFI_HANDLE                 LinuxHandle;
  EFI_LOADED_IMAGE_PROTOCOL  *SelfLoadedImage;
  EFI_DEVICE_PATH_PROTOCOL   *AppPath;
  VOID                       *Fdt;
  UINTN                      FdtSize;

  if ((Kernel == NULL) || (KernelSize == 0)) {
    return EFI_INVALID_PARAMETER;
  }

  Status = InstallMainlineFdt (&Fdt, &FdtSize);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  DEBUG ((EFI_D_ERROR, "PAGANI: FDT installed ptr=%p size=0x%lx\n", Fdt, (UINT64)FdtSize));

  if ((Initrd != NULL) && (InitrdSize != 0)) {
    mInitrdBase = (UINT64)(UINTN)Initrd;
    mInitrdSize = InitrdSize;
    Status      = InstallInitrdLoadFile2 ();
    if (EFI_ERROR (Status)) {
      return Status;
    }

    DEBUG ((EFI_D_ERROR, "PAGANI: initrd set base=0x%lx size=0x%lx\n", mInitrdBase, mInitrdSize));
  }

  LinuxHandle     = NULL;
  SelfLoadedImage = NULL;
  AppPath         = &mEndDevicePath;
  Status          = gBS->HandleProtocol (
                          ImageHandle,
                          &gEfiLoadedImageProtocolGuid,
                          (VOID **)&SelfLoadedImage
                          );
  if (!EFI_ERROR (Status) && (SelfLoadedImage != NULL) && (SelfLoadedImage->FilePath != NULL)) {
    AppPath = SelfLoadedImage->FilePath;
  }

  DEBUG ((EFI_D_ERROR, "PAGANI: LoadImage begin app_path=%p self_status=%r\n", AppPath, Status));
  Status      = gBS->LoadImage (
                      FALSE,
                      ImageHandle,
                      AppPath,
                      Kernel,
                      KernelSize,
                      &LinuxHandle
                      );
  if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR, "PAGANI: LoadImage failed status=%r\n", Status));
    return Status;
  }

  DEBUG ((EFI_D_ERROR, "PAGANI: LoadImage ok handle=%p\n", LinuxHandle));
  Status = SetLinuxCommandLineBuffer (LinuxHandle, Cmdline, CmdlineSize);
  if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR, "PAGANI: cmdline failed status=%r\n", Status));
    gBS->UnloadImage (LinuxHandle);
    return Status;
  }

  DEBUG ((EFI_D_ERROR, "PAGANI: StartImage begin\n"));

  Status = gBS->StartImage (LinuxHandle, NULL, NULL);
  DEBUG ((EFI_D_ERROR, "PAGANI: StartImage returned status=%r\n", Status));
  return Status;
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
  VOID                          *Kernel;
  UINTN                         KernelSize;
  VOID                          *Initrd;
  UINTN                         InitrdSize;
  VOID                          *Cmdline;
  UINTN                         CmdlineSize;

  DEBUG ((EFI_D_ERROR, "PAGANI: app start (ESP-first)\n"));

  Kernel     = NULL;
  KernelSize = 0;
  Initrd     = NULL;
  InitrdSize = 0;
  Cmdline    = NULL;
  CmdlineSize = 0;

  GuidHob = GetFirstGuidHob (&gPaganiEmbeddedPayloadHobGuid);

  Status = LoadEspBootFiles (
             &Kernel,
             &KernelSize,
             &Initrd,
             &InitrdSize,
             &Cmdline,
             &CmdlineSize
             );
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "PAGANI: ESP scan failed: %r\n", Status));
    if (GuidHob == NULL) {
      DEBUG ((EFI_D_ERROR, "PAGANI: no embedded payload; connecting all controllers and retrying ESP\n"));
      EfiBootManagerConnectAll ();
      Status = LoadEspBootFiles (
                 &Kernel,
                 &KernelSize,
                 &Initrd,
                 &InitrdSize,
                 &Cmdline,
                 &CmdlineSize
                 );
    }
  }

  if (!EFI_ERROR (Status) && (Kernel != NULL) && (KernelSize != 0)) {
    if ((KernelSize < 2) ||
        (((UINT8 *)Kernel)[0] != 'M') ||
        (((UINT8 *)Kernel)[1] != 'Z'))
    {
      DEBUG ((EFI_D_ERROR, "PAGANI: ESP kernel.efi is not a PE/EFI image\n"));
      return EFI_LOAD_ERROR;
    }

    DEBUG ((EFI_D_ERROR, "PAGANI: booting from ESP kernel=0x%lx initrd=%lu cmdline=%lu\n",
            (UINT64)KernelSize, (UINT64)InitrdSize, (UINT64)CmdlineSize));
    return BootLinuxImage (
             ImageHandle,
             Kernel,
             KernelSize,
             Initrd,
             InitrdSize,
             (CONST CHAR8 *)Cmdline,
             CmdlineSize
             );
  }

  if (GuidHob == NULL) {
    DEBUG ((EFI_D_ERROR, "PAGANI: no ESP boot files and payload HOB missing\n"));
    return EFI_NOT_FOUND;
  }

  PayloadHob = (PAGANI_EMBEDDED_PAYLOAD_HOB *)GET_GUID_HOB_DATA (GuidHob);
  if ((PayloadHob->Base == 0) || (PayloadHob->Size < sizeof (PAGANI_LINUX_PAYLOAD_HEADER))) {
      DEBUG ((EFI_D_ERROR, "PAGANI: invalid payload HOB base=0x%lx size=0x%lx\n",
            PayloadHob->Base, PayloadHob->Size));
    return EFI_LOAD_ERROR;
  }

  DEBUG ((EFI_D_ERROR, "PAGANI: falling back to payload HOB base=0x%lx size=0x%lx\n",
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
      DEBUG ((EFI_D_ERROR, "PAGANI: bad payload header magic=0x%lx ver=%u hdr=%u total=0x%lx\n",
            Header->Magic, Header->Version, Header->HeaderSize, Header->TotalSize));
    return EFI_LOAD_ERROR;
  }

  if ((Header->ImageSize == 0) ||
      !RangeValid (Header->TotalSize, Header->ImageOffset, Header->ImageSize) ||
      !RangeValid (Header->TotalSize, Header->InitrdOffset, Header->InitrdSize) ||
      !RangeValid (Header->TotalSize, Header->CmdlineOffset, Header->CmdlineSize))
  {
      DEBUG ((EFI_D_ERROR, "PAGANI: payload ranges invalid\n"));
    return EFI_LOAD_ERROR;
  }

  return BootLinuxImage (
           ImageHandle,
           (VOID *)(UINTN)(PayloadBase + Header->ImageOffset),
           (UINTN)Header->ImageSize,
           (Header->InitrdSize != 0) ? (VOID *)(UINTN)(PayloadBase + Header->InitrdOffset) : NULL,
           (UINTN)Header->InitrdSize,
           (Header->CmdlineSize != 0) ? (CONST CHAR8 *)(UINTN)(PayloadBase + Header->CmdlineOffset) : NULL,
           (UINTN)Header->CmdlineSize
           );
}
