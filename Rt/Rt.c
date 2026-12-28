/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  Rt - runtime support for the UEFI build, which has no C library.

  Provides the C functions the compiler calls on its own, and pool memory
  and CRC-32 from the boot services.
*/

#include <stddef.h>
#include <stdint.h>

#include "Base/Memory.h"
#include "Efi/Efi.h"

// The compiler calls the memory functions for struct copies and clears.
// __chkstk is the Windows ABI's stack probe for large frames. UEFI gives
// the whole stack at once, so it can just return. Objects that use floating
// point reference _fltused.

// edk2's copy and fill loops, from MdePkg's BaseMemoryLib. They work eight
// bytes at a time on aligned buffers, and the copy allows overlaps.
VOID *EFIAPI
InternalMemCopyMem (
  OUT VOID      *Destination,
  IN CONST VOID *Source,
  IN UINTN       Length
);

VOID *EFIAPI
InternalMemSetMem (
  OUT VOID *Buffer,
  IN UINTN  Length,
  IN UINT8  Value
);

// InternalMemSetMem calls this.
UINT64 EFIAPI
LShiftU64 (
  IN UINT64 Operand,
  IN UINTN  Count
)
{
  return Operand << Count;
}

void *
memcpy (
  void       *Destination,
  const void *Source,
  size_t      Length
)
{
  return InternalMemCopyMem (Destination, Source, Length);
}

void *
memmove (
  void       *Destination,
  const void *Source,
  size_t      Length
)
{
  return InternalMemCopyMem (Destination, Source, Length);
}

void *
memset (
  void  *Buffer,
  int    Value,
  size_t Length
)
{
  return InternalMemSetMem (Buffer, Length, (UINT8)Value);
}

int
memcmp (
  const void *A,
  const void *B,
  size_t      N
)
{
  const uint8_t *X = A;
  const uint8_t *Y = B;
  for (; N; N--, X++, Y++) {
    if (*X != *Y) {
      return *X - *Y;
    }
  }
  return 0;
}

__attribute__ ((naked)) void
__chkstk (void)
{
  __asm__ volatile ("ret");
}

int _fltused;

// Each block starts with a header holding its size, for ResizePool.

#define HEADER 16

VOID *
AllocatePool (IN UINTN Size)
{
  UINT8 *Block;

  if (EFI_ERROR (
        gBS->AllocatePool (EfiBootServicesData, Size + HEADER, (VOID **)&Block)
      )) {
    return NULL;
  }
  *(UINTN *)Block = Size;
  return Block + HEADER;
}

VOID
FreePool (IN VOID *Buffer OPTIONAL)
{
  if (Buffer) {
    gBS->FreePool ((UINT8 *)Buffer - HEADER);
  }
}

VOID *
AllocateZeroArray (
  IN UINTN Count,
  IN UINTN Size
)
{
  UINT8 *Buffer;

  if (Size && Count > (UINTN)-1 / Size) {
    return NULL;
  }
  Buffer = AllocatePool (Count * Size);
  if (Buffer) {
    __builtin_memset (Buffer, 0, Count * Size);
  }
  return Buffer;
}

VOID *
ResizePool (
  IN VOID *Buffer OPTIONAL,
  IN UINTN Size
)
{
  UINT8 *Moved = AllocatePool (Size);
  UINTN  OldSize;

  if (!Buffer || !Moved) {
    return Moved;
  }
  OldSize = *(UINTN *)((UINT8 *)Buffer - HEADER);
  __builtin_memcpy (Moved, Buffer, OldSize < Size ? OldSize : Size);
  FreePool (Buffer);
  return Moved;
}

UINT32
CalculateCrc32 (
  IN CONST VOID *Buffer,
  IN UINTN       Length
)
{
  UINT32 Crc = 0;

  // The boot service refuses an empty buffer, whose CRC is 0.
  if (!Length ||
      EFI_ERROR (gBS->CalculateCrc32 ((VOID *)Buffer, Length, &Crc))) {
    return 0;
  }
  return Crc;
}
