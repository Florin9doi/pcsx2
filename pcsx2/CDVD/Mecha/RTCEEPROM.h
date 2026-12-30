// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Types.h"

#include <array>
#include <functional>
#include <vector>

namespace Mecha
{
	class StateStream;

	// The RTC + EEPROM chip on the serial engine of the MechaCon (Dragon and the late SPC970 boards, which probe
	// for it). A transfer is full duplex: the bytes the firmware sent are replaced with the chip's answer.
	//
	// The first byte is a command: 0xA8|a8 read words from the EEPROM, 0xA4|a8 write words (a page of 8), 0xA3
	// enable and 0xA0 disable writes; the byte after it is the low 8 bits of the word address. Anything else is the
	// RTC: the high nibble is the register, the low nibble the transfer mode (1 burst write, 5 burst read, 8 write
	// one, C read one), bursts wrap from register F to 0. Registers 0-6 are seconds to year in BCD.
	class RTCEEPROM
	{
	public:
		static constexpr u32 EEPROM_SIZE = 0x400;

		// Clears the RTC's other registers and disables writes. `reg_f` and `reg_e` are registers F and E of a
		// running clock.
		void Reset(u8 reg_f, u8 reg_e = 0);
		void Transfer(std::vector<u8>& data);
		// The RTC registers and the write enable, not the EEPROM.
		void DoState(StateStream& s);

		std::array<u8, EEPROM_SIZE> eeprom{};
		bool eeprom_dirty = false;

		// Clock: by default registers 0-6 follow the host clock. With these set, the caller keeps the time: rtc_read
		// fills the 7 registers, rtc_write gets one register written by the firmware.
		std::function<void(u8* regs)> rtc_read;
		std::function<void(int reg, u8 value)> rtc_write;
		void (*log_func)(const char* msg) = nullptr;

	private:
		u8 ReadRegister(int reg) const;
		void WriteRegister(int reg, u8 value);
		void Log(const char* fmt, ...) const;

		std::array<u8, 16> m_rtc_regs{};
		s64 m_rtc_offset = 0; // the time, as an offset to the host clock
		bool m_write_enabled = false;
	};
} // namespace Mecha
