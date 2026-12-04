/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  UsbStorage - userdata or the SD card as a USB drive (Efi/UsbStorage.h).

  The host sends a Command Block Wrapper (CBW) on bulk OUT, data moves on
  bulk OUT or IN, and the device answers with a Command Status Wrapper (CSW)
  on bulk IN. Each command runs to its end with the transfers waited for in
  turn, so a command is never left half done between polls. With two data
  buffers, the drive works while USB moves data: a read's next piece is
  read while this one goes out, and a write's data goes to the drive while
  the next arrives. So the last piece of a write is acknowledged before it
  is on the drive (the write cache is on); it is written before any other
  command, on a flush or stop, and once the host goes quiet.

  Where the host asks for more data than a command has, the rest is filled
  with zeros, and where it sends more than a command takes, the rest is read
  and dropped (both allowed by the Bulk-Only Transport spec, 6.7), so the
  bulk endpoints are never stalled. XBL passes class requests on endpoint 0
  on to us; GET MAX LUN is answered, and the rest are left alone.
*/

#include "Efi/UsbStorage.h"

#include "Base/Buffer.h"
#include "Base/Memory.h"
#include "Base/Print.h"
#include "Base/Text.h"
#include "Efi/Files.h"
#include "Efi/NestedDisk.h"

#include <Protocol/EFIUsbDevice.h>

extern EFI_GUID gQcomTokenSpaceGuid;

// XBL's USB device protocol, which fastboot uses.
STATIC EFI_GUID mUsbDeviceGuid = {
  0xd9d9ce48,
  0x44b8,
  0x4f49,
  {0x8e, 0x3e, 0x2a, 0x3b, 0x92, 0x7d, 0xc6, 0xc1}};
// Signalled before StartEx, as fastboot does, so XBL sets the controller up
// for device mode.
STATIC EFI_GUID mInitUsbControllerGuid = {
  0x1c0cffce,
  0xfc8d,
  0x4e44,
  {0x8c, 0x78, 0x9c, 0x9e, 0x5b, 0x53, 0x0d, 0x36}};

#define EP_OUT 0x01
#define EP_IN  0x81
// The control endpoint's IN direction, for class request replies.
#define EP0_IN  0x80
#define EP0_OUT 0x00

// Bytes moved per transfer and per block read or write.
#define CHUNK (1u << 20)
// How long one transfer may wait for the host.
#define XFER_TIMEOUT_MS 10000

#define CBW_SIGNATURE 0x43425355u // "USBC"
#define CSW_SIGNATURE 0x53425355u // "USBS"
#define CBW_SIZE      31
#define CSW_SIZE      13
// The CBW is received into a buffer this big, so a host sending too much
// can't overrun it. A whole packet at high speed and at SuperSpeed.
#define CBW_RX 1024
// A write left pending goes to the drive once the host is quiet this long.
#define PENDING_IDLE_MS 20
// Characters of the serial number INQUIRY reports.
#define VPD_SERIAL 16

#define CSW_GOOD   0
#define CSW_FAILED 1
#define CSW_PHASE  2

// Descriptors. The ids are the Linux mass storage gadget's (NetChip's
// vendor id), which hosts bind by the interface class anyway; fastboot's
// would pick up a driver bound to it on Windows.

#define USB_VID 0x0525
#define USB_PID 0xa4a5

STATIC UINT8 mDeviceDesc[18] = {
  18,
  0x01,
  0x10,
  0x02, // bcdUSB 2.1, for the BOS
  0x00,
  0x00,
  0x00,
  64,
  USB_VID & 0xff,
  USB_VID >> 8,
  USB_PID & 0xff,
  USB_PID >> 8,
  0x00,
  0x01, // bcdDevice 1.0
  1,
  2,
  0, // manufacturer, product, no serial
  1,
};

STATIC UINT8 mSsDeviceDesc[18] = {
  18,
  0x01,
  0x00,
  0x03, // bcdUSB 3.0, 3.1 with SuperSpeedPlus
  0x00,
  0x00,
  0x00,
  9, // 512-byte control packets
  USB_VID & 0xff,
  USB_VID >> 8,
  USB_PID & 0xff,
  USB_PID >> 8,
  0x00,
  0x01,
  1,
  2,
  0,
  1,
};

STATIC UINT8 mQualifierDesc[10] = {10, 0x06, 0x00, 0x02, 0, 0, 0, 64, 1, 0};

// Configuration, interface (mass storage, SCSI, Bulk-Only), bulk IN, bulk
// OUT.
STATIC UINT8 mHsConfig[32] = {
  9,    0x02, 32, 0,    1,    1,      0,    0x80, 0x50, 9,     0x04,
  0,    0,    2,  0x08, 0x06, 0x50,   0,    7,    0x05, EP_IN, 0x02,
  0x00, 0x02, 0,  7,    0x05, EP_OUT, 0x02, 0x00, 0x02, 0,
};

// The same at SuperSpeed, each endpoint with its companion (burst of 4, as
// fastboot has).
STATIC UINT8 mSsConfig[44] = {
  9,      0x02, 44,   0,    1,    1,    0,    0x80, 0x10, 9,     0x04,
  0,      0,    2,    0x08, 0x06, 0x50, 0,    7,    0x05, EP_IN, 0x02,
  0x00,   0x04, 0,    6,    0x30, 4,    0,    0,    0,    7,     0x05,
  EP_OUT, 0x02, 0x00, 0x04, 0,    6,    0x30, 4,    0,    0,     0,
};

// Fastboot's binary object store: USB 2.0 extension (LPM), SuperSpeed and
// SuperSpeedPlus capabilities.
STATIC UINT8 mBos[42] = {
  5,  0x0f, 42,   0,    3,    7,    0x10, 0x02, 0x06, 0,    0,
  0,  10,   0x10, 0x03, 0x00, 0x0e, 0x00, 0x01, 0x07, 0x65, 0x00,
  20, 0x10, 0x0a, 0x00, 0x01, 0,    0,    0,    0x00, 0x11, 0,
  0,  0x30, 0x40, 0x0a, 0x00, 0xb0, 0x40, 0x0a, 0x00,
};

STATIC UINT8 mStr0[4] = {4, 0x03, 0x09, 0x04};
STATIC UINT8 mStrManufacturer[2 + 2 * 7];
STATIC UINT8 mStrProduct[2 + 2 * 16];

STATIC VOID                      *mHsConfigs[1] = {mHsConfig};
STATIC VOID                      *mSsConfigs[1] = {mSsConfig};
STATIC EFI_USB_STRING_DESCRIPTOR *mStrings[3];
STATIC USB_DEVICE_DESCRIPTOR_SET  mDescSet;

// State

STATIC LOG_SINK mLog;
// What is shared: "userdata" or "SD card", and the USB product name.
STATIC CONST CHAR8             *mName    = "userdata";
STATIC CONST CHAR8             *mProduct = "OpenABL userdata";
STATIC BOOLEAN                  mSdCard;
STATIC CHAR8                    mLunName[16];
STATIC CHAR8                    mLunProduct[24];
STATIC EFI_USB_DEVICE_PROTOCOL *mUsb;
STATIC EFI_HANDLE               mHandle;
STATIC EFI_BLOCK_IO_PROTOCOL   *mBlockIo;
STATIC BOOLEAN                  mActive;
// Native block size, the size the host is given, and the host's last LBA.
STATIC UINT32 mNative;
STATIC UINT32 mLogical;
STATIC UINT64 mLast;
// Bytes per data chunk: CHUNK, less two native blocks when blocks are split,
// so a chunk rounded out to whole blocks still fits mBounce.
STATIC UINT32 mChunk;
// CBW and CSW; command data; whole blocks around a split one.
STATIC UINT8  *mSmall;
STATIC UINT8  *mData;
STATIC BOOLEAN mDataPages;
STATIC UINT8  *mBounce;
// A second data buffer, so USB and the drive work at once: a write's data
// waits here for the drive while the next arrives in mData, and a read's
// next piece is read here while mData goes out. NULL if it couldn't be had,
// and then they take turns.
STATIC UINT8  *mSpare;
STATIC BOOLEAN mSparePages;
// A write whose data was received and acknowledged (the write cache is on)
// but isn't on the drive yet: mPendingLength bytes in mSpare, at byte
// mPendingOffset. It goes to the drive while the next data arrives, before
// any other command, on a flush, and once the host is idle.
STATIC UINTN  mPendingLength;
STATIC UINT64 mPendingOffset;
// When the host last sent a command, for the idle check.
STATIC UINT64 mLastCommand;
// A pending write failed; the next command reports it.
STATIC BOOLEAN mWriteFailed;
// A read's next piece, read into mSpare while mData goes out.
STATIC UINT64     mAheadOffset;
STATIC UINTN      mAheadLength;
STATIC EFI_STATUS mAheadStatus;

STATIC BOOLEAN mConnected;
STATIC BOOLEAN mCbwQueued;
STATIC BOOLEAN mNeedCbw;
STATIC BOOLEAN mEjected;
// GET MAX LUN's reply is on its way; its status stage follows it.
STATIC BOOLEAN mMaxLunSent;
// Written since the last flush.
STATIC BOOLEAN mDirty;
// The sense data REQUEST SENSE returns.
STATIC UINT8 mSenseKey, mAsc, mAscq;

// Byte order

STATIC UINT16
Be16 (IN CONST UINT8 *P)
{
  return (UINT16)((P[0] << 8) | P[1]);
}

STATIC UINT32
Be32 (IN CONST UINT8 *P)
{
  return ((UINT32)P[0] << 24) | ((UINT32)P[1] << 16) | ((UINT32)P[2] << 8) |
         P[3];
}

STATIC UINT64
Be64 (IN CONST UINT8 *P)
{
  return ((UINT64)Be32 (P) << 32) | Be32 (P + 4);
}

STATIC VOID
PutBe32 (
  OUT UINT8 *P,
  IN UINT32  V
)
{
  P[0] = (UINT8)(V >> 24);
  P[1] = (UINT8)(V >> 16);
  P[2] = (UINT8)(V >> 8);
  P[3] = (UINT8)V;
}

STATIC VOID
PutBe64 (
  OUT UINT8 *P,
  IN UINT64  V
)
{
  PutBe32 (P, (UINT32)(V >> 32));
  PutBe32 (P + 4, (UINT32)V);
}

STATIC UINT32
Le32 (IN CONST UINT8 *P)
{
  return P[0] | ((UINT32)P[1] << 8) | ((UINT32)P[2] << 16) |
         ((UINT32)P[3] << 24);
}

STATIC VOID
PutLe32 (
  OUT UINT8 *P,
  IN UINT32  V
)
{
  P[0] = (UINT8)V;
  P[1] = (UINT8)(V >> 8);
  P[2] = (UINT8)(V >> 16);
  P[3] = (UINT8)(V >> 24);
}

STATIC UINT64
Min64 (
  IN UINT64 A,
  IN UINT64 B
)
{
  return A < B ? A : B;
}

// Finding the drive

// Returns userdata's handle on internal storage, or NULL.
STATIC EFI_HANDLE
FindUserdata (VOID)
{
  EFI_HANDLE *Handles;
  EFI_HANDLE  Found = NULL;
  UINTN       Count = LocateHandles (&gEfiBlockIoProtocolGuid, &Handles);

  for (UINTN Index = 0; Index < Count && !Found; Index++) {
    EFI_BLOCK_IO_PROTOCOL *P =
      GetProtocol (Handles[Index], &gEfiBlockIoProtocolGuid);
    CHAR8 *Name;

    if (!P || !P->Media->LogicalPartition || P->Media->RemovableMedia ||
        !P->Media->MediaPresent) {
      continue;
    }
    Name = FilesPartitionName (Handles[Index]);
    if (Name && AsciiStrEq (Name, "userdata")) {
      Found = Handles[Index];
    }
    FreePool (Name);
  }
  if (Handles) {
    gBS->FreePool (Handles);
  }
  return Found;
}

// Returns the SD card's whole disk, or NULL: a removable raw disk with
// media, on an SD path and not a USB one.
STATIC EFI_HANDLE
FindSdCard (VOID)
{
  EFI_HANDLE *Handles;
  EFI_HANDLE  Found = NULL;
  UINTN       Count = LocateHandles (&gEfiBlockIoProtocolGuid, &Handles);

  for (UINTN Index = 0; Index < Count && !Found; Index++) {
    EFI_BLOCK_IO_PROTOCOL *P =
      GetProtocol (Handles[Index], &gEfiBlockIoProtocolGuid);
    BOOT_SOURCE_MEDIUM Medium;

    if (!P || P->Media->LogicalPartition || !P->Media->RemovableMedia ||
        !P->Media->MediaPresent) {
      continue;
    }
    Medium = VolumesMedium (Handles[Index]);
    if (Medium.External && !Medium.Usb) {
      Found = Handles[Index];
    }
  }
  if (Handles) {
    gBS->FreePool (Handles);
  }
  return Found;
}

// Returns internal storage's LUN Lun, or NULL: the Lun-th fixed, writable
// raw disk with media. Read-only ones, such as the nested image's disk, are
// left out.
STATIC EFI_HANDLE
FindLun (
  IN UINTN    Lun,
  OUT UINT64 *Bytes OPTIONAL
)
{
  EFI_HANDLE *Handles;
  EFI_HANDLE  Found = NULL;
  UINTN       Count = LocateHandles (&gEfiBlockIoProtocolGuid, &Handles);
  UINTN       Seen  = 0;

  for (UINTN Index = 0; Index < Count && !Found; Index++) {
    EFI_BLOCK_IO_PROTOCOL *P =
      GetProtocol (Handles[Index], &gEfiBlockIoProtocolGuid);

    if (!P || P->Media->LogicalPartition || P->Media->RemovableMedia ||
        !P->Media->MediaPresent || P->Media->ReadOnly) {
      continue;
    }
    if (Seen++ == Lun) {
      Found = Handles[Index];
      if (Bytes) {
        *Bytes = (P->Media->LastBlock + 1) * (UINT64)P->Media->BlockSize;
      }
    }
  }
  if (Handles) {
    gBS->FreePool (Handles);
  }
  return Found;
}

UINTN
UsbStorageLuns (
  OUT UINT64 *Bytes,
  IN UINTN    Max
)
{
  UINTN Count = 0;

  while (Count < Max && FindLun (Count, &Bytes[Count])) {
    Count++;
  }
  return Count;
}

STATIC EFI_HANDLE
FindTarget (IN USB_STORAGE_TARGET Target)
{
  if (Target >= USB_STORAGE_LUN0) {
    return FindLun (Target - USB_STORAGE_LUN0, NULL);
  }
  return Target == USB_STORAGE_SD_CARD ? FindSdCard () : FindUserdata ();
}

BOOLEAN
UsbStorageAvailable (IN USB_STORAGE_TARGET Target)
{
  return LocateProtocol (&mUsbDeviceGuid) && FindTarget (Target);
}

BOOLEAN
UsbStorageActive (VOID)
{
  return mActive;
}

VOID
UsbStorageGetStatus (OUT USB_STORAGE_STATUS *Status)
{
  *Status = (USB_STORAGE_STATUS){
    .Connected = mActive && mConnected,
    .Ejected   = mActive && mEjected,
    .Bytes     = mActive ? (mLast + 1) * mLogical : 0,
  };
}

// Block access in the host's sector size. With host sectors smaller than
// the native blocks, a range that doesn't cover whole blocks goes through
// mBounce: the blocks around it are read, and for a write written back.

// Bytes Offset to Offset + Length, rounded out to whole native blocks.
STATIC VOID
NativeSpan (
  IN UINT64   Offset,
  IN UINTN    Length,
  OUT UINT64 *Lba,
  OUT UINTN  *Head,
  OUT UINTN  *Size
)
{
  UINT64 Start = Offset - Offset % mNative;
  UINT64 End   = Offset + Length;

  End   = End + (mNative - End % mNative) % mNative;
  *Lba  = Start / mNative;
  *Head = (UINTN)(Offset - Start);
  *Size = (UINTN)(End - Start);
}

// Reads Length bytes (at most mChunk) at byte Offset into Buffer.
STATIC EFI_STATUS
ReadBytes (
  OUT UINT8 *Buffer,
  IN UINT64  Offset,
  IN UINTN   Length
)
{
  UINT32     MediaId = mBlockIo->Media->MediaId;
  UINT64     Lba;
  UINTN      Head;
  UINTN      Size;
  EFI_STATUS Status;

  NativeSpan (Offset, Length, &Lba, &Head, &Size);
  if (Head == 0 && Size == Length) {
    return mBlockIo->ReadBlocks (mBlockIo, MediaId, Lba, Length, Buffer);
  }
  Status = mBlockIo->ReadBlocks (mBlockIo, MediaId, Lba, Size, mBounce);
  if (Status == EFI_SUCCESS) {
    CopyMem (Buffer, mBounce + Head, Length);
  }
  return Status;
}

// Writes Length bytes (at most mChunk) from Buffer at byte Offset.
STATIC EFI_STATUS
WriteBytes (
  IN CONST UINT8 *Buffer,
  IN UINT64       Offset,
  IN UINTN        Length
)
{
  UINT32     MediaId = mBlockIo->Media->MediaId;
  UINT64     Lba;
  UINTN      Head;
  UINTN      Size;
  EFI_STATUS Status;

  NativeSpan (Offset, Length, &Lba, &Head, &Size);
  mDirty = TRUE;
  if (Head == 0 && Size == Length) {
    return mBlockIo->WriteBlocks (
      mBlockIo, MediaId, Lba, Length, (VOID *)Buffer
    );
  }
  // Only the first and last blocks can hold bytes that stay.
  Status = mBlockIo->ReadBlocks (mBlockIo, MediaId, Lba, mNative, mBounce);
  if (Status == EFI_SUCCESS && Size > mNative) {
    Status = mBlockIo->ReadBlocks (
      mBlockIo, MediaId, Lba + Size / mNative - 1, mNative,
      mBounce + Size - mNative
    );
  }
  if (Status != EFI_SUCCESS) {
    return Status;
  }
  CopyMem (mBounce + Head, Buffer, Length);
  return mBlockIo->WriteBlocks (mBlockIo, MediaId, Lba, Size, mBounce);
}

// Puts the pending write on the drive. A failure is reported by the next
// command.
STATIC VOID
FinishPending (VOID)
{
  EFI_STATUS Status;

  if (mPendingLength == 0) {
    return;
  }
  Status = WriteBytes (mSpare, mPendingOffset, mPendingLength);
  if (Status != EFI_SUCCESS) {
    LogPrint (
      mLog, "ums: writing at 0x%llx failed: 0x%llx", mPendingOffset,
      (UINT64)Status
    );
    mWriteFailed = TRUE;
  }
  mPendingLength = 0;
}

// Reads the next piece of a read into mSpare, while mData goes out.
STATIC VOID
ReadAhead (VOID)
{
  mAheadStatus = ReadBytes (mSpare, mAheadOffset, mAheadLength);
}

STATIC VOID
SwapBuffers (VOID)
{
  UINT8  *Buffer = mData;
  BOOLEAN Pages  = mDataPages;

  mData       = mSpare;
  mDataPages  = mSparePages;
  mSpare      = Buffer;
  mSparePages = Pages;
}

STATIC EFI_STATUS
Flush (VOID)
{
  EFI_STATUS Status;

  FinishPending ();
  Status = mBlockIo->FlushBlocks (mBlockIo);

  if (Status == EFI_SUCCESS) {
    mDirty = FALSE;
  } else {
    LogPrint (mLog, "ums: flushing %s failed: 0x%llx", mName, (UINT64)Status);
  }
  return Status;
}

// USB

STATIC VOID
OnState (IN USB_DEVICE_STATE State)
{
  if (State == UsbDeviceStateConnected) {
    LogLine (mLog, "ums: connected");
    // A fresh receive for each connection, as fastboot does. One still
    // queued from before (XBL can report connected more than once) is
    // aborted first, so two receives never wait on bulk OUT, where the
    // second would take the next command's data.
    if (mCbwQueued) {
      mUsb->AbortXfer (EP_OUT);
      mCbwQueued = FALSE;
    }
    mConnected = TRUE;
    mNeedCbw   = TRUE;
    mEjected   = FALSE;
    return;
  }
  LogLine (mLog, "ums: disconnected");
  mConnected = FALSE;
  mNeedCbw   = FALSE;
  if (mDirty) {
    Flush ();
  }
}

// Runs one bulk transfer to its end. Returns EFI_SUCCESS with *Done set
// once it completes, or an error if it was cancelled, the connection
// changed or the host didn't take part in time.
STATIC EFI_STATUS
XferWhile (
  IN UINT8   Ep,
  IN VOID   *Buffer,
  IN UINTN   Size,
  OUT UINTN *Done OPTIONAL,
  IN VOID (*Work) (VOID) OPTIONAL
)
{
  EFI_STATUS Status = mUsb->Send (Ep, Size, Buffer);
  UINT64     Until;

  if (EFI_ERROR (Status)) {
    LogPrint (
      mLog, "ums: queueing %llu bytes on 0x%x failed: 0x%llx", (UINT64)Size, Ep,
      (UINT64)Status
    );
    return Status;
  }
  // The drive's work runs while the controller moves the data.
  if (Work) {
    Work ();
  }
  Until = ClockNowMs () + XFER_TIMEOUT_MS;
  for (;;) {
    USB_DEVICE_EVENT      Event    = UsbDeviceEventNoEvent;
    USB_DEVICE_EVENT_DATA Data     = {0};
    UINTN                 DataSize = sizeof (Data);

    mUsb->HandleEvent (&Event, &DataSize, &Data);
    if (Event == UsbDeviceEventTransferNotification &&
        Data.TransferOutcome.EndpointIndex == Ep) {
      if (Data.TransferOutcome.Status != UsbDeviceTransferStatusCompleteOK) {
        LogPrint (
          mLog, "ums: transfer on 0x%x ended: %u", Ep,
          (UINT32)Data.TransferOutcome.Status
        );
        return EFI_ABORTED;
      }
      if (Done) {
        *Done = Data.TransferOutcome.BytesCompleted;
      }
      return EFI_SUCCESS;
    }
    if (Event == UsbDeviceEventDeviceStateChange) {
      OnState (Data.DeviceState);
      return EFI_ABORTED;
    }
    if (ClockNowMs () >= Until) {
      LogPrint (mLog, "ums: the host didn't finish a transfer on 0x%x", Ep);
      mUsb->AbortXfer (Ep);
      return EFI_TIMEOUT;
    }
  }
}

STATIC EFI_STATUS
Xfer (
  IN UINT8   Ep,
  IN VOID   *Buffer,
  IN UINTN   Size,
  OUT UINTN *Done OPTIONAL
)
{
  return XferWhile (Ep, Buffer, Size, Done, NULL);
}

STATIC VOID
QueueCbw (VOID)
{
  STATIC BOOLEAN Failing;
  EFI_STATUS     Status = mUsb->Send (EP_OUT, CBW_RX, mSmall);

  // A failure is tried again at the next poll, and logged once.
  mNeedCbw = EFI_ERROR (Status);
  if (mNeedCbw && !Failing) {
    LogPrint (
      mLog, "ums: waiting for a command failed: 0x%llx", (UINT64)Status
    );
  } else if (!mNeedCbw && Failing) {
    LogLine (mLog, "ums: waiting for a command");
  }
  Failing    = mNeedCbw;
  mCbwQueued = !mNeedCbw;
}

// Commands

typedef struct _CMD {
  CONST UINT8 *Cb;
  // What the host wants moved, and which way.
  UINT32  Length;
  BOOLEAN In;
  // What wasn't moved of Length, for the CSW.
  UINT32 Residue;
  // The transfers broke off: no CSW.
  BOOLEAN Broken;
} CMD;

STATIC UINT8
Good (VOID)
{
  mSenseKey = mAsc = mAscq = 0;
  return CSW_GOOD;
}

STATIC UINT8
Fail (
  IN UINT8 Key,
  IN UINT8 Asc,
  IN UINT8 Ascq
)
{
  mSenseKey = Key;
  mAsc      = Asc;
  mAscq     = Ascq;
  return CSW_FAILED;
}

// Sends Total bytes to the host: Valid bytes from mData (at most mChunk),
// then zeros.
STATIC VOID
SendFill (
  IN OUT CMD *C,
  IN UINTN    Valid,
  IN UINT64   Total
)
{
  UINT64 Sent = 0;

  while (Sent < Total && !C->Broken) {
    UINTN Chunk = (UINTN)Min64 (Total - Sent, mChunk);

    if (Sent > 0) {
      Valid = 0;
    }
    if (Chunk > Valid) {
      ZeroMem (mData + Valid, Chunk - Valid);
    }
    C->Broken = Xfer (EP_IN, mData, Chunk, NULL) != EFI_SUCCESS;
    Sent += Chunk;
  }
}

// Receives and drops Total bytes from the host.
STATIC VOID
Drain (
  IN OUT CMD *C,
  IN UINT64   Total
)
{
  UINT64 Got = 0;

  while (Got < Total && !C->Broken) {
    UINTN Chunk = (UINTN)Min64 (Total - Got, mChunk);

    C->Broken = Xfer (EP_OUT, mData, Chunk, NULL) != EFI_SUCCESS;
    Got += Chunk;
  }
}

// Ends a command without data of its own: moves whatever the host asked
// for, which then all counts as the residue.
STATIC UINT8
NoData (
  IN OUT CMD *C,
  IN UINT8    Status
)
{
  if (C->Length) {
    if (C->In) {
      SendFill (C, 0, C->Length);
    } else {
      Drain (C, C->Length);
    }
  }
  C->Residue = C->Length;
  return Status;
}

// Ends a command with Length bytes of reply in mData, of which the host
// gets as many as it asked for.
STATIC UINT8
Reply (
  IN OUT CMD *C,
  IN UINTN    Length,
  IN UINT8    Status
)
{
  UINTN Valid;

  if (C->Length == 0) {
    return Status;
  }
  if (!C->In) {
    Drain (C, C->Length);
    C->Residue = C->Length;
    return CSW_PHASE;
  }
  Valid = (UINTN)Min64 (Length, C->Length);
  SendFill (C, Valid, C->Length);
  C->Residue = C->Length - (UINT32)Valid;
  return Status;
}

// Checks a READ or WRITE before its data moves. Returns TRUE with *Status
// set when the command ends here.
STATIC BOOLEAN
RejectTransfer (
  IN OUT CMD *C,
  IN BOOLEAN  Write,
  IN UINT64   Lba,
  IN UINT64   Blocks,
  OUT UINT8  *Status
)
{
  UINT64 Bytes = Blocks * mLogical;

  if (C->Length == 0) {
    *Status = Bytes ? CSW_PHASE : Good ();
    return TRUE;
  }
  // The wrong way, or less room than the blocks need.
  if (C->In == Write || Bytes > C->Length) {
    NoData (C, 0);
    *Status = CSW_PHASE;
    return TRUE;
  }
  if (mEjected) {
    *Status = NoData (C, Fail (0x02, 0x3a, 0x00)); // medium not present
    return TRUE;
  }
  if (Lba > mLast || Blocks > mLast - Lba + 1) {
    *Status = NoData (C, Fail (0x05, 0x21, 0x00)); // LBA out of range
    return TRUE;
  }
  if (Write && mBlockIo->Media->ReadOnly) {
    *Status = NoData (C, Fail (0x07, 0x27, 0x00)); // write protected
    return TRUE;
  }
  return FALSE;
}

STATIC UINT8
Read (
  IN OUT CMD *C,
  IN UINT64   Lba,
  IN UINT64   Blocks
)
{
  UINT64     Bytes  = Blocks * mLogical;
  UINT64     Offset = Lba * mLogical;
  UINT64     Sent   = 0;
  UINTN      Piece;
  UINTN      Chunk;
  UINT8      Status;
  EFI_STATUS Io;

  if (RejectTransfer (C, FALSE, Lba, Blocks, &Status)) {
    return Status;
  }
  // With a spare buffer, in pieces small enough that reading the next one
  // overlaps sending this one even in a modest command.
  Piece = mSpare && mLogical == mNative ? mChunk / 4 : mChunk;
  Chunk = (UINTN)Min64 (Bytes, Piece);
  Io    = Chunk ? ReadBytes (mData, Offset, Chunk) : EFI_SUCCESS;
  while (Sent < Bytes) {
    UINTN Next = (UINTN)Min64 (Bytes - Sent - Chunk, Piece);

    if (Io != EFI_SUCCESS) {
      LogPrint (
        mLog, "ums: reading at 0x%llx failed: 0x%llx", Offset + Sent, (UINT64)Io
      );
      SendFill (C, 0, C->Length - Sent);
      C->Residue = C->Length - (UINT32)Sent;
      return Fail (0x03, 0x11, 0x00); // unrecovered read error
    }
    if (Next && mSpare) {
      mAheadOffset = Offset + Sent + Chunk;
      mAheadLength = Next;
      C->Broken =
        XferWhile (EP_IN, mData, Chunk, NULL, ReadAhead) != EFI_SUCCESS;
      SwapBuffers ();
      Io = mAheadStatus;
    } else {
      C->Broken = Xfer (EP_IN, mData, Chunk, NULL) != EFI_SUCCESS;
      if (Next) {
        Io = ReadBytes (mData, Offset + Sent + Chunk, Next);
      }
    }
    if (C->Broken) {
      return CSW_FAILED;
    }
    Sent += Chunk;
    Chunk = Next;
  }
  SendFill (C, 0, C->Length - Bytes);
  C->Residue = C->Length - (UINT32)Bytes;
  return Good ();
}

STATIC UINT8
Write (
  IN OUT CMD *C,
  IN UINT64   Lba,
  IN UINT64   Blocks
)
{
  UINT64     Bytes  = Blocks * mLogical;
  UINT64     Offset = Lba * mLogical;
  UINT64     Got    = 0;
  UINT8      Status;
  EFI_STATUS Io;

  if (RejectTransfer (C, TRUE, Lba, Blocks, &Status)) {
    return Status;
  }
  while (Got < Bytes) {
    UINTN Chunk = (UINTN)Min64 (Bytes - Got, mChunk);
    UINTN Done  = 0;

    // The data waiting for the drive is written while this arrives.
    C->Broken =
      XferWhile (EP_OUT, mData, Chunk, &Done, FinishPending) != EFI_SUCCESS;
    FinishPending ();
    if (C->Broken) {
      return CSW_FAILED;
    }
    if (Done != Chunk) {
      // The host ended its data early.
      C->Residue = C->Length - (UINT32)(Got + Done);
      return CSW_PHASE;
    }
    if (mSpare) {
      // Acknowledged now and written while the next data arrives: the
      // write cache is on, and hosts flush with SYNCHRONIZE CACHE.
      SwapBuffers ();
      mPendingOffset = Offset + Got;
      mPendingLength = Chunk;
      mDirty         = TRUE;
    } else {
      Io = WriteBytes (mData, Offset + Got, Chunk);
      if (Io != EFI_SUCCESS) {
        LogPrint (
          mLog, "ums: writing at 0x%llx failed: 0x%llx", Offset + Got,
          (UINT64)Io
        );
        mWriteFailed = TRUE;
      }
    }
    Got += Chunk;
  }
  Drain (C, C->Length - Bytes);
  C->Residue = C->Length - (UINT32)Bytes;
  // A failed write, this one's or one still pending from before.
  if (mWriteFailed) {
    mWriteFailed = FALSE;
    return Fail (0x03, 0x0c, 0x00); // write error
  }
  return Good ();
}

STATIC VOID
PutPadded (
  OUT UINT8      *Out,
  IN CONST CHAR8 *Text,
  IN UINTN        Size
)
{
  UINTN Index = 0;

  for (; Text[Index] && Index < Size; Index++) {
    Out[Index] = (UINT8)Text[Index];
  }
  for (; Index < Size; Index++) {
    Out[Index] = ' ';
  }
}

// The unit serial number: the drive's size in hex, which stays the same
// across starts, so Windows knows the drive again.
STATIC VOID
PutSerial (OUT UINT8 *Out)
{
  UINT64 Value = mLast + 1;

  for (UINTN Index = VPD_SERIAL; Index-- > 0;) {
    Out[Index] = "0123456789ABCDEF"[Value & 0xf];
    Value >>= 4;
  }
}

// INQUIRY's vital product data: the page list, the serial number and the
// device identification, which Windows asks for before it adds a disk.
STATIC UINT8
Vpd (
  IN OUT CMD *C,
  IN UINT8    Page,
  IN UINTN    Alloc
)
{
  UINTN Length;

  mData[1] = Page;
  switch (Page) {
  case 0x00: // supported pages
    mData[3] = 3;
    mData[4] = 0x00;
    mData[5] = 0x80;
    mData[6] = 0x83;
    Length   = 4 + 3;
    break;
  case 0x80: // unit serial number
    mData[3] = VPD_SERIAL;
    PutSerial (mData + 4);
    Length = 4 + VPD_SERIAL;
    break;
  case 0x83:         // device identification: one T10 vendor ID designator
    mData[4] = 0x02; // ASCII
    mData[5] = 0x01; // T10 vendor ID, of the logical unit
    mData[7] = 8 + 16 + VPD_SERIAL;
    PutPadded (mData + 8, "OpenABL", 8);
    PutPadded (mData + 16, mName, 16);
    PutSerial (mData + 32);
    mData[3] = (UINT8)(4 + mData[7]);
    Length   = 4 + mData[3];
    break;
  default:
    return NoData (C, Fail (0x05, 0x24, 0x00)); // invalid field in CDB
  }
  return Reply (C, Min64 (Length, Alloc), Good ());
}

STATIC UINT8
Inquiry (IN OUT CMD *C)
{
  CONST UINT8 *Cb    = C->Cb;
  UINTN        Alloc = Be16 (Cb + 3);

  ZeroMem (mData, 64);
  if (Cb[1] & 0x01) {
    return Vpd (C, Cb[2], Alloc);
  }
  mData[0] = 0x00; // direct access block device
  mData[1] = 0x80; // removable, so hosts offer to eject it
  mData[2] = 0x04; // SPC-2
  mData[3] = 0x02;
  mData[4] = 36 - 5;
  PutPadded (mData + 8, "OpenABL", 8);
  PutPadded (mData + 16, mName, 16);
  PutPadded (mData + 32, "1.0", 4);
  return Reply (C, Min64 (36, Alloc), Good ());
}

STATIC UINT8
RequestSense (IN OUT CMD *C)
{
  ZeroMem (mData, 18);
  mData[0]  = 0x70; // current, fixed format
  mData[2]  = mSenseKey;
  mData[7]  = 18 - 8;
  mData[12] = mAsc;
  mData[13] = mAscq;
  // Reported once.
  return Reply (C, Min64 (18, C->Cb[4]), Good ());
}

// MODE SENSE(6) or (10): the header, with write protection, and the
// caching page saying the write cache is on, so hosts send SYNCHRONIZE
// CACHE. Other pages are left out.
STATIC UINT8
ModeSense (
  IN OUT CMD *C,
  IN BOOLEAN  Ten
)
{
  CONST UINT8 *Cb      = C->Cb;
  UINT8        Page    = Cb[2] & 0x3f;
  BOOLEAN      Current = (Cb[2] >> 6) != 1; // not the changeable values
  UINTN        Header  = Ten ? 8 : 4;
  UINTN        Length  = Header;
  UINTN        Alloc   = Ten ? Be16 (Cb + 7) : Cb[4];
  UINT8        Wp      = mBlockIo->Media->ReadOnly ? 0x80 : 0x00;

  ZeroMem (mData, 64);
  if (Page == 0x08 || Page == 0x3f) {
    mData[Length]     = 0x08;
    mData[Length + 1] = 0x12;
    mData[Length + 2] = Current ? 0x04 : 0x00; // WCE
    Length += 20;
  }
  if (Ten) {
    mData[0] = (UINT8)((Length - 2) >> 8);
    mData[1] = (UINT8)(Length - 2);
    mData[3] = Wp;
  } else {
    mData[0] = (UINT8)(Length - 1);
    mData[2] = Wp;
  }
  return Reply (C, Min64 (Length, Alloc), Good ());
}

STATIC UINT8
ReadCapacity10 (IN OUT CMD *C)
{
  if (mEjected) {
    return NoData (C, Fail (0x02, 0x3a, 0x00));
  }
  PutBe32 (mData, mLast > 0xfffffffeu ? 0xffffffffu : (UINT32)mLast);
  PutBe32 (mData + 4, mLogical);
  return Reply (C, 8, Good ());
}

STATIC UINT8
ReadCapacity16 (IN OUT CMD *C)
{
  UINT8 Exponent = 0;

  if (mEjected) {
    return NoData (C, Fail (0x02, 0x3a, 0x00));
  }
  while ((mLogical << Exponent) < mNative) {
    Exponent++;
  }
  ZeroMem (mData, 32);
  PutBe64 (mData, mLast);
  PutBe32 (mData + 8, mLogical);
  // Host sectors per native block, as a power of 2, so writes align.
  mData[13] = Exponent;
  return Reply (C, Min64 (32, Be32 (C->Cb + 10)), Good ());
}

STATIC UINT8
ReadFormatCapacities (IN OUT CMD *C)
{
  UINT64 Blocks = mLast + 1;

  ZeroMem (mData, 12);
  mData[3] = 8;
  PutBe32 (mData + 4, Blocks > 0xffffffffu ? 0xffffffffu : (UINT32)Blocks);
  // Formatted media, then the block length in 3 bytes.
  PutBe32 (mData + 8, mLogical);
  mData[8] = 0x02;
  return Reply (C, Min64 (12, Be16 (C->Cb + 7)), Good ());
}

STATIC UINT8
StartStop (IN OUT CMD *C)
{
  BOOLEAN Start = (C->Cb[4] & 0x01) != 0;
  BOOLEAN Eject = (C->Cb[4] & 0x02) != 0;

  if (Eject && !Start) {
    if (Flush () != EFI_SUCCESS) {
      return NoData (C, Fail (0x03, 0x0c, 0x00));
    }
    mEjected = TRUE;
    LogLine (mLog, "ums: ejected by the host");
  } else if (Eject) {
    mEjected = FALSE;
  }
  return NoData (C, Good ());
}

STATIC UINT8
Execute (IN OUT CMD *C)
{
  CONST UINT8 *Cb = C->Cb;
  BOOLEAN      Writes =
    Cb[0] == 0x0a || Cb[0] == 0x2a || Cb[0] == 0xaa || Cb[0] == 0x8a;

  // Anything but another write sees the pending one on the drive first, and
  // a failed one is reported, except to the commands that read the sense.
  if (!Writes) {
    FinishPending ();
    if (mWriteFailed && Cb[0] != 0x03 && Cb[0] != 0x12) {
      mWriteFailed = FALSE;
      return NoData (C, Fail (0x03, 0x0c, 0x00)); // write error
    }
  }
  switch (Cb[0]) {
  case 0x00: // TEST UNIT READY
    return NoData (C, mEjected ? Fail (0x02, 0x3a, 0x00) : Good ());
  case 0x03: // REQUEST SENSE
    return RequestSense (C);
  case 0x12: // INQUIRY
    return Inquiry (C);
  case 0x1a: // MODE SENSE(6)
    return ModeSense (C, FALSE);
  case 0x5a: // MODE SENSE(10)
    return ModeSense (C, TRUE);
  case 0x15: // MODE SELECT(6)
  case 0x55: // MODE SELECT(10)
    // Windows sets the caching page. Nothing here changes, which hosts
    // see on their next MODE SENSE.
    return NoData (C, Good ());
  case 0x1b: // START STOP UNIT
    return StartStop (C);
  case 0x1e: // PREVENT ALLOW MEDIUM REMOVAL
    return NoData (C, Good ());
  case 0x23: // READ FORMAT CAPACITIES
    return ReadFormatCapacities (C);
  case 0x25: // READ CAPACITY(10)
    return ReadCapacity10 (C);
  case 0x9e: // SERVICE ACTION IN(16)
    if ((Cb[1] & 0x1f) == 0x10) {
      return ReadCapacity16 (C);
    }
    break;
  case 0x08: // READ(6)
    return Read (
      C, ((UINT32)(Cb[1] & 0x1f) << 16) | Be16 (Cb + 2), Cb[4] ? Cb[4] : 256
    );
  case 0x28: // READ(10)
    return Read (C, Be32 (Cb + 2), Be16 (Cb + 7));
  case 0xa8: // READ(12)
    return Read (C, Be32 (Cb + 2), Be32 (Cb + 6));
  case 0x88: // READ(16)
    return Read (C, Be64 (Cb + 2), Be32 (Cb + 10));
  case 0x0a: // WRITE(6)
    return Write (
      C, ((UINT32)(Cb[1] & 0x1f) << 16) | Be16 (Cb + 2), Cb[4] ? Cb[4] : 256
    );
  case 0x2a: // WRITE(10)
    return Write (C, Be32 (Cb + 2), Be16 (Cb + 7));
  case 0xaa: // WRITE(12)
    return Write (C, Be32 (Cb + 2), Be32 (Cb + 6));
  case 0x8a: // WRITE(16)
    return Write (C, Be64 (Cb + 2), Be32 (Cb + 10));
  case 0x35: // SYNCHRONIZE CACHE(10)
  case 0x91: // SYNCHRONIZE CACHE(16)
    if (mEjected) {
      return NoData (C, Good ());
    }
    return NoData (
      C, Flush () == EFI_SUCCESS ? Good () : Fail (0x03, 0x0c, 0x00)
    );
  case 0x2f: // VERIFY(10)
  case 0x8f: // VERIFY(16)
    return NoData (C, mEjected ? Fail (0x02, 0x3a, 0x00) : Good ());
  default:
    break;
  }
  return NoData (C, Fail (0x05, 0x20, 0x00)); // invalid command
}

// Runs the command in the CBW that arrived (Size bytes in mSmall) and sends
// its CSW.
STATIC VOID
RunCbw (IN UINTN Size)
{
  UINT8 *Cbw = mSmall;
  UINT8 *Csw = mSmall + CBW_RX;
  CMD    C;
  UINT8  Status;

  if (Size != CBW_SIZE || Le32 (Cbw) != CBW_SIGNATURE || Cbw[13] != 0 ||
      Cbw[14] == 0 || Cbw[14] > 16) {
    LogPrint (
      mLog, "ums: ignored a bad command block (%llu bytes)", (UINT64)Size
    );
    return;
  }
  C = (CMD){
    .Cb     = Cbw + 15,
    .Length = Le32 (Cbw + 8),
    .In     = (Cbw[12] & 0x80) != 0,
  };
  Status = Execute (&C);
  if (C.Broken) {
    LogPrint (mLog, "ums: command 0x%02x broke off", C.Cb[0]);
    return;
  }
  PutLe32 (Csw, CSW_SIGNATURE);
  CopyMem (Csw + 4, Cbw + 4, 4); // the tag
  PutLe32 (Csw + 8, C.Residue);
  Csw[12] = Status;
  Xfer (EP_IN, Csw, CSW_SIZE, NULL);
  mLastCommand = ClockNowMs ();
}

// XBL passes on what it doesn't answer itself, which looks to be the
// class requests: 8 bytes, a setup packet. GET MAX LUN (A1 FE) left
// unanswered costs Windows a timeout and retries, about 30 s, so it gets
// LUN 0 on the control endpoint. Anything else is left alone.
STATIC VOID
OnOem (IN USB_DEVICE_OEM_DATA *Oem)
{
  CONST UINT8 *Setup = Oem->Context;
  UINT8       *Reply = mSmall + CBW_RX + 32;
  EFI_STATUS   Status;

  if (!Setup || Oem->Size < 8) {
    return;
  }
  if (Setup[0] != 0xa1 || Setup[1] != 0xfe || Setup[6] == 0) {
    return;
  }
  Reply[0]    = 0; // the highest LUN: one drive
  Status      = mUsb->Send (EP0_IN, 1, Reply);
  mMaxLunSent = Status == EFI_SUCCESS;
  if (!mMaxLunSent) {
    LogPrint (
      mLog, "ums: answering GET MAX LUN failed: 0x%llx", (UINT64)Status
    );
  }
}

BOOLEAN
UsbStoragePoll (VOID)
{
  USB_DEVICE_EVENT      Event    = UsbDeviceEventNoEvent;
  USB_DEVICE_EVENT_DATA Data     = {0};
  UINTN                 DataSize = sizeof (Data);

  if (!mActive) {
    return FALSE;
  }
  if (mNeedCbw && mConnected) {
    QueueCbw ();
  }
  mUsb->HandleEvent (&Event, &DataSize, &Data);
  if (Event == UsbDeviceEventNoEvent && mPendingLength &&
      ClockNowMs () - mLastCommand >= PENDING_IDLE_MS) {
    // The host has gone quiet: the write waiting for the next one's data
    // goes to the drive now.
    FinishPending ();
  } else if (Event == UsbDeviceEventDeviceStateChange) {
    OnState (Data.DeviceState);
  } else if (Event == UsbDeviceEventOemEvent) {
    OnOem (&Data.OemData);
  } else if (Event == UsbDeviceEventTransferNotification) {
    USB_DEVICE_TRANSFER_OUTCOME *Out = &Data.TransferOutcome;
    BOOLEAN Cbw = Out->EndpointIndex == EP_OUT && mCbwQueued &&
                  Out->Status != UsbDeviceTransferStatusCancelled;

    // XBL leaves the control transfers it passes on to us, the status
    // stage too: after GET MAX LUN's reply, the host's empty OUT packet
    // is received, or the host times out and resets the device.
    if (Out->EndpointIndex == EP0_IN && mMaxLunSent) {
      mMaxLunSent = FALSE;
      if (Out->Status == UsbDeviceTransferStatusCompleteOK &&
          mUsb->Send (EP0_OUT, 0, mSmall + CBW_RX + 48) != EFI_SUCCESS) {
        LogLine (mLog, "ums: finishing GET MAX LUN failed");
      }
    }
    // A cancelled receive is one aborted on a new connection, which queued
    // another.
    if (Cbw) {
      mCbwQueued = FALSE;
      if (Out->Status == UsbDeviceTransferStatusCompleteOK) {
        RunCbw (Out->BytesCompleted);
      }
      // A connection lost meanwhile waits for the next connect.
      mNeedCbw = mConnected && !mCbwQueued;
    }
  }
  if (mNeedCbw && mConnected) {
    QueueCbw ();
  }
  return Event != UsbDeviceEventNoEvent;
}

// Start and stop

// Fills a string descriptor from ASCII text.
STATIC VOID
StringDesc (
  OUT UINT8      *Out,
  IN UINTN        Size,
  IN CONST CHAR8 *Text
)
{
  UINTN Index = 0;

  for (; Text[Index] && 2 + 2 * Index < Size; Index++) {
    Out[2 + 2 * Index] = (UINT8)Text[Index];
    Out[3 + 2 * Index] = 0;
  }
  Out[0] = (UINT8)(2 + 2 * Index);
  Out[1] = 0x03;
}

STATIC VOID
BuildDescriptors (VOID)
{
  UINT32 Speed     = 0;
  UINTN  SpeedSize = sizeof (Speed);

  StringDesc (mStrManufacturer, sizeof (mStrManufacturer), "OpenABL");
  StringDesc (mStrProduct, sizeof (mStrProduct), mProduct);
  mStrings[0] = (EFI_USB_STRING_DESCRIPTOR *)mStr0;
  mStrings[1] = (EFI_USB_STRING_DESCRIPTOR *)mStrManufacturer;
  mStrings[2] = (EFI_USB_STRING_DESCRIPTOR *)mStrProduct;
  // As fastboot: USB 3.1 where XBL runs the port at SuperSpeedPlus
  // (UsbBusSpeedSuperPlus).
  if (gRT->GetVariable (
        L"UsbfnMaxSpeed", &gQcomTokenSpaceGuid, NULL, &SpeedSize, &Speed
      ) == EFI_SUCCESS &&
      Speed == 5) {
    mSsDeviceDesc[2] = 0x10;
  }
  mDescSet = (USB_DEVICE_DESCRIPTOR_SET){
    .DeviceDescriptor   = (EFI_USB_DEVICE_DESCRIPTOR *)mDeviceDesc,
    .Descriptors        = mHsConfigs,
    .SSDeviceDescriptor = (EFI_USB_DEVICE_DESCRIPTOR *)mSsDeviceDesc,
    .SSDescriptors      = mSsConfigs,
    .DeviceQualifierDescriptor =
      (EFI_USB_DEVICE_QUALIFIER_DESCRIPTOR *)mQualifierDesc,
    .BinaryDeviceOjectStore = mBos,
    .StringDescriptorCount  = 3,
    .StringDescritors       = mStrings,
  };
}

// A notify-signal event needs a function, though this one has nothing to do.
STATIC VOID EFIAPI
NothingToDo (
  IN EFI_EVENT Event,
  IN VOID     *Context
)
{
}

STATIC VOID
SignalControllerInit (VOID)
{
  EFI_EVENT Event;

  if (gBS->CreateEventEx (
        EVT_NOTIFY_SIGNAL, TPL_CALLBACK, NothingToDo, NULL,
        &mInitUsbControllerGuid, &Event
      ) == EFI_SUCCESS) {
    gBS->SignalEvent (Event);
    gBS->CloseEvent (Event);
  }
}

STATIC UINT8 *
PagesNew (IN UINTN Size)
{
  EFI_PHYSICAL_ADDRESS Address;

  if (gBS->AllocatePages (
        AllocateAnyPages, EfiBootServicesData, EFI_SIZE_TO_PAGES (Size),
        &Address
      ) != EFI_SUCCESS) {
    return NULL;
  }
  return (UINT8 *)(UINTN)Address;
}

STATIC VOID
PagesFree (
  IN UINT8 *Buffer OPTIONAL,
  IN UINTN  Size
)
{
  if (Buffer) {
    gBS->FreePages (
      (EFI_PHYSICAL_ADDRESS)(UINTN)Buffer, EFI_SIZE_TO_PAGES (Size)
    );
  }
}

// Frees what UsbStorageStart allocated. The gadget must be stopped.
STATIC VOID
FreeBuffers (VOID)
{
  if (mSmall) {
    mUsb->FreeTransferBuffer (mSmall);
  }
  if (mData && mDataPages) {
    PagesFree (mData, CHUNK);
  } else if (mData) {
    mUsb->FreeTransferBuffer (mData);
  }
  if (mSpare && mSparePages) {
    PagesFree (mSpare, CHUNK);
  } else if (mSpare) {
    mUsb->FreeTransferBuffer (mSpare);
  }
  PagesFree (mBounce, CHUNK);
  mSmall  = NULL;
  mData   = NULL;
  mSpare  = NULL;
  mBounce = NULL;
}

// Returns a buffer of CHUNK bytes for command data, which goes to both USB
// and the block device: a transfer buffer if it suits the block device's
// alignment (*Pages FALSE), else pages (*Pages TRUE), or NULL.
STATIC UINT8 *
DataBuffer (
  IN UINT32    Align,
  OUT BOOLEAN *Pages
)
{
  VOID *Buffer = NULL;

  *Pages = FALSE;
  if (mUsb->AllocateTransferBuffer (CHUNK, &Buffer) == EFI_SUCCESS) {
    if (Align > 1 && (UINTN)Buffer % Align) {
      mUsb->FreeTransferBuffer (Buffer);
      Buffer = NULL;
    }
  }
  if (!Buffer) {
    Buffer = PagesNew (CHUNK);
    *Pages = TRUE;
  }
  return Buffer;
}

// The command data goes to both USB and the block device.
STATIC BOOLEAN
AllocateBuffers (VOID)
{
  UINT32 Align = mBlockIo->Media->IoAlign;
  VOID  *Buffer;

  if (mUsb->AllocateTransferBuffer (CBW_RX + 64, &Buffer) != EFI_SUCCESS) {
    return FALSE;
  }
  mSmall = Buffer;
  mData  = DataBuffer (Align, &mDataPages);
  // Without the spare, USB and the drive take turns.
  mSpare = DataBuffer (Align, &mSparePages);
  if (mLogical < mNative) {
    mBounce = PagesNew (CHUNK);
  }
  return mData && (mLogical == mNative || mBounce);
}

// Picks the sector size the host sees: the native one, or 512 where
// userdata holds a disk image with a 512-byte GPT on 4K storage, so the
// host finds its partitions.
STATIC VOID
PickGeometry (VOID)
{
  EFI_BLOCK_IO_MEDIA *Media = mBlockIo->Media;
  NESTED_GPT          Nested;

  mNative  = Media->BlockSize;
  mLogical = mNative;
  if (!mSdCard && NestedDiskFind (&Nested)) {
    if (Nested.Handle == mHandle && Nested.SectorSize < mNative &&
        mNative % Nested.SectorSize == 0) {
      mLogical = Nested.SectorSize;
    }
    BufferFree (&Nested.Array);
  }
  mLast  = (Media->LastBlock + 1) * (mNative / mLogical) - 1;
  mChunk = mLogical < mNative ? CHUNK - 2 * mNative : CHUNK;
}

EFI_STATUS
UsbStorageStart (
  IN USB_STORAGE_TARGET Target,
  IN LOG_SINK           Log
)
{
  EFI_STATUS Status;

  if (mActive) {
    return EFI_SUCCESS;
  }
  mLog     = Log;
  mSdCard  = Target == USB_STORAGE_SD_CARD;
  mName    = mSdCard ? "SD card" : "userdata";
  mProduct = mSdCard ? "OpenABL SD card" : "OpenABL userdata";
  if (Target >= USB_STORAGE_LUN0) {
    SPrint (
      mLunName, sizeof (mLunName), "LUN %u", (UINT32)(Target - USB_STORAGE_LUN0)
    );
    SPrint (mLunProduct, sizeof (mLunProduct), "OpenABL %s", mLunName);
    mName    = mLunName;
    mProduct = mLunProduct;
  }
  mUsb    = LocateProtocol (&mUsbDeviceGuid);
  mHandle = FindTarget (Target);
  if (!mUsb || !mHandle) {
    LogPrint (mLog, "ums: no %s", !mUsb ? "USB device protocol" : mName);
    return EFI_NOT_FOUND;
  }
  mBlockIo = GetProtocol (mHandle, &gEfiBlockIoProtocolGuid);
  if (!mBlockIo || mBlockIo->Media->BlockSize < 512 ||
      CHUNK % mBlockIo->Media->BlockSize) {
    LogPrint (mLog, "ums: %s's block size isn't usable", mName);
    return EFI_UNSUPPORTED;
  }
  PickGeometry ();

  // Nothing else may use the drive while the host has it: the image's disk,
  // the partitions and the file systems go.
  if (!mSdCard) {
    NestedDiskForget (mLog);
  }
  Status = gBS->DisconnectController (mHandle, NULL, NULL);
  LogPrint (mLog, "ums: %s's drivers stopped: 0x%llx", mName, (UINT64)Status);
  // The drive itself stays, unless its own driver went with them.
  mBlockIo = GetProtocol (mHandle, &gEfiBlockIoProtocolGuid);
  if (!mBlockIo) {
    LogPrint (mLog, "ums: %s went away", mName);
    gBS->ConnectController (mHandle, NULL, NULL, TRUE);
    return EFI_NOT_FOUND;
  }

  BuildDescriptors ();
  SignalControllerInit ();
  Status = mUsb->StartEx (&mDescSet);
  if (EFI_ERROR (Status)) {
    LogPrint (mLog, "ums: starting the gadget failed: 0x%llx", (UINT64)Status);
    gBS->ConnectController (mHandle, NULL, NULL, TRUE);
    return Status;
  }
  if (!AllocateBuffers ()) {
    LogLine (mLog, "ums: out of memory");
    mUsb->Stop ();
    FreeBuffers ();
    gBS->ConnectController (mHandle, NULL, NULL, TRUE);
    return EFI_OUT_OF_RESOURCES;
  }
  mConnected     = FALSE;
  mCbwQueued     = FALSE;
  mNeedCbw       = FALSE;
  mEjected       = FALSE;
  mDirty         = FALSE;
  mMaxLunSent    = FALSE;
  mPendingLength = 0;
  mWriteFailed   = FALSE;
  Good ();
  mActive = TRUE;
  LogPrint (
    mLog, "ums: %s shared over USB: %llu sectors of %u bytes (native %u)",
    mName, mLast + 1, mLogical, mNative
  );
  return EFI_SUCCESS;
}

VOID
UsbStorageStop (VOID)
{
  EFI_STATUS Status;

  if (!mActive) {
    return;
  }
  mActive = FALSE;
  Status  = mUsb->Stop ();
  LogPrint (mLog, "ums: gadget stopped: 0x%llx", (UINT64)Status);
  // The pending write is in a buffer that goes with the gadget.
  Flush ();
  FreeBuffers ();
  Status = gBS->ConnectController (mHandle, NULL, NULL, TRUE);
  LogPrint (
    mLog, "ums: %s back to the firmware: 0x%llx", mName, (UINT64)Status
  );
}
