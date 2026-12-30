// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Types.h"

namespace Mecha
{
	class RTCEEPROM;

	// What MechaLLE needs of a MechaCon board: the Dragon (5.xx/6.xx) or the SPC970 boards (CXP, 1.xx-3.xx).
	class Board
	{
	public:
		virtual ~Board() = default;

		// Resets the board and runs it until the firmware answers S-commands.
		virtual void Start() = 0;

		// CPU cycles per second.
		virtual u32 GetClock() const = 0;
		virtual void Run(u32 cycles) = 0;
		virtual bool HasCrashed() const = 0;

		// Host (IOP) side of the S-command interface, registers 0x16-0x18 at 0x1F402000. Status: bit 7 no
		// result, bit 6 busy, bit 3 no parameters.
		virtual void HostWriteSCommand(u8 cmd) = 0;
		virtual void HostWriteSParam(u8 value) = 0;
		virtual u8 HostReadSResult() = 0;
		virtual u8 HostReadSStatus() const = 0;
		virtual void HostResetSResult() = 0;
		// Runs until the current S-command is finished, at most `max_cycles`. Returns false on a timeout.
		virtual bool RunUntilSCommandDone(u32 max_cycles) = 0;

		// The EEPROM (1 KB), stored in the NVM file by the caller.
		virtual void SetEEPROM(const u8* data) = 0;
		virtual void GetEEPROM(u8* data) const = 0;
		virtual bool IsEEPROMDirty() const = 0;
		virtual void ClearEEPROMDirty() = 0;
		// The RTC (its rtc_read/rtc_write let the caller keep the time).
		virtual RTCEEPROM& GetRTCEEPROM() = 0;
	};
} // namespace Mecha
