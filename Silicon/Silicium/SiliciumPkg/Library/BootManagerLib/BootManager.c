/**
  Copyright (C) DuoWoA authors. All rights reserved.
  Copyright (C) Microsoft Corporation. All rights reserved.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/PcdLib.h>
#include <Library/DebugLib.h>
#include <Library/AcpiTableUpdateLib.h>
#include <Library/DeviceBootManagerLib.h>
#include <Library/PlatformBootManagerLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/SecureBootHandlerLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/MsBootOptionsLib.h>
#include <Library/BootGraphicsLib.h>
#include <Library/BootGraphics.h>
#include <Library/DxeServicesLib.h>
#include <Library/PrintLib.h>

#include <Configuration/BootDevices.h>
#include <Guid/PaganiLinuxBoot.h>

#include "BootManager.h"

//
// Global Variables
//
STATIC UINTN XPos = 0;
STATIC UINTN YPos = 0;

//
// BDS Combo Message
//
STATIC CONST CHAR8 *ComboMessage = "[Volume Up] Boot Manager";

STATIC EFI_DEVICE_PATH_PROTOCOL mDirectEndDevicePath = {
  END_DEVICE_PATH_TYPE,
  END_ENTIRE_DEVICE_PATH_SUBTYPE,
  {
    (UINT8)(END_DEVICE_PATH_LENGTH),
    (UINT8)((END_DEVICE_PATH_LENGTH) >> 8)
  }
};

VOID
EFIAPI
PlatformBootManagerBeforeConsole ()
{
  DEBUG ((EFI_D_ERROR, "PAGANI_M51: BeforeConsole start\n"));
  // Signal End Of DXE
  EfiEventGroupSignal (&gEfiEndOfDxeEventGroupGuid);

  // Dispatch Deferred Images
  EfiBootManagerDispatchDeferredImages ();

  // Register Boot Options
  MsBootOptionsLibRegisterDefaultBootOptions ();

  // Register Console Variables
  EfiBootManagerUpdateConsoleVariable (ConIn,  (EFI_DEVICE_PATH_PROTOCOL *)&KeypadDevicePath,  NULL);
  EfiBootManagerUpdateConsoleVariable (ConIn,  (EFI_DEVICE_PATH_PROTOCOL *)&UsbKeyboardDevicePath, NULL);
  EfiBootManagerUpdateConsoleVariable (ConOut, (EFI_DEVICE_PATH_PROTOCOL *)&DisplayDevicePath, NULL);
  EfiBootManagerUpdateConsoleVariable (ErrOut, (EFI_DEVICE_PATH_PROTOCOL *)&DisplayDevicePath, NULL);

  // Execute Secondary Before Console
  DeviceBootManagerBeforeConsole (NULL, NULL);

  // Initialise USB controller
  EfiEventGroupSignal (&gUsbControllerInitGuid);
  DEBUG ((EFI_D_ERROR, "PAGANI_M51: BeforeConsole done\n"));
}

VOID
PostGopSetup (OUT EFI_GRAPHICS_OUTPUT_PROTOCOL **GopProtocol)
{
  EFI_STATUS                    Status;
  EFI_GRAPHICS_OUTPUT_PROTOCOL *LocalGopProtocol;

  // Verify Parameters
  if (GopProtocol == NULL) {
    return;
  }

  // Locate GOP Protocol
  Status = gBS->HandleProtocol (gST->ConsoleOutHandle, &gEfiGraphicsOutputProtocolGuid, (VOID *)&LocalGopProtocol);
  if (EFI_ERROR (Status) && Status != EFI_UNSUPPORTED) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Locate GOP Protocol from Handle! Status = %r\n", __FUNCTION__, Status));
    return;
  }

  // Check Status
  if (Status == EFI_UNSUPPORTED) {
    // Locate GOP Protocol
    Status = gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID *)&LocalGopProtocol);
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR, "%a: Failed to Locate GOP Protocol! Status = %r\n", __FUNCTION__, Status));
      return;
    }

    // Install GOP Protocol
    Status = gBS->InstallProtocolInterface (&gST->ConsoleOutHandle, &gEfiGraphicsOutputProtocolGuid, EFI_NATIVE_INTERFACE, LocalGopProtocol);
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR, "%a: Failed to Install GOP Protocol onto \"ConsoleOutHandle\"! Status = %r\n", __FUNCTION__, Status));
    }
  }

  // Pass GOP Protocol
  *GopProtocol = LocalGopProtocol;
}

VOID
EFIAPI
PlatformBootManagerAfterConsole ()
{
  EFI_STATUS                    Status      = EFI_SUCCESS;
  EFI_GRAPHICS_OUTPUT_PROTOCOL *GopProtocol = NULL;

  DEBUG ((EFI_D_ERROR, "PAGANI_M51: AfterConsole start\n"));

  // Post Setup GOP
  PostGopSetup (&GopProtocol);

  // Display Boot Logo
  Status = DisplayBootGraphic (BG_SYSTEM_LOGO);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Display Boot Logo! Status = %r\n", __FUNCTION__, Status));
  }
  DEBUG ((EFI_D_ERROR, "PAGANI_M51: logo displayed status=%r\n", Status));

  // M5.1i diagnostic: M5.1h stopped between the logo marker and this point.
  // Bypass the post-logo UI/keypad/event-group callbacks for this run and go
  // straight to the direct PaganiLinuxBoot attempt below.  Keep explicit
  // markers so the screen shows whether this point is reached.
  DEBUG ((EFI_D_ERROR, "PAGANI_M51: post-logo bypass key/deviceBM\n"));
  /* M5.1i bypassed:
  Status = RegisterKeyCallback ((EFI_DEVICE_PATH_PROTOCOL *)&KeypadDevicePath);
  if (!EFI_ERROR (Status) && GopProtocol != NULL) {
    UINT32 ScreenWidth  = GopProtocol->Mode->Info->HorizontalResolution;
    UINT32 ScreenHeight = GopProtocol->Mode->Info->VerticalResolution;
    XPos = (ScreenWidth - AsciiStrLen (ComboMessage) * EFI_GLYPH_WIDTH) / 2;
    YPos = ScreenHeight * 48 / 50;
  }
  DeviceBootManagerAfterConsole ();
  */
  DEBUG ((EFI_D_ERROR, "PAGANI_M51: AfterConsole done (bypassed)\n"));

  // M5.1h diagnostic: bypass BDS boot options / variables / MsBootPolicy and
  // directly load + start PaganiLinuxBoot from the FV.
  {
    EFI_STATUS  DirectStatus;
    VOID        *AppBuffer;
    UINTN       AppSize;
    EFI_HANDLE  DirectHandle;

    AppBuffer    = NULL;
    AppSize      = 0;
    DirectHandle = NULL;

    DEBUG ((EFI_D_ERROR, "PAGANI_M51: direct app section begin\n"));
    DirectStatus = GetSectionFromAnyFv (
                     &gPaganiLinuxBootAppFileGuid,
                     EFI_SECTION_PE32,
                     0,
                     &AppBuffer,
                     &AppSize
                     );
    DEBUG ((EFI_D_ERROR, "PAGANI_M51: direct app section status=%r size=0x%lx\n",
            DirectStatus, (UINT64)AppSize));
    if (!EFI_ERROR (DirectStatus) && (AppBuffer != NULL)) {
      DirectStatus = gBS->LoadImage (
                           FALSE,
                           gImageHandle,
                           &mDirectEndDevicePath,
                           AppBuffer,
                           AppSize,
                           &DirectHandle
                           );
      DEBUG ((EFI_D_ERROR, "PAGANI_M51: direct app LoadImage status=%r handle=%p\n",
              DirectStatus, DirectHandle));
      if (!EFI_ERROR (DirectStatus)) {
        DEBUG ((EFI_D_ERROR, "PAGANI_M51: direct app StartImage begin handle=%p\n",
                DirectHandle));
        DirectStatus = gBS->StartImage (DirectHandle, NULL, NULL);
        DEBUG ((EFI_D_ERROR, "PAGANI_M51: direct app StartImage returned status=%r\n",
                DirectStatus));
      }
      FreePool (AppBuffer);
    }
    DEBUG ((EFI_D_ERROR, "PAGANI_M51: direct app attempt finished status=%r\n",
            DirectStatus));
  }
}

VOID
EFIAPI
PlatformBootManagerOnDemandConInConnect ()
{
  // Execute Secondary On Demand
  DeviceBootManagerOnDemandConInConnect ();
}

VOID
EFIAPI
PlatformBootManagerProcessBootCompletion (OUT EFI_BOOT_MANAGER_LOAD_OPTION *BootOption)
{
  return;
}

VOID
EFIAPI
PlatformBootManagerPriorityBoot (IN OUT UINT16 **BootNext)
{
  EFI_STATUS                   Status;
  EFI_BOOT_MANAGER_LOAD_OPTION LoadOption;
  BOOLEAN                      BootManagerFlag;

  // Unregister Key Callback
  UnregisterKeyCallback ();

  // Get Boot Manager Flag
  BootManagerFlag = EnterBootManager ();
  if (BootManagerFlag == FALSE) {
    return;
  }

  // Get Boot Manager Load Option
  Status = MsBootOptionsLibGetBootManagerMenu (&LoadOption, NULL);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to get Boot Manager Load Option! Status = %r", __FUNCTION__, Status));
    return;
  }

  // Execute Boot Manager Load Option
  EfiBootManagerBoot           (&LoadOption);
  EfiBootManagerFreeLoadOption (&LoadOption);
}

VOID
EFIAPI
PlatformBootManagerWaitCallback (IN UINT16 TimeoutRemain)
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL Color;

  // Verify Combo Message Position
  if (XPos == 0 && YPos == 0) {
    return;
  }

  // Get Timeout Time
  UINT16 Timeout = PcdGet16 (PcdPlatformBootTimeOut);

  if (TimeoutRemain == 0) {
    DEBUG ((EFI_D_ERROR, "PAGANI_M51: BDS wait timeout\n"));
  }

  // Check Remaining Timeout
  if (TimeoutRemain == Timeout || TimeoutRemain == 0) {
    // Set Draw Color
    UINT8 DrawColor = (TimeoutRemain == Timeout) ? 0xFF : 0x00;

    // Set GOP Draw Color
    Color.Red = Color.Green = Color.Blue = DrawColor;

    // Print Combo Message
    AsciiPrintXY (XPos, YPos, &Color, NULL, ComboMessage);
  }
}

VOID
EFIAPI
PlatformBootManagerUnableToBoot ()
{
  EFI_STATUS Status;

  DEBUG ((EFI_D_ERROR, "PAGANI_M51: UnableToBoot start\n"));

  // Execute Secondary Unable To Boot
  DeviceBootManagerUnableToBoot ();

  // M5.1g diagnostic hold: keep the debug markers on screen instead of drawing
  // the black NO_BOOT_OS graphic, stalling 10s and shutting down, so the last
  // boot stage can be photographed after the run.
  DEBUG ((EFI_D_ERROR, "PAGANI_M51: UnableToBoot diagnostic hold\n"));
  for (;;) {
    gBS->Stall (1000000);
  }

  // Display No Boot OS Logo
  Status = DisplayBootGraphic (BG_NO_BOOT_OS);
  DEBUG ((EFI_D_ERROR, "PAGANI_M51: NO_BOOT_OS logo status=%r\n", Status));
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Display No Boot OS Logo! Status = %r\n", __FUNCTION__, Status));
    Print (L"No Operating System Found! Please make sure that an OS is Installed.\n");
  }

  // Wait 10s
  DEBUG ((EFI_D_ERROR, "PAGANI_M51: UnableToBoot stall 10s start\n"));
  gBS->Stall (10000000);
  DEBUG ((EFI_D_ERROR, "PAGANI_M51: UnableToBoot stall 10s done\n"));

  // Shutdown
  DEBUG ((EFI_D_ERROR, "PAGANI_M51: ResetSystem shutdown\n"));
  gRT->ResetSystem (EfiResetShutdown, EFI_SUCCESS, 0, NULL);

  // Do Cpu Dead Loop
  CpuDeadLoop ();
}

VOID
EFIAPI
PlatformBootManagerBdsEntry ()
{
  EFI_STATUS Status;

  // Setup Secure Boot
  Status = SetupSecureBoot ();
  ASSERT_EFI_ERROR (Status);

  // Update ACPI Tables
  UpdateAcpiTables ();

  // Execute Secondary BDS Entry
  DeviceBootManagerBdsEntry ();
}
