// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Types.h"

// Runs the S-commands of the CDVD on a dump of the MechaCon firmware (Dragon, 5.xx/6.xx) when one is set in
// [Security] MechaconFirmwareFile. The drive (N-commands, sectors, tray) and the S-commands which depend on it stay
// in the high level code of CDVD.cpp.
namespace MechaLLE
{
	// Loads the firmware, takes the EEPROM from `nvram` (1 KB) and powers the MechaCon on. `eks` is the encrypted
	// key store (0x200 halfwords). Returns false (and stays inactive) when there is no usable firmware.
	bool Open(u8* nvram, const u16* eks, bool psx, u32 bios_region);
	void Close();
	bool IsActive();

	// The version reported by S-command 03:00, in the layout of the .mec files.
	u32 GetVersion();

	// Whether `cmd` (with its first parameter) goes to the firmware.
	bool HandlesSCommand(u8 cmd, u8 param0);

	// Runs one S-command. Returns the number of result bytes (at most 16), or -1 if the firmware didn't answer.
	int SCommand(u8 cmd, const u8* params, int param_count, u8* result);

	// Copies the EEPROM into `nvram` if the firmware wrote to it since the last call. Returns true if it did.
	bool SyncEEPROM(u8* nvram);
} // namespace MechaLLE
