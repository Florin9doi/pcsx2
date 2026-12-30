// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "SIO/GameStudio/GBCart.h"

#include "fmt/format.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <ctime>

static constexpr u16 HEADER_TITLE = 0x134;
static constexpr u16 HEADER_TYPE = 0x147;
static constexpr u16 HEADER_RAM_SIZE = 0x149;

GBCart::Mapper GBCart::GetMapper(u8 type)
{
	switch (type)
	{
		case 0x01: // MBC1
		case 0x02: // + RAM
		case 0x03: // + RAM + battery
			return Mapper::MBC1;

		case 0x05: // MBC2 (has its own RAM)
		case 0x06: // + battery
			return Mapper::MBC2;

		case 0x0F: // MBC3 + clock + battery
		case 0x10: // + clock + RAM + battery
		case 0x11: // MBC3
		case 0x12: // + RAM
		case 0x13: // + RAM + battery
			return Mapper::MBC3;

		case 0x19: // MBC5
		case 0x1A: // + RAM
		case 0x1B: // + RAM + battery
		case 0x1C: // + rumble
		case 0x1D: // + rumble + RAM
		case 0x1E: // + rumble + RAM + battery
			return Mapper::MBC5;

		// Not official values. The games on the Game Studio disc have them.
		case 0x97:
		case 0x98:
		case 0x99:
			return Mapper::Datel;

		default:
			return Mapper::None;
	}
}

const char* GBCart::GetMapperName(Mapper mapper)
{
	switch (mapper)
	{
		case Mapper::MBC1:
			return "MBC1";
		case Mapper::MBC2:
			return "MBC2";
		case Mapper::MBC3:
			return "MBC3";
		case Mapper::MBC5:
			return "MBC5";
		case Mapper::Datel:
			return "Datel";
		default:
			return "no mapper";
	}
}

void GBCart::Insert(std::vector<u8> rom, std::span<const u8> save, bool flash_cart)
{
	*this = GBCart();
	m_rom = std::move(rom);
	m_flash_cart = flash_cart;
	if (flash_cart)
		m_rom.resize(FLASH_SIZE, 0xFF);

	const u32 banks = static_cast<u32>((m_rom.size() + ROM_BANK_SIZE - 1) / ROM_BANK_SIZE);
	m_rom_bank_mask = std::bit_ceil(std::max(banks, 2u)) - 1;
	m_type = (m_rom.size() > HEADER_TYPE) ? m_rom[HEADER_TYPE] : 0;
	// The mapper of the flash cartridge doesn't depend on what was written to it.
	m_mapper = flash_cart ? Mapper::Datel : GetMapper(m_type);

	if (m_mapper == Mapper::Datel)
		return;

	size_t ram_size = 0;
	if (m_mapper == Mapper::MBC2)
	{
		ram_size = 0x200;
	}
	else if (m_rom.size() > HEADER_RAM_SIZE)
	{
		static constexpr u32 ram_sizes[] = {0, 0x800, 0x2000, 0x8000, 0x20000, 0x10000};
		const u8 index = m_rom[HEADER_RAM_SIZE];
		ram_size = (index < std::size(ram_sizes)) ? ram_sizes[index] : 0;
	}

	m_battery = (m_type == 0x03 || m_type == 0x06 || m_type == 0x09 || m_type == 0x0F || m_type == 0x10 ||
				 m_type == 0x13 || m_type == 0x1B || m_type == 0x1E);
	m_has_clock = (m_type == 0x0F || m_type == 0x10);
	// Without a memory bank controller there is nothing that could disable the RAM.
	m_ram_enabled = (m_mapper == Mapper::None);

	m_ram.resize(ram_size, 0xFF);
	if (m_battery)
		std::copy_n(save.begin(), std::min(save.size(), m_ram.size()), m_ram.begin());

	m_clock_time = static_cast<s64>(std::time(nullptr));
	if (m_has_clock)
	{
		if (save.size() > m_ram.size())
			LoadClock(save.subspan(m_ram.size()));
		else
			m_save_dirty = true; // A new clock starts now and has to be saved, otherwise it starts again each time.
	}
}

u8 GBCart::ReadRom(u32 bank, u16 address) const
{
	const size_t offset = static_cast<size_t>(bank & m_rom_bank_mask) * ROM_BANK_SIZE + (address & (ROM_BANK_SIZE - 1));
	return (offset < m_rom.size()) ? m_rom[offset] : 0xFF;
}

bool GBCart::GetRamOffset(u16 address, u32* offset) const
{
	if (!m_ram_enabled || m_ram.empty())
		return false;

	u32 bank = 0;
	switch (m_mapper)
	{
		case Mapper::MBC1:
			bank = m_mode ? m_ram_bank : 0;
			break;

		case Mapper::MBC3:
			if (m_ram_bank >= 0x08)
				return false;
			bank = m_ram_bank;
			break;

		case Mapper::MBC5:
			// Bit 3 is the motor on cartridges with rumble.
			bank = m_ram_bank & ((m_type >= 0x1C) ? 0x07 : 0x0F);
			break;

		default:
			break;
	}

	// Smaller chips are mirrored. All sizes are powers of two.
	*offset = (bank * RAM_BANK_SIZE + (address & (RAM_BANK_SIZE - 1))) & (static_cast<u32>(m_ram.size()) - 1);
	return true;
}

u8 GBCart::Read(u16 address) const
{
	if (address < 0x4000)
		return ReadRom((m_mapper == Mapper::MBC1 && m_mode) ? (m_ram_bank << 5) : 0, address);

	if (address < 0x8000)
	{
		u32 bank = m_rom_bank;
		if (m_mapper == Mapper::MBC1)
			bank |= m_ram_bank << 5;
		else if (m_mapper == Mapper::Datel)
			bank |= m_ram_bank << 4;
		return ReadRom(bank, address);
	}

	if (address >= 0xA000 && address < 0xC000)
	{
		u32 offset;
		if (GetRamOffset(address, &offset))
			return (m_mapper == Mapper::MBC2) ? (m_ram[offset] | 0xF0) : m_ram[offset];
		if (m_has_clock && m_ram_enabled && m_ram_bank >= 0x08 && m_ram_bank <= 0x0C)
			return m_clock_latched.regs[m_ram_bank - 0x08];
	}

	return 0xFF;
}

void GBCart::Write(u16 address, u8 value)
{
	if (address >= 0xA000 && address < 0xC000)
	{
		u32 offset;
		if (GetRamOffset(address, &offset))
		{
			m_save_dirty |= m_battery && (m_ram[offset] != value);
			m_ram[offset] = value;
		}
		else if (m_has_clock && m_ram_enabled && m_ram_bank >= 0x08 && m_ram_bank <= 0x0C)
		{
			AdvanceClock();
			m_clock.regs[m_ram_bank - 0x08] = value;
			m_save_dirty = true;
		}
		return;
	}

	if (address >= 0x8000)
		return;

	switch (m_mapper)
	{
		case Mapper::MBC1:
			if (address < 0x2000)
				m_ram_enabled = (value & 0x0F) == 0x0A;
			else if (address < 0x4000)
				m_rom_bank = std::max(value & 0x1F, 1);
			else if (address < 0x6000)
				m_ram_bank = value & 0x03;
			else
				m_mode = (value & 0x01) != 0;
			break;

		case Mapper::MBC2:
			// One register each, selected by bit 8 of the address.
			if (address >= 0x4000)
				break;
			if (address & 0x100)
				m_rom_bank = std::max(value & 0x0F, 1);
			else
				m_ram_enabled = (value & 0x0F) == 0x0A;
			break;

		case Mapper::MBC3:
			if (address < 0x2000)
			{
				m_ram_enabled = (value & 0x0F) == 0x0A;
			}
			else if (address < 0x4000)
			{
				// 8 bits instead of 7 for the MBC30, it makes no difference for smaller ROMs.
				m_rom_bank = std::max<u8>(value, 1);
			}
			else if (address < 0x6000)
			{
				m_ram_bank = value & 0x0F;
			}
			else
			{
				if (m_latch == 0 && value == 1)
				{
					AdvanceClock();
					m_clock_latched = m_clock;
				}
				m_latch = value;
			}
			break;

		case Mapper::MBC5:
			if (address < 0x2000)
				m_ram_enabled = (value == 0x0A);
			else if (address < 0x3000)
				m_rom_bank = (m_rom_bank & 0x100) | value;
			else if (address < 0x4000)
				m_rom_bank = (m_rom_bank & 0xFF) | ((value & 0x01) << 8);
			else if (address < 0x6000)
				m_ram_bank = value & 0x0F;
			break;

		case Mapper::Datel:
			// Taken from what the disc writes, the real address decoding is not known. Type 98h selects all 32 banks with
			// the first register, type 99h selects the upper 16 with the second.
			if (address >= 0x3FC0 && address < 0x4000)
				m_ram_bank = value & 0x01;
			else if (address >= 0x3F00 && address < 0x3FC0)
				m_rom_bank = value & 0x1F;
			break;

		default:
			break;
	}
}

void GBCart::EraseFlash()
{
	if (m_flash_cart)
		std::fill(m_rom.begin(), m_rom.end(), static_cast<u8>(0xFF));
}

void GBCart::ProgramFlash(u8 bank, u16 offset, std::span<const u8> data)
{
	if (!m_flash_cart)
		return;

	// Programming can only clear bits, setting them needs an erase.
	size_t pos = static_cast<size_t>(bank) * ROM_BANK_SIZE + m_ram_bank * (FLASH_SIZE / 2) + (offset & (ROM_BANK_SIZE - 1));
	for (const u8 value : data)
	{
		m_rom[pos % FLASH_SIZE] &= value;
		pos++;
	}
}

std::vector<u8> GBCart::GetFlashImage() const
{
	size_t size = m_rom.size();
	while (size > ROM_BANK_SIZE * 2 &&
		   std::all_of(m_rom.begin() + size / 2, m_rom.begin() + size, [](u8 value) { return value == 0xFF; }))
	{
		size /= 2;
	}
	return std::vector<u8>(m_rom.begin(), m_rom.begin() + size);
}

void GBCart::AdvanceClock()
{
	const s64 now = static_cast<s64>(std::time(nullptr));
	const s64 elapsed = std::max<s64>(now - m_clock_time, 0);
	m_clock_time = now;

	u8* const regs = m_clock.regs;
	if (elapsed == 0 || (regs[4] & CLOCK_HALT))
		return;

	const s64 days = regs[3] | ((regs[4] & CLOCK_DAY_HIGH) << 8);
	const s64 total = ((days * 24 + regs[2]) * 60 + regs[1]) * 60 + regs[0] + elapsed;
	const s64 new_days = total / (24 * 60 * 60);
	regs[0] = static_cast<u8>(total % 60);
	regs[1] = static_cast<u8>(total / 60 % 60);
	regs[2] = static_cast<u8>(total / (60 * 60) % 24);
	regs[3] = static_cast<u8>(new_days);
	regs[4] = static_cast<u8>((regs[4] & CLOCK_CARRY) | ((new_days >> 8) & CLOCK_DAY_HIGH) | ((new_days > 0x1FF) ? CLOCK_CARRY : 0));
}

// 5 registers and 5 latched registers as 32 bit values, then the time when they were saved (64 bit, or 32 bit in old files).
void GBCart::LoadClock(std::span<const u8> data)
{
	if (data.size() < CLOCK_SAVE_SIZE - 4)
		return;

	for (u32 i = 0; i < 5; i++)
	{
		m_clock.regs[i] = data[i * 4];
		m_clock_latched.regs[i] = data[20 + i * 4];
	}
	s64 time = 0;
	std::memcpy(&time, &data[40], std::min<size_t>(data.size() - 40, sizeof(time)));
	m_clock_time = time;
}

std::vector<u8> GBCart::GetSave() const
{
	std::vector<u8> save(m_ram);
	if (m_has_clock)
	{
		u8 data[CLOCK_SAVE_SIZE] = {};
		for (u32 i = 0; i < 5; i++)
		{
			data[i * 4] = m_clock.regs[i];
			data[20 + i * 4] = m_clock_latched.regs[i];
		}
		std::memcpy(&data[40], &m_clock_time, sizeof(m_clock_time));
		save.insert(save.end(), std::begin(data), std::end(data));
	}
	return save;
}

std::string GBCart::GetDescription() const
{
	std::string title;
	for (u16 i = HEADER_TITLE; i < HEADER_TITLE + 15 && i < m_rom.size() && m_rom[i] >= 0x20 && m_rom[i] < 0x7F; i++)
		title += static_cast<char>(m_rom[i]);

	return fmt::format("'{}', type {:02X} ({}), {} KB ROM, {} bytes RAM{}{}", title, m_type, GetMapperName(m_mapper),
		m_rom.size() / 1024, m_ram.size(), m_battery ? ", battery" : "", m_has_clock ? ", clock" : "");
}
