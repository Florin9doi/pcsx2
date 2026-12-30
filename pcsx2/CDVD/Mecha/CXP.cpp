// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "CDVD/Mecha/CXP.h"

#ifndef MECHA_STANDALONE
#include "common/Console.h"
#endif

#include <cstdarg>
#include <cstdio>
#include <cstring>

using namespace Mecha;

namespace
{
	// Peripheral registers (0x0100-0x02FF), as firmware 3.08J uses them.
	enum : u32
	{
		SFR_BASE = 0x100,
		SFR_PORT2 = 0x102, // bits 3/4 low: factory test entry at reset
		SFR_PORT6 = 0x106, // bit 4 low: chip select of the RTC+EEPROM chip
		SFR_PORT8 = 0x108, // bit 6: the RTC+EEPROM chip is ready
		// Serial engines, 4 registers each: first and last byte in the buffer, mode, control (bit 7 start/busy).
		SFR_SIO0 = 0x170,
		SFR_SIO1 = 0x174,
		SFR_UART_TX = 0x190,
		SFR_UART_RX = 0x191,
		SFR_UART_STAT = 0x193, // bit 1 TX ready, bits 4-6 errors, write bit 7 clears them
		SFR_TIMER_A = 0x284, // count, reload in 0x28C, control 0x28B bits 0-3, flag 0x2B2.4
		SFR_TICK = 0x286, // period of the system tick, control 0x28A bits 2-3, flag 0x2B2.2
		SFR_TIMER_B = 0x288, // period, control 0x28A bits 6-7, flag 0x2B2.3
		SFR_TCTRL = 0x28A,
		SFR_TCTRL_A = 0x28B,
		SFR_TIMER_A_RELOAD = 0x28C,
		// Interrupt flags (write 0 to clear) and their enables 4 bytes above. 0x2B0: vectors 32-39,
		// 0x2B1: 40-47, 0x2B2: 48-55, 0x2B3: 24-31 (guess).
		SFR_IFLAG = 0x2B0,
		SFR_IENABLE = 0x2B4,
	};

	// DSP registers (0x8000-0x81FF). 0x8054 + n is the IOP's CDVD register n.
	enum : u32
	{
		DSP_N_CMD = 0x8058,
		DSP_N_PARAM = 0x8059,
		DSP_N_STAT = 0x805A, // bit 7: no more parameters
		DSP_S_CMD = 0x806A,
		DSP_S_PARAM = 0x806B,
		DSP_S_CTRL = 0x806C, // bit 7 busy: set by the command, cleared by the firmware when the result is ready
		DSP_S_RESULT = 0x806D, // FIFO to the IOP
		DSP_S_STAT = 0x806F, // bit 7: no more parameters
		DSP_IRQ0 = 0x8070, // write 1 to clear
		DSP_IRQ1 = 0x8071,
		DSP_IRQ2 = 0x8072, // bit 5 S-command, bit 4 N-command
		DSP_IRQ3 = 0x8073,
		DSP_IRQ_MASK0 = 0x8074, // enables of 0x8070-0x8073 (guess, the S-command task sets 0x8076 bit 5)
		DSP_IRQ_SUMMARY = 0x8078, // bit n: 0x8070 + n has a bit set, bit 4: 0x80B0
		DSP_IRQ4 = 0x80B0,
	};

	constexpr int DSP_VECTOR = 32;
	constexpr int UART_RX_VECTOR = 43; // pending while there are bytes
	constexpr int SIO0_VECTOR = 54; // its handler raises the chip select (guess: transfer done)
	constexpr u32 SIO_BUFFER[2] = {0x300, 0x380};

	// Input pins which are high (no direction registers yet).
	u8 PortInputHigh(u32 addr)
	{
		switch (addr)
		{
			case SFR_PORT2: return 0x18; // not in factory test mode
			// Bit 6: the EEPROM is ready.
			case SFR_PORT8: return 0x40;
			default: return 0;
		}
	}

	int FlagVectorBase(int reg)
	{
		static constexpr int base[4] = {32, 40, 48, 24};
		return base[reg & 3];
	}
} // namespace

CXP::CXP()
	: m_cpu(*this)
{
}

CXP::~CXP() = default;

void CXP::Log(const char* fmt, ...)
{
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	std::vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (log_func)
		log_func(buf);
#ifndef MECHA_STANDALONE
	else
		Console.WriteLn("MechaCon: %s", buf);
#else
	else
		std::fprintf(stderr, "MechaCon: %s\n", buf);
#endif
}

void CXP::SetEEPROM(const u8* data)
{
	std::memcpy(m_chip.eeprom.data(), data, EEPROM_SIZE);
	m_chip.eeprom_dirty = false;
}

void CXP::GetEEPROM(u8* data) const
{
	std::memcpy(data, m_chip.eeprom.data(), EEPROM_SIZE);
}

bool CXP::LoadFirmware(const std::vector<u8>& data)
{
	if (data.size() != 0x30000 && data.size() != 0x40000)
		return false;
	m_rom = data;
	m_rom_base = 0x1000000 - static_cast<u32>(data.size());
	m_single_chip = data.size() == 0x30000;
	m_cpu.log_func = log_func;
	return true;
}

void CXP::Reset()
{
	m_ram.fill(0);
	m_sfr.fill(0);
	m_dsp.fill(0);
	m_logged.fill(0);
	m_sfr[SFR_PORT2 - SFR_BASE] = 0x18; // not in test mode
	m_sfr[SFR_UART_STAT - SFR_BASE] = 0x02;
	m_dsp[DSP_S_STAT - DSP_BASE] = 0x80;
	m_dsp[DSP_N_STAT - DSP_BASE] = 0x80;
	m_timer_frac = 0;
	m_tick_count = m_timer_a = m_timer_b = 0;
	m_uart_rx.clear();
	m_uart_line.clear();
	m_s_params.clear();
	m_s_result.clear();
	m_s_cmd = 0;
	m_s_busy = false;
	m_cycles = 0;
	m_sio_busy[0] = m_sio_busy[1] = 0;
	// Registers F and E of a running clock: the single chip like the Dragon's (guess), the RTC of the old boards
	// as 2.02J checks them for S 08 (FC53EA: F bits 4 and 6 clear, E == 0x30, F == 0x88).
	if (m_single_chip)
		m_chip.Reset(0x30);
	else
		m_chip.Reset(0x88, 0x30);
	m_old_write_enabled = false;
	m_chip.log_func = log_func;
	m_cpu.log_func = log_func;
	m_cpu.Reset();
}

u8 CXP::Fetch8(u32 addr)
{
	addr &= 0xFFFFFF;
	if (addr >= m_rom_base)
		return m_rom[addr - m_rom_base];
	return Read8(addr);
}

u8 CXP::Read8(u32 addr)
{
	addr &= 0xFFFFFF;
	if (addr >= m_rom_base)
		return m_rom[addr - m_rom_base];
	if (addr >= SFR_BASE && addr < SFR_BASE + 0x200)
		return SFRRead(addr);
	if (addr < RAM_SIZE)
		return m_ram[addr];
	if (addr >= DSP_BASE && addr < DSP_BASE + DSP_SIZE)
		return DSPRead(addr);
	if (log_unknown)
		Log("read of unmapped %06X at %06X", addr, m_cpu.GetPC());
	return 0xFF;
}

void CXP::Write8(u32 addr, u8 value)
{
	addr &= 0xFFFFFF;
	if (write_hook)
		write_hook(addr, value);
	if (addr >= SFR_BASE && addr < SFR_BASE + 0x200)
		return SFRWrite(addr, value);
	if (addr < RAM_SIZE)
	{
		m_ram[addr] = value;
		return;
	}
	if (addr >= DSP_BASE && addr < DSP_BASE + DSP_SIZE)
		return DSPWrite(addr, value);
	if (log_unknown)
		Log("write of unmapped %06X = %02X at %06X", addr, value, m_cpu.GetPC());
}

u8 CXP::SFRRead(u32 addr)
{
	u8& r = m_sfr[addr - SFR_BASE];
	switch (addr)
	{
		case SFR_UART_RX:
		{
			u8 v = 0;
			if (!m_uart_rx.empty())
			{
				v = m_uart_rx.front();
				m_uart_rx.pop_front();
			}
			if (m_uart_rx.empty())
				SetFlag(UART_RX_VECTOR, false);
			return v;
		}
		case SFR_TIMER_A: return static_cast<u8>(m_timer_a);
		case SFR_TIMER_A + 1: return static_cast<u8>(m_timer_a >> 8);
		case SFR_TICK: return static_cast<u8>(m_tick_count);
		case SFR_TICK + 1: return static_cast<u8>(m_tick_count >> 8);
		case SFR_PORT2:
		case SFR_PORT8:
		{
			// Direction registers 0x10 above the ports, a set bit is an output (guess from the init code).
			const u8 dir = m_sfr[addr + 0x10 - SFR_BASE];
			u8 in = PortInputHigh(addr);
			// Port 8 bit 2: strap for one chip with the RTC and the EEPROM (read by 3.06 at FD7DED, 3.08 always
			// assumes it). Else the pin is an output, the chip select of the RTC.
			if (addr == SFR_PORT8 && m_single_chip)
				in |= 0x04;
			return (r & dir) | (in & ~dir);
		}
		default: break;
	}
	if (log_unknown && m_logged[addr - SFR_BASE] < 4 && !(addr >= SFR_IFLAG && addr < SFR_IFLAG + 8))
	{
		m_logged[addr - SFR_BASE]++;
		Log("SFR read %03X = %02X at %06X", addr, r, m_cpu.GetPC());
	}
	return r;
}

void CXP::SFRWrite(u32 addr, u8 value)
{
	u8& r = m_sfr[addr - SFR_BASE];
	switch (addr)
	{
		case SFR_UART_TX:
			if (value == '\r' || value == '\n')
			{
				if (!m_uart_line.empty())
					Log("UART: %s", m_uart_line.c_str());
				m_uart_line.clear();
			}
			else
			{
				m_uart_line += static_cast<char>(value);
			}
			return;
		case SFR_UART_STAT:
			r = (r & ~0x70) | 0x02;
			return;
		case SFR_SIO0 + 3:
		case SFR_SIO1 + 3:
		{
			const int ch = addr == SFR_SIO0 + 3 ? 0 : 1;
			const bool start = (value & 0x80) && !(r & 0x80);
			r = value;
			if (start)
				SerialStart(ch);
			return;
		}
		case SFR_TIMER_A:
		case SFR_TIMER_A + 1:
			r = value;
			m_timer_a = m_sfr[SFR_TIMER_A - SFR_BASE] | (m_sfr[SFR_TIMER_A + 1 - SFR_BASE] << 8);
			return;
		default: break;
	}
	r = value;
	if (addr >= SFR_IFLAG && addr < SFR_IFLAG + 8)
	{
		UpdateInterrupts();
		return;
	}
	if (log_unknown && m_logged[addr - SFR_BASE] < 4 && addr != SFR_TCTRL && addr != SFR_TCTRL_A)
	{
		m_logged[addr - SFR_BASE]++;
		Log("SFR write %03X = %02X at %06X", addr, value, m_cpu.GetPC());
	}
}

u8 CXP::DSPRead(u32 addr)
{
	u8& r = m_dsp[addr - DSP_BASE];
	switch (addr)
	{
		case DSP_S_CMD: return m_s_cmd;
		case DSP_S_PARAM:
		{
			u8 v = 0;
			if (!m_s_params.empty())
			{
				v = m_s_params.front();
				m_s_params.pop_front();
			}
			return v;
		}
		case DSP_S_STAT: return (r & 0x7F) | (m_s_params.empty() ? 0x80 : 0);
		case DSP_S_CTRL: return (r & 0x7F) | (m_s_busy ? 0x80 : 0);
		case DSP_IRQ_SUMMARY:
		{
			u8 v = 0;
			for (int i = 0; i < 4; i++)
				if (m_dsp[DSP_IRQ0 - DSP_BASE + i] & m_dsp[DSP_IRQ_MASK0 - DSP_BASE + i])
					v |= 1 << i;
			if (m_dsp[DSP_IRQ4 - DSP_BASE])
				v |= 0x10;
			return v;
		}
		default: break;
	}
	if (log_dsp || (log_unknown && m_logged[0x100 + ((addr - DSP_BASE) & 0xFF)] < 2))
	{
		m_logged[0x100 + ((addr - DSP_BASE) & 0xFF)]++;
		Log("DSP read %04X = %02X at %06X", addr, r, m_cpu.GetPC());
	}
	return r;
}

void CXP::DSPWrite(u32 addr, u8 value)
{
	u8& r = m_dsp[addr - DSP_BASE];
	if ((addr >= DSP_IRQ0 && addr <= DSP_IRQ3) || addr == DSP_IRQ4)
	{
		r &= ~value;
		UpdateInterrupts();
		return;
	}
	if (addr == DSP_S_CTRL)
	{
		r = value;
		m_s_busy = (value & 0x80) != 0;
		return;
	}
	if (addr == DSP_S_RESULT)
	{
		m_s_result.push_back(value);
		if (log_dsp)
			Log("DSP: S result %02X", value);
		return;
	}
	if (log_dsp || (log_unknown && m_logged[0x100 + ((addr - DSP_BASE) & 0xFF)] < 2))
	{
		m_logged[0x100 + ((addr - DSP_BASE) & 0xFF)]++;
		Log("DSP write %04X = %02X at %06X", addr, value, m_cpu.GetPC());
	}
	r = value;
}

void CXP::SetFlag(int vector, bool on)
{
	for (int reg = 0; reg < 4; reg++)
	{
		const int base = FlagVectorBase(reg);
		if (vector >= base && vector < base + 8)
		{
			u8& f = m_sfr[SFR_IFLAG - SFR_BASE + reg];
			const u8 bit = 1 << (vector - base);
			f = on ? (f | bit) : (f & ~bit);
		}
	}
	UpdateInterrupts();
}

void CXP::UpdateInterrupts()
{
	// Priorities are unknown: the DSP first, then the lowest vector (guess). All at level 7.
	bool dsp = false;
	for (int i = 0; i < 4; i++)
		dsp |= (m_dsp[DSP_IRQ0 - DSP_BASE + i] & m_dsp[DSP_IRQ_MASK0 - DSP_BASE + i]) != 0;
	dsp |= m_dsp[DSP_IRQ4 - DSP_BASE] != 0;
	if (dsp)
	{
		m_cpu.SetInterruptRequest(SPC970::VectorAddress(DSP_VECTOR), 7);
		return;
	}
	int best = -1;
	for (int reg = 0; reg < 4; reg++)
	{
		const u8 pending = m_sfr[SFR_IFLAG - SFR_BASE + reg] & m_sfr[SFR_IENABLE - SFR_BASE + reg];
		if (!pending)
			continue;
		for (int b = 0; b < 8; b++)
		{
			if (pending & (1 << b))
			{
				const int v = FlagVectorBase(reg) + b;
				if (best < 0 || v < best)
					best = v;
				break;
			}
		}
	}
	m_cpu.SetInterruptRequest(best < 0 ? 0 : SPC970::VectorAddress(best), best < 0 ? 0 : 7);
}

void CXP::InterruptTaken(u32 vector)
{
	// The handlers of the system tick (50) and of serial engine 0 (54) don't clear their flags, so the hardware does
	// when it takes the interrupt (guess: all of them, the other handlers clear theirs again).
	for (int reg = 0; reg < 4; reg++)
	{
		const int base = FlagVectorBase(reg);
		for (int b = 0; b < 8; b++)
			if (vector == SPC970::VectorAddress(base + b) && base + b != UART_RX_VECTOR)
				m_sfr[SFR_IFLAG + reg - SFR_BASE] &= ~(1 << b);
	}
	UpdateInterrupts();
}

void CXP::AdvanceTimers(u32 cycles)
{
	for (int ch = 0; ch < 2; ch++)
	{
		if (m_sio_busy[ch] > 0 && (m_sio_busy[ch] -= static_cast<s32>(cycles)) <= 0)
		{
			m_sio_busy[ch] = 0;
			m_sfr[(ch ? SFR_SIO1 : SFR_SIO0) + 3 - SFR_BASE] &= ~0x80;
			if (ch == 0)
				SetFlag(SIO0_VECTOR, true);
		}
	}

	m_timer_frac += cycles;
	const u32 ticks = m_timer_frac / TIMER_DIV;
	m_timer_frac %= TIMER_DIV;
	if (!ticks)
		return;
	const u8 ctrl = m_sfr[SFR_TCTRL - SFR_BASE];
	if ((ctrl & 0x0C) == 0x0C)
	{
		const u16 period = m_sfr[SFR_TICK - SFR_BASE] | (m_sfr[SFR_TICK + 1 - SFR_BASE] << 8);
		for (u32 i = 0; i < ticks; i++)
		{
			if (++m_tick_count >= period)
			{
				m_tick_count = 0;
				SetFlag(50, true);
			}
		}
	}
	if ((ctrl & 0xC0) == 0xC0)
	{
		const u16 period = m_sfr[SFR_TIMER_B - SFR_BASE] | (m_sfr[SFR_TIMER_B + 1 - SFR_BASE] << 8);
		m_timer_b += ticks;
		if (m_timer_b >= period)
		{
			m_timer_b = 0;
			SetFlag(51, true);
		}
	}
	else
	{
		m_timer_b = 0;
	}
	const u8 ctrl_a = m_sfr[SFR_TCTRL_A - SFR_BASE];
	if ((ctrl_a & 0x03) == 0x03)
	{
		// Counts down, at 0 sets its flag and reloads (guess).
		for (u32 i = 0; i < ticks; i++)
		{
			if (m_timer_a == 0)
			{
				m_timer_a = m_sfr[SFR_TIMER_A_RELOAD - SFR_BASE] | (m_sfr[SFR_TIMER_A_RELOAD + 1 - SFR_BASE] << 8);
				SetFlag(52, true);
			}
			else
			{
				m_timer_a--;
			}
		}
	}
}

void CXP::SerialStart(int ch)
{
	const u32 base = (ch ? SFR_SIO1 : SFR_SIO0) - SFR_BASE;
	const u32 first = m_sfr[base], last = m_sfr[base + 1];
	std::vector<u8> data;
	for (u32 i = first; i <= last && i < 0x80; i++)
		data.push_back(m_ram[SIO_BUFFER[ch] + i]);
	auto dump = [&](const char* what) {
		std::string line;
		for (u8 b : data)
		{
			char hex[4];
			std::snprintf(hex, sizeof(hex), " %02X", b);
			line += hex;
		}
		Log("serial %d %s%s", ch, what, line.c_str());
	};
	if (log_serial)
		dump("out");
	// Channel 0: the EEPROM (or the single chip) is selected with port 6 bit 4 low, the RTC of the old boards with
	// port 8 bit 2 high. Nothing else is known to be connected, the bytes come back unchanged.
	if (ch == 0 && !(m_sfr[SFR_PORT6 - SFR_BASE] & 0x10))
	{
		if (m_single_chip)
			m_chip.Transfer(data);
		else
			OldEEPROMTransfer(data);
	}
	else if (ch == 0 && !m_single_chip && (m_sfr[SFR_PORT8 - SFR_BASE] & 0x04))
	{
		m_chip.Transfer(data); // only RTC commands
	}
	if (log_serial)
		dump("in ");
	for (u32 i = 0; i < data.size(); i++)
		m_ram[SIO_BUFFER[ch] + first + i] = data[i];
	// About 1 MHz serial clock (guess).
	m_sio_busy[ch] = static_cast<s32>(data.size() * 8 * (CLOCK / 1000000));
}

// EEPROM of the old boards. Byte 0: bit 7 is bit 0 of the word address, bits 0-6 the command: 0x15 read words,
// 0x25 write one word, 0x45 enable and 0x05 disable writes. Byte 1: bits 1-8 of the word address. (From the
// firmwares, the chip is unknown.)
void CXP::OldEEPROMTransfer(std::vector<u8>& data)
{
	if (data.size() < 2)
		return;
	const u32 addr = ((data[0] >> 7) | (data[1] << 1)) & 0x1FF;
	switch (data[0] & 0x7F)
	{
		case 0x15:
			for (size_t i = 2; i < data.size(); i++)
				data[i] = m_chip.eeprom[(addr * 2 + (i - 2)) & (EEPROM_SIZE - 1)];
			break;
		case 0x25:
			if (m_old_write_enabled && data.size() >= 4)
			{
				m_chip.eeprom[addr * 2] = data[2];
				m_chip.eeprom[addr * 2 + 1] = data[3];
				m_chip.eeprom_dirty = true;
			}
			break;
		case 0x45: m_old_write_enabled = true; break;
		case 0x05: m_old_write_enabled = false; break;
		default: Log("unknown EEPROM command %02X", data[0]); break;
	}
}

void CXP::Run(u32 cycles)
{
	const u64 end = m_cycles + cycles;
	while (m_cycles < end)
	{
		if (debug_hook)
			debug_hook(*this);
		u32 c;
		if (m_cpu.IsSleeping() || m_cpu.IsIdle())
		{
			// Skip to the next timer tick.
			c = TIMER_DIV - m_timer_frac;
			m_cpu.Step(); // takes a pending interrupt
		}
		else
		{
			c = m_cpu.Step();
		}
		m_cycles += c;
		AdvanceTimers(c);
		if (m_cpu.HasCrashed())
			break;
	}
}

void CXP::HostWriteSCommand(u8 cmd)
{
	m_s_cmd = cmd;
	m_s_busy = true;
	m_dsp[DSP_S_CTRL - DSP_BASE] |= 0x80;
	m_dsp[DSP_IRQ2 - DSP_BASE] |= 0x20;
	UpdateInterrupts();
}

void CXP::HostWriteSParam(u8 value)
{
	if (m_s_params.size() < 16)
		m_s_params.push_back(value);
}

u8 CXP::HostReadSResult()
{
	if (m_s_result.empty())
		return 0;
	const u8 v = m_s_result.front();
	m_s_result.pop_front();
	return v;
}

u8 CXP::HostReadSStatus() const
{
	return (m_s_result.empty() ? 0x80 : 0) | (m_s_busy ? 0x40 : 0) | (m_s_params.empty() ? 0x08 : 0);
}

void CXP::HostResetSResult()
{
	m_s_result.clear();
	m_s_params.clear();
}

bool CXP::RunUntilSCommandDone(u32 max_cycles)
{
	const u64 end = m_cycles + max_cycles;
	while (m_cycles < end)
	{
		Run(1000);
		if (m_cpu.HasCrashed())
			return false;
		if (!m_s_busy)
			return true;
	}
	return false;
}

void CXP::UARTReceive(const u8* data, size_t size)
{
	m_uart_rx.insert(m_uart_rx.end(), data, data + size);
	if (!m_uart_rx.empty())
		SetFlag(UART_RX_VECTOR, true);
}

void CXP::DoState(StateStream& s)
{
	s.Marker(0x43585030); // "CXP0"
	m_cpu.DoState(s);
	s.Do(m_ram);
	s.Do(m_sfr);
	s.Do(m_dsp);
	s.Do(m_timer_frac);
	s.Do(m_tick_count);
	s.Do(m_timer_a);
	s.Do(m_timer_b);
	m_chip.DoState(s);
	s.Do(m_sio_busy);
	s.Do(m_old_write_enabled);
	s.Do(m_uart_rx);
	s.Do(m_uart_line);
	s.Do(m_s_params);
	s.Do(m_s_result);
	s.Do(m_s_cmd);
	s.Do(m_s_busy);
	s.Do(m_cycles);
	s.Marker(0x43454E44); // "CEND"
}
