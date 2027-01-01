// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "SIO/Memcard/PocketStationDevice.h"
#include "CDVD/Mecha/MechaBoard.h"

#include "common/Console.h"

#include <algorithm>
#include <cstring>
#include <ctime>

// Needs proper testing: written from psx-spx and the kernel of the J110 BIOS, tested with the PS2 games in
// devtools/pocketstation/NOTES.md only.

using PocketStation::Unit;

static u8 ToBCD(int value)
{
	return static_cast<u8>(((value / 10) % 10) << 4 | (value % 10));
}

static int FromBCD(u8 value)
{
	return (value >> 4) * 10 + (value & 0x0F);
}

static u32 ReverseBits(u32 v)
{
	v = ((v >> 1) & 0x55555555u) | ((v & 0x55555555u) << 1);
	v = ((v >> 2) & 0x33333333u) | ((v & 0x33333333u) << 2);
	v = ((v >> 4) & 0x0F0F0F0Fu) | ((v & 0x0F0F0F0Fu) << 4);
	v = ((v >> 8) & 0x00FF00FFu) | ((v & 0x00FF00FFu) << 8);
	return (v >> 16) | (v << 16);
}

Unit::Unit(const u8* bios, const u8* flash)
	: m_cpu(*this)
{
	std::memcpy(m_bios.data(), bios, BIOS_SIZE);
	std::memcpy(m_flash.data(), flash, FLASH_SIZE);
	PowerOn();
}

Unit::~Unit() = default;

void Unit::PowerOn()
{
	m_ram.fill(0);
	m_dirty.reset();

	// Extra flash: serial number, LCD calibration (values of psx-spx's unit). MGS Integral checks that the serial number
	// doesn't change, so it is the same for every card.
	m_extra_flash.fill(0xFF);
	static constexpr u16 extra[] = {0x6BE7, 0x426C, 0x05CA, 0xFFFF, 0x001A, 0xFFFF, 0x0010, 0xFFFF};
	for (size_t i = 0; i < std::size(extra); i++)
	{
		m_extra_flash[i * 2] = static_cast<u8>(extra[i]);
		m_extra_flash[i * 2 + 1] = static_cast<u8>(extra[i] >> 8);
	}

	m_f_ctrl = 0;
	m_f_bank_flg = 0;
	m_f_bank_val.fill(0);
	m_f_wait1 = 0;
	m_f_wait2 = 0x14;
	m_flash_unlock = 0;
	m_flash_sector = -1;
	m_flash_written = 0;
	UpdateVirtualMap();

	m_int_latch = 0;
	m_int_mask = 0;
	m_com_irq_level = false;

	m_timers = {};
	m_clk_mode = 7;
	m_clk_ready_delay = 0;
	m_halted = false;

	m_rtc_mode = 0;
	m_rtc_adjust_writes = 0;
	SetClockToHostTime();
	m_rtc_sub = 0;
	m_rtc_frac = 0;

	m_com_mode = 0;
	m_com_ctrl1 = 0;
	m_com_stat1 = 2;
	m_com_stat2 = 0;
	m_com_rx = 0;
	m_com_tx = 0;
	m_selected = false;
	m_ack = false;

	m_lcd_mode = 0;
	m_lcd_cal = 0;
	m_vram.fill(0);
	m_iop_ctrl = 0;
	m_iop_data = 0x22;
	m_dac_ctrl = 0;
	m_dac_data = 0;
	m_batt_ctrl = 3;
	m_irda_mode = 2;
	m_irda_data = 0;

	m_cycles_ahead = 0;
	m_cycle_frac = 0.0;
	m_seconds_since_power_on = 0.0;
	m_clock_set = false;

	m_cpu.Reset();
	UpdateInterrupts();
}

void Unit::SetClockToHostTime()
{
	const std::time_t now = std::time(nullptr);
	std::tm tm = {};
#ifdef _WIN32
	localtime_s(&tm, &now);
#else
	localtime_r(&now, &tm);
#endif
	m_rtc_sec = ToBCD(std::min(tm.tm_sec, 59));
	m_rtc_min = ToBCD(tm.tm_min);
	m_rtc_hour = ToBCD(tm.tm_hour);
	m_rtc_dow = static_cast<u8>(tm.tm_wday + 1);
	m_rtc_day = ToBCD(tm.tm_mday);
	m_rtc_month = ToBCD(tm.tm_mon + 1);
	m_rtc_year = ToBCD(tm.tm_year % 100);

	// The century and the year of the last check (for the change of the century) are in the RAM of the kernel.
	m_ram[0xCF] = ToBCD((tm.tm_year + 1900) / 100);
	m_ram[0xCD] = m_rtc_year;
}

void Unit::SetDocked(bool docked)
{
	if (m_docked == docked)
		return;

	m_docked = docked;
	if (!docked && m_selected)
	{
		m_selected = false;
		m_com_stat1 |= 2;
	}

	// The docking interrupt comes on both edges.
	RaiseInterrupt(INT_DOCK);
}

void Unit::SetButtons(u8 buttons)
{
	m_buttons = buttons & 0x1F;
	UpdateInterrupts();
}

u32 Unit::GetClockHz() const
{
	const u32 mode = m_clk_mode & 0x0F;
	if (mode == 0)
		return 32768;
	if (mode <= 5)
		return (31u * 0x8000u) >> (5 - mode);
	if (mode == 6)
		return 61u * 0x8000u;
	if (mode == 7)
		return 61u * 0x10000u;
	return 61u * 0x20000u;
}

void Unit::RunSeconds(double seconds)
{
	m_seconds_since_power_on += seconds;
	if (!m_clock_set && m_seconds_since_power_on >= 1.0)
	{
		// Needs proper testing: the kernel is done with its reset after a second (J110, J061 not tried).
		m_clock_set = true;
		SetClockToHostTime();
	}

	m_cycle_frac += seconds * static_cast<double>(GetClockHz());
	s64 cycles = static_cast<s64>(m_cycle_frac);
	m_cycle_frac -= static_cast<double>(cycles);

	const s64 taken = std::min(cycles, m_cycles_ahead);
	cycles -= taken;
	m_cycles_ahead -= taken;
	if (cycles > 0)
		RunCycles(cycles);
}

void Unit::RunCycles(s64 cycles)
{
	while (cycles > 0)
	{
		if (m_halted)
		{
			// Only the RTC runs while the clock is stopped, its interrupt or a button wakes the CPU up.
			const u32 chunk = static_cast<u32>(std::min<s64>(cycles, std::max<u32>(GetClockHz() / 256, 1)));
			m_rtc_frac += static_cast<u64>(chunk) * 32768;
			const u32 hz = GetClockHz();
			AdvanceRTC(static_cast<u32>(m_rtc_frac / hz));
			m_rtc_frac %= hz;
			UpdateInterrupts();
			cycles -= chunk;
			continue;
		}

		const s32 slice = static_cast<s32>(std::min<s64>(cycles, 32));
		s32 used = m_cpu.Run(slice);
		if (m_cpu.IsIdle() || used <= 0)
			used = slice;
		Advance(static_cast<u32>(used));
		cycles -= used;
	}
}

void Unit::Advance(u32 cycles)
{
	static constexpr u32 dividers[4] = {2, 32, 512, 2};
	for (u32 i = 0; i < m_timers.size(); i++)
	{
		Timer& t = m_timers[i];
		if (!(t.mode & 4))
			continue;

		t.prescale += cycles;
		const u32 div = dividers[t.mode & 3];
		u32 ticks = t.prescale / div;
		t.prescale %= div;
		if (ticks <= t.count)
		{
			t.count -= ticks;
			continue;
		}

		ticks -= t.count + 1;
		t.count = t.reload - (ticks % (t.reload + 1));
		RaiseInterrupt((i == 2) ? (1u << 13) : (1u << (7 + i)));
	}

	if (m_clk_ready_delay > 0)
		m_clk_ready_delay = (m_clk_ready_delay > cycles) ? (m_clk_ready_delay - cycles) : 0;

	const u32 hz = GetClockHz();
	m_rtc_frac += static_cast<u64>(cycles) * 32768;
	AdvanceRTC(static_cast<u32>(m_rtc_frac / hz));
	m_rtc_frac %= hz;

	UpdateInterrupts();
}

void Unit::AdvanceRTC(u32 ticks)
{
	if (ticks == 0)
		return;

	if (m_rtc_mode & 1)
	{
		// Paused: the interrupt runs at 4096 Hz, the time doesn't change.
		const u32 edges = ((m_rtc_sub & 7) + ticks) / 8;
		m_rtc_sub = (m_rtc_sub + ticks) & 0x7FFF;
		if (edges)
			RaiseInterrupt(INT_RTC);
		return;
	}

	m_rtc_sub += ticks;
	while (m_rtc_sub >= 32768)
	{
		m_rtc_sub -= 32768;
		TickSecond();
		RaiseInterrupt(INT_RTC);
	}
}

void Unit::TickSecond()
{
	const auto inc = [](u8& bcd, int wrap_at, int reset_to) {
		int v = FromBCD(bcd) + 1;
		const bool carry = v >= wrap_at;
		if (carry)
			v = reset_to;
		bcd = ToBCD(v);
		return carry;
	};

	if (!inc(m_rtc_sec, 60, 0) || !inc(m_rtc_min, 60, 0) || !inc(m_rtc_hour, 24, 0))
		return;

	m_rtc_dow = (m_rtc_dow >= 7) ? 1 : (m_rtc_dow + 1);
	static constexpr int month_days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	const int month = std::clamp(FromBCD(m_rtc_month), 1, 12);
	const int year = FromBCD(m_rtc_year);
	const int days = month_days[month - 1] + ((month == 2 && (year % 4) == 0) ? 1 : 0);
	if (!inc(m_rtc_day, days + 1, 1) || !inc(m_rtc_month, 13, 1))
		return;
	inc(m_rtc_year, 100, 0);
}

void Unit::IncrementRTCField(u32 field)
{
	const auto inc = [](u8& bcd, int wrap_at, int reset_to) {
		const int v = FromBCD(bcd) + 1;
		bcd = ToBCD((v >= wrap_at) ? reset_to : v);
	};

	switch (field)
	{
		case 0: inc(m_rtc_sec, 60, 0); break;
		case 1: inc(m_rtc_min, 60, 0); break;
		case 2: inc(m_rtc_hour, 24, 0); break;
		case 3: m_rtc_dow = (m_rtc_dow >= 7) ? 1 : (m_rtc_dow + 1); break;
		case 4: inc(m_rtc_day, 32, 1); break;
		case 5: inc(m_rtc_month, 13, 1); break;
		case 6: inc(m_rtc_year, 100, 0); break;
		default: break;
	}
}

void Unit::RaiseInterrupt(u32 bits)
{
	m_int_latch |= bits;
	UpdateInterrupts();
}

u32 Unit::GetIntInput() const
{
	const bool rtc_level = (m_rtc_mode & 1) ? ((m_rtc_sub & 7) < 4) : (m_rtc_sub < 16384);
	return m_buttons | (m_com_irq_level ? INT_COM : 0) | (rtc_level ? INT_RTC : 0) | (m_docked ? INT_DOCK : 0);
}

u32 Unit::GetIntLatch() const
{
	// The buttons are level triggered and not latched.
	return (m_int_latch | m_buttons) & m_int_mask;
}

void Unit::UpdateInterrupts()
{
	const u32 latch = GetIntLatch();
	m_cpu.SetIRQ((latch & ~INT_FIQ_MASK) != 0);
	m_cpu.SetFIQ((latch & INT_FIQ_MASK) != 0);
	if (m_halted && (latch & INT_WAKEUP))
		m_halted = false;
}

void Unit::UpdateComInterrupt()
{
	const bool level = (m_com_stat2 & m_com_ctrl1 & 3) != 0;
	if (level && !m_com_irq_level)
		m_int_latch |= INT_COM;
	m_com_irq_level = level;
	UpdateInterrupts();
}

void Unit::UpdateVirtualMap()
{
	// F_BANK_VAL is indexed by the physical bank and holds the virtual one.
	m_virt_map.fill(-1);
	if (!(m_f_ctrl & 2))
		return;

	for (u32 p = 0; p < 16; p++)
	{
		if (!(m_f_bank_flg & (1u << p)))
			continue;
		const u32 v = m_f_bank_val[p] & 0xF;
		if (m_virt_map[v] >= 0)
		{
			// Two blocks at one address: the hardware rejects the whole mapping.
			m_f_ctrl &= ~2u;
			m_virt_map.fill(-1);
			return;
		}
		m_virt_map[v] = static_cast<s8>(p);
	}
}

// Memory

u32 Unit::Read32(u32 addr)
{
	addr &= ~3u;
	switch (addr >> 24)
	{
		case 0x00:
		{
			u32 v;
			if (m_f_ctrl & 1)
				std::memcpy(&v, &m_ram[addr & 0x7FF], 4);
			else
				std::memcpy(&v, &m_bios[addr & (BIOS_SIZE - 1)], 4);
			return v;
		}
		case 0x02:
		{
			if (addr >= 0x02020000)
				return 0;
			const s8 p = m_virt_map[(addr >> 13) & 0xF];
			if (p < 0)
				return 0;
			u32 v;
			std::memcpy(&v, &m_flash[static_cast<u32>(p) * 0x2000 + (addr & 0x1FFF)], 4);
			return v;
		}
		case 0x04:
		{
			u32 v;
			std::memcpy(&v, &m_bios[addr & (BIOS_SIZE - 1)], 4);
			return v;
		}
		case 0x08:
		{
			u32 v;
			std::memcpy(&v, &m_flash[addr & (FLASH_SIZE - 1)], 4);
			return v;
		}
		case 0x06:
		case 0x0A:
		case 0x0B:
		case 0x0C:
		case 0x0D:
			return ReadIO(addr);
		default:
			return 0;
	}
}

u16 Unit::Read16(u32 addr)
{
	return static_cast<u16>(Read32(addr) >> ((addr & 2) * 8));
}

u8 Unit::Read8(u32 addr)
{
	if ((addr >> 24) == 0 && (m_f_ctrl & 1))
		return m_ram[addr & 0x7FF];
	return static_cast<u8>(Read32(addr) >> ((addr & 3) * 8));
}

void Unit::Write32(u32 addr, u32 value)
{
	addr &= ~3u;
	switch (addr >> 24)
	{
		case 0x00:
			std::memcpy(&m_ram[addr & 0x7FF], &value, 4);
			break;
		case 0x08:
			WriteFlash(addr, static_cast<u16>(value));
			WriteFlash(addr + 2, static_cast<u16>(value >> 16));
			break;
		case 0x06:
		case 0x0A:
		case 0x0B:
		case 0x0C:
		case 0x0D:
			WriteIO(addr, value);
			break;
		default:
			break;
	}
}

void Unit::Write16(u32 addr, u16 value)
{
	addr &= ~1u;
	switch (addr >> 24)
	{
		case 0x00:
			std::memcpy(&m_ram[addr & 0x7FF], &value, 2);
			break;
		case 0x08:
			WriteFlash(addr, value);
			break;
		case 0x0D:
			if ((addr & 0xFFFFFF80u) == 0x0D000100u)
			{
				u32& row = m_vram[(addr >> 2) & 31];
				const u32 shift = (addr & 2) * 8;
				row = (row & ~(0xFFFFu << shift)) | (static_cast<u32>(value) << shift);
				break;
			}
			[[fallthrough]];
		case 0x06:
		case 0x0A:
		case 0x0B:
		case 0x0C:
			WriteIO(addr & ~3u, static_cast<u32>(value) << ((addr & 2) * 8));
			break;
		default:
			break;
	}
}

void Unit::Write8(u32 addr, u8 value)
{
	switch (addr >> 24)
	{
		case 0x00:
			m_ram[addr & 0x7FF] = value;
			break;
		case 0x0D:
			if ((addr & 0xFFFFFF80u) == 0x0D000100u)
			{
				u32& row = m_vram[(addr >> 2) & 31];
				const u32 shift = (addr & 3) * 8;
				row = (row & ~(0xFFu << shift)) | (static_cast<u32>(value) << shift);
				break;
			}
			[[fallthrough]];
		case 0x06:
		case 0x0A:
		case 0x0B:
		case 0x0C:
			WriteIO(addr & ~3u, static_cast<u32>(value) << ((addr & 3) * 8));
			break;
		default:
			break;
	}
}

void Unit::WriteFlash(u32 addr, u16 value)
{
	// Writing a sector: F_WAIT2 = 21h (or 41h for the extra flash), the unlock sequence, then 64 halfwords.
	const u32 offset = addr & (FLASH_SIZE - 1);
	if (!(m_f_wait2 & 1))
		return;

	if (m_flash_unlock < 3)
	{
		static constexpr u32 unlock_addr[3] = {0x55AA, 0x2A54, 0x55AA};
		static constexpr u8 unlock_data[3] = {0xAA, 0x55, 0xA0};
		if (offset == unlock_addr[m_flash_unlock] && (value & 0xFF) == unlock_data[m_flash_unlock])
			m_flash_unlock++;
		else
			m_flash_unlock = 0;
		m_flash_sector = -1;
		m_flash_written = 0;
		return;
	}

	if (m_f_wait2 & 0x40)
	{
		if (offset < m_extra_flash.size() - 1)
		{
			m_extra_flash[offset] = static_cast<u8>(value);
			m_extra_flash[offset + 1] = static_cast<u8>(value >> 8);
		}
		return;
	}

	if (!(m_f_wait2 & 0x20))
		return;

	const u32 sector = offset / SECTOR_SIZE;
	if (m_flash_sector != static_cast<s32>(sector))
	{
		m_flash_sector = static_cast<s32>(sector);
		m_flash_written = 0;
		std::memcpy(m_flash_page.data(), &m_flash[sector * SECTOR_SIZE], SECTOR_SIZE);
	}

	m_flash_page[offset & (SECTOR_SIZE - 1)] = static_cast<u8>(value);
	m_flash_page[(offset + 1) & (SECTOR_SIZE - 1)] = static_cast<u8>(value >> 8);
	m_flash_written += 2;
	if (m_flash_written >= SECTOR_SIZE)
	{
		std::memcpy(&m_flash[sector * SECTOR_SIZE], m_flash_page.data(), SECTOR_SIZE);
		m_dirty.set(sector);
		m_flash_unlock = 0;
		m_flash_sector = -1;
		m_flash_written = 0;
	}
}

bool Unit::TakeDirtySector(u32* sector)
{
	if (m_dirty.none())
		return false;
	for (u32 i = 0; i < NUM_SECTORS; i++)
	{
		if (m_dirty.test(i))
		{
			m_dirty.reset(i);
			*sector = i;
			return true;
		}
	}
	return false;
}

u32 Unit::ReadIO(u32 addr)
{
	switch (addr >> 20)
	{
		case 0x060: // memory control
			if (addr >= 0x06000300 && addr < 0x06000400)
			{
				u32 v;
				std::memcpy(&v, &m_extra_flash[addr & 0xFC], 4);
				return v;
			}
			if (addr >= 0x06000100 && addr < 0x06000140)
				return m_f_bank_val[(addr >> 2) & 15];
			switch (addr)
			{
				case 0x06000000: return m_f_ctrl;
				case 0x06000004: return 0;
				case 0x06000008: return m_f_bank_flg;
				case 0x0600000C:
				case 0x06000010: return m_f_wait2 | 4; // a write finishes at once
				default: return 0;
			}

		case 0x0A0: // interrupts
		case 0x0A1:
		case 0x0A2:
		case 0x0A3:
		case 0x0A4:
		case 0x0A5:
		case 0x0A6:
		case 0x0A7:
			if (addr == 0x0A000000)
				return GetIntLatch();
			if (addr == 0x0A000004)
				return GetIntInput();
			return m_int_mask;

		case 0x0A8: // timers
		case 0x0A9:
		case 0x0AA:
		case 0x0AB:
		case 0x0AC:
		case 0x0AD:
		case 0x0AE:
		case 0x0AF:
		{
			const u32 index = (addr >> 4) & 0xF;
			if (index > 2 || (addr & 0xC) == 0xC)
				return m_timers[0].reload;
			const Timer& t = m_timers[index];
			return ((addr & 0xC) == 0) ? t.reload : ((addr & 0xC) == 4) ? t.count : t.mode;
		}

		case 0x0B0: // clock
		case 0x0B1:
		case 0x0B2:
		case 0x0B3:
		case 0x0B4:
		case 0x0B5:
		case 0x0B6:
		case 0x0B7:
			return m_clk_mode | ((m_clk_ready_delay == 0) ? 0x10 : 0);

		case 0x0B8: // RTC
		case 0x0B9:
		case 0x0BA:
		case 0x0BB:
		case 0x0BC:
		case 0x0BD:
		case 0x0BE:
		case 0x0BF:
			if (addr == 0x0B800000)
				return m_rtc_mode;
			if (addr == 0x0B80000C)
				return m_rtc_day | (m_rtc_month << 8) | (m_rtc_year << 16);
			return m_rtc_sec | (m_rtc_min << 8) | (m_rtc_hour << 16) | (static_cast<u32>(m_rtc_dow) << 24);

		case 0x0C0: // serial port
			switch (addr)
			{
				case 0x0C000000: return m_com_mode;
				case 0x0C000004: m_com_polls++; return m_com_stat1;
				case 0x0C000008: return m_com_rx;
				case 0x0C000010: return m_com_ctrl1;
				case 0x0C000014: m_com_polls++; return m_com_stat2 & m_com_ctrl1 & 3;
				default: return m_selected ? 2 : 0;
			}

		case 0x0C8: // infrared
			return (addr & 4) ? m_irda_data : m_irda_mode;

		case 0x0D0: // LCD
			if (addr >= 0x0D000100 && addr < 0x0D000180)
				return m_vram[(addr >> 2) & 31];
			if (addr == 0x0D000000)
				return m_lcd_mode;
			if (addr == 0x0D000004)
				return m_lcd_cal;
			return 0;

		case 0x0D8: // ports, sound, battery
			switch (addr)
			{
				case 0x0D800000: return m_iop_ctrl;
				case 0x0D80000C: return (m_iop_data & 0x0F) | (m_docked ? 0x10 : 0);
				case 0x0D800010: return m_dac_ctrl;
				case 0x0D800014: return m_dac_data;
				case 0x0D800020: return m_batt_ctrl;
				default: return 0;
			}

		default:
			return 0;
	}
}

void Unit::WriteIO(u32 addr, u32 value)
{
	switch (addr >> 20)
	{
		case 0x060:
			if (addr >= 0x06000100 && addr < 0x06000140)
			{
				m_f_bank_val[(addr >> 2) & 15] = value & 0xF;
				UpdateVirtualMap();
				return;
			}
			switch (addr)
			{
				case 0x06000000:
					// Bit 0 (RAM at address 0) can't be cleared again.
					m_f_ctrl = (m_f_ctrl & 1) | (value & 3);
					UpdateVirtualMap();
					break;
				case 0x06000008:
					m_f_bank_flg = value & 0xFFFF;
					UpdateVirtualMap();
					break;
				case 0x0600000C:
					m_f_wait1 = value;
					break;
				case 0x06000010:
					m_f_wait2 = value & 0x7B;
					if (!(value & 1))
					{
						m_flash_unlock = 0;
						m_flash_sector = -1;
					}
					break;
				default:
					break;
			}
			return;

		case 0x0A0:
			if (addr == 0x0A000008)
				m_int_mask |= value & 0x3FFF;
			else if (addr == 0x0A00000C)
				m_int_mask &= ~value;
			else if (addr == 0x0A000010)
				m_int_latch &= ~value;
			UpdateInterrupts();
			return;

		case 0x0A8:
		{
			const u32 index = (addr >> 4) & 0xF;
			if (index > 2)
				return;
			Timer& t = m_timers[index];
			if ((addr & 0xC) == 0)
			{
				// Only while the timer is stopped, then it sets the count too.
				if (!(t.mode & 4))
				{
					t.reload = value & 0xFFFF;
					t.count = t.reload;
				}
			}
			else if ((addr & 0xC) == 8)
			{
				if ((value & 4) && !(t.mode & 4))
					t.prescale = 0;
				t.mode = value & 7;
			}
			return;
		}

		case 0x0B0:
			if (addr == 0x0B000000)
			{
				if ((value & 0xF) != (m_clk_mode & 0xF))
				{
					m_clk_mode = value & 0xF;
					m_rtc_frac = 0;
					m_clk_ready_delay = 64; // some programs wait for the ready bit to go from 0 to 1
				}
			}
			else if (addr == 0x0B000004 && (value & 1))
			{
				m_halted = true;
				UpdateInterrupts(); // a pending wakeup interrupt ends it at once
			}
			return;

		case 0x0B8:
			if (addr == 0x0B800000)
			{
				m_rtc_mode = value & 0xF;
				m_rtc_adjust_writes = 0;
			}
			else if (addr == 0x0B800004 && (value & 1))
			{
				// Two writes of 1 increment the selected value once.
				if ((++m_rtc_adjust_writes & 1) == 0)
					IncrementRTCField((m_rtc_mode >> 1) & 7);
			}
			return;

		case 0x0C0:
			switch (addr)
			{
				case 0x0C000000:
					m_com_mode = value & 7;
					if (value & 2)
					{
						// /ACK to the console: the byte was taken, the next one can come.
						m_ack = true;
						m_com_stat1 &= ~1u;
					}
					break;
				case 0x0C000008:
					m_com_tx = static_cast<u8>(value);
					break;
				case 0x0C000010:
					m_com_ctrl1 = value & 3;
					UpdateComInterrupt();
					break;
				case 0x0C000018:
					m_com_stat2 &= ~value;
					UpdateComInterrupt();
					break;
				default:
					break;
			}
			return;

		case 0x0C8:
			if (addr & 4)
				m_irda_data = value & 1;
			else
				m_irda_mode = value & 0xF;
			return;

		case 0x0D0:
			if (addr >= 0x0D000100 && addr < 0x0D000180)
				m_vram[(addr >> 2) & 31] = value;
			else if (addr == 0x0D000000)
				m_lcd_mode = value & 0xFF;
			else if (addr == 0x0D000004)
				m_lcd_cal = value & 0x3F;
			return;

		case 0x0D8:
			switch (addr)
			{
				case 0x0D800000: m_iop_ctrl = value & 0xF; break;
				case 0x0D800004: m_iop_data |= value & 0x6F; break;
				case 0x0D800008: m_iop_data &= ~value; break;
				case 0x0D800010: m_dac_ctrl = value & 1; break;
				case 0x0D800014: m_dac_data = value; break;
				case 0x0D800020: m_batt_ctrl = value & 7; break;
				default: break;
			}
			return;

		default:
			return;
	}
}

// Serial port

bool Unit::RunUntilAck(u32 max_cycles)
{
	m_ack = false;
	m_com_polls = 0;
	u32 total = 0;
	while (!m_ack && total < max_cycles && !m_halted)
	{
		s32 used = m_cpu.Run(4);
		if (m_cpu.IsIdle() || used <= 0)
			used = 4;
		Advance(static_cast<u32>(used));
		total += static_cast<u32>(used);

		// It polls the status without acknowledging: it waits for /SEL high, the byte won't get an /ACK.
		if (m_com_polls > 256)
			break;
	}
	m_cycles_ahead += total;
	return m_ack;
}

void Unit::RunUntilPoll(u32 max_cycles)
{
	m_com_polls = 0;
	for (u32 total = 0; total < max_cycles && m_com_polls == 0 && !m_halted; total += 4)
	{
		s32 used = m_cpu.Run(4);
		if (m_cpu.IsIdle() || used <= 0)
			used = 4;
		Advance(static_cast<u32>(used));
		m_cycles_ahead += used;
	}
}

u32 Unit::Transfer(const u8* in, u8* out, u32 size)
{
	std::fill(out, out + size, 0xFF);
	if (!m_docked || size == 0)
		return 0;

	m_selected = true;
	m_com_stat1 &= ~3u;
	m_com_stat2 |= 2;
	UpdateComInterrupt();

	u32 acked = 0;
	for (u32 i = 0; i < size; i++)
	{
		// The kernel clears the ready flag before it waits for a byte (also right after its /ACK), a byte sent earlier
		// would be lost. The console sends the next byte a little after the /ACK too.
		RunUntilPoll(4000);

		// The byte loaded before the transfer goes out while the console's byte comes in.
		out[i] = (m_com_mode & 1) ? m_com_tx : 0xFF;
		m_com_rx = in[i];
		m_com_stat1 |= 1;
		m_com_stat2 |= 1;
		UpdateComInterrupt();

		// A flash write takes a while before the /ACK.
		if (!RunUntilAck(200000))
			break;
		acked++;
	}

	m_selected = false;
	m_com_stat1 = (m_com_stat1 & ~1u) | 2;

	// Transfers come one after the other: let the kernel see /SEL high and go back to waiting for the next command
	// (COM_CTRL1 = 2, interrupt when /SEL goes low), else it would miss the next one.
	for (u32 total = 0; total < 20000 && !m_halted; total += 4)
	{
		if (total >= 64 && (m_com_ctrl1 & 3) == 2)
			break;
		s32 used = m_cpu.Run(4);
		if (m_cpu.IsIdle() || used <= 0)
			used = 4;
		Advance(static_cast<u32>(used));
		m_cycles_ahead += used;
	}
	return acked;
}

void Unit::GetScreen(Screen* screen) const
{
	screen->docked = m_docked;
	screen->led = (m_iop_data & 2) == 0;
	screen->on = (m_lcd_mode & 0x48) == 0x48;
	screen->rows.fill(0);
	if (!screen->on)
		return;

	// Draw mode: which rows are on.
	static constexpr u8 first_row[8] = {0, 0, 8, 16, 24, 0, 8, 16};
	static constexpr u8 num_rows[8] = {32, 8, 8, 8, 8, 16, 16, 16};
	const u32 mode = m_lcd_mode & 7;

	// The program sets bit 7 like the docking flag, the picture is upright for the player then.
	const bool turned = ((m_lcd_mode >> 7) & 1) != (m_docked ? 1u : 0u);
	for (u32 y = first_row[mode]; y < first_row[mode] + num_rows[mode]; y++)
	{
		if (turned)
			screen->rows[31 - y] = ReverseBits(m_vram[y]);
		else
			screen->rows[y] = m_vram[y];
	}
}

void Unit::DoState(Mecha::StateStream& s)
{
	s.Marker(0x50535431); // "PST1"
	m_cpu.DoState(s);
	s.DoBytes(m_ram.data(), m_ram.size());
	s.DoBytes(m_extra_flash.data(), m_extra_flash.size());
	s.Do(m_f_ctrl);
	s.Do(m_f_bank_flg);
	s.DoBytes(m_f_bank_val.data(), sizeof(m_f_bank_val));
	s.Do(m_f_wait1);
	s.Do(m_f_wait2);
	s.Do(m_flash_unlock);
	s.Do(m_flash_sector);
	s.Do(m_flash_written);
	s.DoBytes(m_flash_page.data(), m_flash_page.size());
	s.Do(m_int_latch);
	s.Do(m_int_mask);
	s.Do(m_buttons);
	s.Do(m_docked);
	s.Do(m_com_irq_level);
	s.DoBytes(m_timers.data(), sizeof(m_timers));
	s.Do(m_clk_mode);
	s.Do(m_clk_ready_delay);
	s.Do(m_halted);
	s.Do(m_rtc_mode);
	s.Do(m_rtc_adjust_writes);
	s.Do(m_rtc_sec);
	s.Do(m_rtc_min);
	s.Do(m_rtc_hour);
	s.Do(m_rtc_dow);
	s.Do(m_rtc_day);
	s.Do(m_rtc_month);
	s.Do(m_rtc_year);
	s.Do(m_rtc_sub);
	s.Do(m_rtc_frac);
	s.Do(m_com_mode);
	s.Do(m_com_ctrl1);
	s.Do(m_com_stat1);
	s.Do(m_com_stat2);
	s.Do(m_com_rx);
	s.Do(m_com_tx);
	s.Do(m_selected);
	s.Do(m_lcd_mode);
	s.Do(m_lcd_cal);
	s.DoBytes(m_vram.data(), sizeof(m_vram));
	s.Do(m_iop_ctrl);
	s.Do(m_iop_data);
	s.Do(m_dac_ctrl);
	s.Do(m_dac_data);
	s.Do(m_batt_ctrl);
	s.Do(m_irda_mode);
	s.Do(m_irda_data);
	s.Do(m_cycles_ahead);
	s.Do(m_cycle_frac);
	s.Do(m_seconds_since_power_on);
	s.Do(m_clock_set);

	if (s.IsLoading())
	{
		UpdateVirtualMap();
		UpdateInterrupts();
	}
}
