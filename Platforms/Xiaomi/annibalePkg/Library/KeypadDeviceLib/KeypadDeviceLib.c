/** @file
  REDMI K90 (annibale) PMIC keypad device library.

  Reads the SPMI arbiter observer channels for the PON (power / volume down)
  and PIN (volume up) PMIC blocks, the same registers the HackiOS loader reads.
  Publishes PWR -> Enter, VOL+ -> Up and VOL- -> Down to the UEFI keypad stack.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/KeypadDeviceLib.h>
#include <Library/IoLib.h>

#define SPMI_ARB_CORE    0x0C400000UL
#define SPMI_ARB_OBSRV   0x0C440000UL
#define SPMI_MAX_CHANNELS 1024U

STATIC BOOLEAN  mInitialized;
STATIC BOOLEAN  mPowerUsable;
STATIC BOOLEAN  mVolUpUsable;
STATIC BOOLEAN  mVolDownUsable;
STATIC INTN     mPonChannel = -1;
STATIC INTN     mPinChannel = -1;
STATIC BOOLEAN  mPowerDown;
STATIC BOOLEAN  mVolUpDown;
STATIC BOOLEAN  mVolDownDown;

STATIC
BOOLEAN
SpmiObsrvRead (
  IN  INTN    Channel,
  IN  UINT8   Register,
  OUT UINT8   *Buffer,
  IN  UINT32  Count
  )
{
  UINTN   Base;
  UINT32  Opcode;
  UINT32  Status;
  UINT32  Data[2];
  UINT32  Index;

  if ((Channel < 0) || (Count == 0) || (Count > 8)) {
    return FALSE;
  }

  Base   = SPMI_ARB_OBSRV + (UINTN)0x20 * (UINTN)Channel;
  Opcode = (Count > 4) ? 1U : 13U;
  MmioWrite32 (Base + 0x00, (Opcode << 27) | (((UINT32)Register & 0xFFU) << 4) | (Count - 1));

  Status = 0;
  for (Index = 0; Index < 4000; Index++) {
    Status = MmioRead32 (Base + 0x08);
    if ((Status & 1U) != 0) {
      break;
    }
  }

  if (((Status & 1U) == 0) || ((Status & 0xEU) != 0)) {
    return FALSE;
  }

  Data[0] = MmioRead32 (Base + 0x18);
  Data[1] = (Count > 4) ? MmioRead32 (Base + 0x1C) : 0;

  for (Index = 0; Index < Count; Index++) {
    Buffer[Index] = (UINT8)(Data[Index / 4] >> (8 * (Index % 4)));
  }

  return TRUE;
}

STATIC
VOID
KeypadProbe (
  VOID
  )
{
  UINT32  Version;
  UINT32  Channels;
  UINT32  Channel;
  UINT32  Map;
  UINT16  Ppid;
  UINT8   Id[2];
  UINT8   Cfg[8];
  UINT8   Rt;

  if (mInitialized) {
    return;
  }

  mInitialized = TRUE;
  Version = MmioRead32 (SPMI_ARB_CORE + 0x000);
  if (Version < 0x70000000U) {
    return;
  }

  Channels = MmioRead32 (SPMI_ARB_CORE + 0x004) & 0x7FFU;
  if ((Channels == 0) || (Channels > SPMI_MAX_CHANNELS)) {
    Channels = SPMI_MAX_CHANNELS;
  }

  for (Channel = 0; Channel < Channels; Channel++) {
    Map  = MmioRead32 (SPMI_ARB_CORE + 0x2000 + 4 * (UINTN)Channel);
    Ppid = (UINT16)((Map >> 8) & 0xFFFU);
    if ((Ppid == 0x013U) && (mPonChannel < 0)) {
      mPonChannel = (INTN)Channel;
    }

    if ((Ppid == 0x18DU) && (mPinChannel < 0)) {
      mPinChannel = (INTN)Channel;
    }
  }

  if ((mPonChannel >= 0) && SpmiObsrvRead (mPonChannel, 0x04, Id, 2) &&
      (Id[0] == 0x01) && (Id[1] == 0x09) && SpmiObsrvRead (mPonChannel, 0x10, &Rt, 1))
  {
    mPowerUsable   = TRUE;
    mVolDownUsable = TRUE;
    mPowerDown     = (Rt & 0x80U) != 0;
    mVolDownDown   = (Rt & 0x40U) != 0;
  }

  if ((mPinChannel >= 0) && SpmiObsrvRead (mPinChannel, 0x04, Id, 2) &&
      (Id[0] == 0x10) && (Id[1] >= 0x10) && (Id[1] <= 0x13) &&
      SpmiObsrvRead (mPinChannel, 0x40, Cfg, 8) && ((Cfg[0] & 3U) == 0) &&
      ((Cfg[2] & 7U) < 4) && ((Cfg[6] & 0x80U) != 0) && SpmiObsrvRead (mPinChannel, 0x10, &Rt, 1))
  {
    mVolUpUsable = TRUE;
    mVolUpDown   = (Rt & 0x01U) == 0;
  }

  DEBUG ((DEBUG_INFO, "annibale keypad: pon=%d(%u) pin=%d(%u)\n",
    (INT32)mPonChannel, (UINT32)mVolDownUsable, (INT32)mPinChannel, (UINT32)mVolUpUsable));
}

STATIC
VOID
PushKey (
  IN KEYPAD_RETURN_API  *KeypadReturnApi,
  IN UINT16             ScanCode,
  IN CHAR16             UnicodeChar
  )
{
  EFI_KEY_DATA  KeyData;

  ZeroMem (&KeyData, sizeof (KeyData));
  KeyData.Key.ScanCode    = ScanCode;
  KeyData.Key.UnicodeChar = UnicodeChar;
  KeypadReturnApi->PushEfikeyBufTail (KeypadReturnApi, &KeyData);
}

EFI_STATUS
EFIAPI
KeypadDeviceReset (
  IN KEYPAD_DEVICE_PROTOCOL  *This
  )
{
  mInitialized = FALSE;
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
KeypadDeviceGetKeys (
  IN KEYPAD_DEVICE_PROTOCOL  *This,
  IN KEYPAD_RETURN_API       *KeypadReturnApi,
  IN UINT64                  Delta
  )
{
  UINT8    Rt;
  BOOLEAN  Power;
  BOOLEAN  VolDown;
  BOOLEAN  VolUp;

  KeypadProbe ();
  if ((mPonChannel < 0) && (mPinChannel < 0)) {
    return EFI_SUCCESS;
  }

  if ((mPowerUsable || mVolDownUsable) && SpmiObsrvRead (mPonChannel, 0x10, &Rt, 1)) {
    Power   = (Rt & 0x80U) != 0;
    VolDown = (Rt & 0x40U) != 0;

    if (mPowerUsable && (Power != mPowerDown)) {
      mPowerDown = Power;
      if (Power) {
        PushKey (KeypadReturnApi, 0, CHAR_CARRIAGE_RETURN);
      }
    }

    if (mVolDownUsable && (VolDown != mVolDownDown)) {
      mVolDownDown = VolDown;
      if (VolDown) {
        PushKey (KeypadReturnApi, SCAN_DOWN, 0);
      }
    }
  }

  if (mVolUpUsable && SpmiObsrvRead (mPinChannel, 0x10, &Rt, 1)) {
    VolUp = (Rt & 0x01U) == 0;
    if (VolUp != mVolUpDown) {
      mVolUpDown = VolUp;
      if (VolUp) {
        PushKey (KeypadReturnApi, SCAN_UP, 0);
      }
    }
  }

  return EFI_SUCCESS;
}
