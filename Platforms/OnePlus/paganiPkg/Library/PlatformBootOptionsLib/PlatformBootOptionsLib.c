/** @file
  Pagani platform boot options.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PlatformBootOptionsLib.h>
#include <Guid/PaganiLinuxBoot.h>

STATIC EFI_PLATFORM_BOOT_OPTION  mPlatformBootOptions[] = {
  { L"Pagani Linux (RAM)", &gPaganiLinuxBootAppFileGuid, LOAD_OPTION_ACTIVE }
};

VOID
EFIAPI
GetPlatformBootOptions (
  OUT EFI_PLATFORM_BOOT_OPTION  **BootOption,
  OUT UINT8                     *BootOptionCount
  )
{
  EFI_PLATFORM_BOOT_OPTION  *Copy;

  *BootOption      = NULL;
  *BootOptionCount = 0;

  // MsBootOptionsLib frees the returned array with FreePool(), so hand back
  // a heap-allocated copy rather than the static template.
  Copy = AllocateCopyPool (sizeof (mPlatformBootOptions), mPlatformBootOptions);
  if (Copy == NULL) {
    return;
  }

  *BootOption      = Copy;
  *BootOptionCount = (UINT8)ARRAY_SIZE (mPlatformBootOptions);
}
