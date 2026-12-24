/** @file
  Shared definitions for the pagani RAM-only Linux boot path.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#pragma once

#include <Uefi/UefiBaseType.h>

#define PAGANI_EMBEDDED_PAYLOAD_MAGIC    0x584E4C4E41474150ULL /* "PAGANLNX" */
#define PAGANI_LINUX_PAYLOAD_VERSION     1U

typedef struct {
  UINT64    Base;
  UINT64    Size;
} PAGANI_EMBEDDED_PAYLOAD_HOB;

typedef struct {
  UINT64    Magic;
  UINT32    Version;
  UINT32    HeaderSize;
  UINT64    ImageOffset;
  UINT64    ImageSize;
  UINT64    InitrdOffset;
  UINT64    InitrdSize;
  UINT64    CmdlineOffset;
  UINT64    CmdlineSize;
  UINT64    TotalSize;
} PAGANI_LINUX_PAYLOAD_HEADER;

extern EFI_GUID  gPaganiEmbeddedPayloadHobGuid;
extern EFI_GUID  gPaganiLinuxBootAppFileGuid;
