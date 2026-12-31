// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Types.h"

class StateWrapper;

// Runs the S-commands of the CDVD on a dump of the MechaCon firmware (SPC970 1.xx-3.xx or Dragon 5.xx/6.xx) when
// one is set in [Security] MechaconFirmwareFile. The drive (N-commands, sectors, tray) and the S-commands which
// depend on it stay in the high level code of CDVD.cpp.
namespace MechaLLE
{
	// Loads the firmware, takes the EEPROM from `nvram` (1 KB) and powers the MechaCon on. `eks` is the encrypted
	// key store (0x200 halfwords), only the Dragon needs it. Returns false (and stays inactive) when there is no
	// usable firmware.
	bool Open(u8* nvram, const u16* eks, bool psx, u32 bios_region);
	void Close();
	bool IsActive();

	// Factory test mode (command line -mechatest), used from the next Open().
	void SetTestMode(bool test);

	// Types bytes into the factory test UART (log window). The Dragon only answers in test mode. Returns false
	// when no firmware runs.
	bool WriteUART(const u8* data, size_t size);

	// The version reported by S-command 03:00, in the layout of the .mec files.
	u32 GetVersion();

	// Whether `cmd` (with its first parameter) goes to the firmware.
	bool HandlesSCommand(u8 cmd, u8 param0);

	// Runs one S-command. Returns the number of result bytes (at most 16), or -1 if the firmware didn't answer.
	int SCommand(u8 cmd, const u8* params, int param_count, u8* result);

	// Region code of a Dragon EEPROM (`nvram`, 1 KB), encrypted with key 508 of the encrypted key store `eks`.
	// Bits: 0 Japan, 1 USA, 2 Europe, 3 Oceania, 4 Asia, 5 Russia, 6 China, 7 Mexico, 16 development, 17 retail keys
	// on development, 18 arcade, 19 prototype. Read returns false if there is no valid code.
	bool ReadRegionCode(const u8* nvram, const u16* eks, u32* flags);
	void WriteRegionCode(u8* nvram, const u16* eks, u32 flags);

	// Copies the EEPROM into `nvram` if the firmware wrote to it since the last call. Returns true if it did.
	bool SyncEEPROM(u8* nvram);

	// Save state of the MechaCon (MechaCon.bin in the state). The firmware has to be the same as when it was saved,
	// else the MechaCon keeps running as it is. The EEPROM isn't in the state, it stays what the NVM file holds.
	bool DoState(StateWrapper& sw);
} // namespace MechaLLE
