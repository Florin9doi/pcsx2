// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Defs.h"

#include <span>
#include <string>
#include <vector>

// A GB cartridge as seen from its edge connector: ROM, battery RAM, clock and the memory bank controller.
class GBCart
{
public:
	enum class Mapper : u8
	{
		None, // ROM only, or ROM + RAM without banking
		MBC1,
		MBC2,
		MBC3,
		MBC5,
		Datel, // "Games-to-Go" flash cartridge
	};

	static constexpr u32 ROM_BANK_SIZE = 0x4000;
	static constexpr u32 RAM_BANK_SIZE = 0x2000;
	// SST39SF040, the chip whose ID the Game Studio disc accepts.
	static constexpr u32 FLASH_SIZE = 0x80000;
	static constexpr u16 FLASH_ID = 0xBFB7;

	// Cartridge type byte of the header (0x147). Types without a known mapper are treated as ROM only.
	static Mapper GetMapper(u8 type);
	static const char* GetMapperName(Mapper mapper);

	// Plugs in a cartridge. save is the content of a .sav file and can be empty.
	void Insert(std::vector<u8> rom, std::span<const u8> save, bool flash_cart);

	u8 Read(u16 address) const;
	void Write(u16 address, u8 value);

	bool IsFlashCart() const { return m_flash_cart; }
	void EraseFlash();
	void ProgramFlash(u8 bank, u16 offset, std::span<const u8> data);
	// Content of the flash without the erased part at its end.
	std::vector<u8> GetFlashImage() const;

	bool HasBattery() const { return m_battery; }
	bool IsRamEnabled() const { return m_ram_enabled; }
	bool IsSaveDirty() const { return m_save_dirty; }
	void ClearSaveDirty() { m_save_dirty = false; }
	// RAM, followed by the clock in the format used by most GB emulators.
	std::vector<u8> GetSave() const;

	std::string GetDescription() const;

private:
	// Seconds, minutes, hours, low 8 bits of the day, and day bit 8 / halt / day carry.
	struct ClockRegs
	{
		u8 regs[5] = {};
	};

	static constexpr u8 CLOCK_DAY_HIGH = 0x01;
	static constexpr u8 CLOCK_HALT = 0x40;
	static constexpr u8 CLOCK_CARRY = 0x80;
	static constexpr size_t CLOCK_SAVE_SIZE = 48;

	u8 ReadRom(u32 bank, u16 address) const;
	bool GetRamOffset(u16 address, u32* offset) const;
	void AdvanceClock();
	void LoadClock(std::span<const u8> data);

	std::vector<u8> m_rom;
	std::vector<u8> m_ram;
	u32 m_rom_bank_mask = 0;
	u8 m_type = 0;
	Mapper m_mapper = Mapper::None;
	bool m_battery = false;
	bool m_has_clock = false;
	bool m_flash_cart = false;
	bool m_save_dirty = false;

	// Registers of the memory bank controller.
	bool m_ram_enabled = false;
	bool m_mode = false; // MBC1 banking mode
	u16 m_rom_bank = 1;
	u8 m_ram_bank = 0; // MBC1: also the upper bits of the ROM bank, Datel: the half of the flash
	u8 m_latch = 0xFF;

	ClockRegs m_clock;
	ClockRegs m_clock_latched;
	s64 m_clock_time = 0; // host time of m_clock
};
