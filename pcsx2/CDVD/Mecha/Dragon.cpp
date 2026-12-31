// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "Dragon.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

#include "des.h"

#ifndef MECHA_STANDALONE
#include "common/Console.h"
#endif

using namespace Mecha;

namespace
{
	constexpr u32 INTC_BASE = 0x03808000;
	constexpr u32 TIMER_BASE = 0x03005400;
	constexpr u32 HOSTIF_BASE = 0x03600000;
	constexpr u32 PATCH_BASE = 0x03880000;
	constexpr u32 GPIO_BASE = 0x03101000;
	constexpr u32 SIO_BASE = 0x03003000;
	constexpr u32 ADC_BASE = 0x03002000;
	constexpr u32 DES_BASE = 0x03004100;
	constexpr u32 KEYSTORE_BASE = 0x03004F00;
	constexpr u32 UART_BASE = 0x03003800;

	// Interrupt sources (bit numbers in the controller).
	constexpr int SRC_DSP = 0; // host interface and drive events of the DSP
	constexpr int SRC_TICK = 18; // 1 ms tick of the OS
	constexpr int SRC_ADC = 9; // A/D conversion done
	constexpr int SRC_UART_RX = 11;
	constexpr int SRC_UART_TX = 12;
	constexpr int SRC_SIO = 22; // serial engine to the RTC+EEPROM chip: transfer done

	// Host interface registers, offsets from 0x03600000.
	constexpr u32 HIF_SCMD = 0xD4; // S-command (IOP register 0x16)
	constexpr u32 HIF_SPARAM = 0xD5; // S-command parameter FIFO (IOP register 0x17 when written)
	constexpr u32 HIF_SCTRL = 0xD8; // bit 7: busy, cleared by the firmware when the command is done
	constexpr u32 HIF_SRESULT = 0xD9; // S-command result FIFO (IOP register 0x18)
	constexpr u32 HIF_SSTAT = 0xDD; // bit 7: parameter FIFO empty
	constexpr u32 HIF_IRQ_E4 = 0xE4; // host interrupt causes, write 1 to clear; bit 5: S-command
	constexpr u32 HIF_IRQ_SUMMARY = 0xF0; // which cause registers have bits set (bit 2: 0xE4)

	constexpr u8 E4_SCOMMAND = 0x20;
} // namespace

Dragon::Dragon()
	: m_cpu(*this)
{
	m_rom.assign(ROM_SIZE, 0xFF);
	m_chip.eeprom.fill(0xFF);
	m_cpu.callback_ctx = this;
	m_cpu.on_undefined = [](void* ctx, u32 pc, u32 op, bool thumb) {
		static_cast<Dragon*>(ctx)->Log("MechaCon: undefined instruction %0*X at %08X", thumb ? 4 : 8, op, pc);
	};
}

Dragon::~Dragon() = default;

void Dragon::Log(const char* fmt, ...)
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
		DevCon.WriteLn("%s", buf);
#else
	else
		std::printf("%s\n", buf);
#endif
}

bool Dragon::LoadFirmware(const std::vector<u8>& data)
{
	if (data.size() < 0x1000 || data.size() > ROM_SIZE)
		return false;
	// A Dragon firmware starts with the ARM exception vectors (ldr pc, [pc, #0x18]).
	if (data[0] != 0x18 || data[1] != 0xF0 || data[2] != 0x9F || data[3] != 0xE5)
		return false;
	m_rom.assign(ROM_SIZE, 0xFF);
	std::memcpy(m_rom.data(), data.data(), data.size());
	return true;
}

void Dragon::SetEEPROM(const u8* data)
{
	std::memcpy(m_chip.eeprom.data(), data, EEPROM_SIZE);
	m_chip.eeprom_dirty = false;
}

void Dragon::GetEEPROM(u8* data) const
{
	std::memcpy(data, m_chip.eeprom.data(), EEPROM_SIZE);
}

void Dragon::Reset()
{
	m_ram.fill(0);
	m_io.clear();
	m_patch = {};
	m_patch_unlocked = false;
	m_patch_key_low = 0;
	m_intc_pending = 0;
	m_intc_enable = 0;
	m_intc_priority.fill(0);
	m_intc_threshold = 0;
	m_intc_in_service.clear();
	m_intc_level = 0;
	m_irq_status = 0;
	m_timer = {};
	m_scmd = 0;
	m_scmd_busy = false;
	m_sparam.clear();
	m_sresult.clear();
	m_host_irq_e4 = 0;
	m_host_irq_mask_e4 = 0;
	// Inputs idle high: buttons released (port 4 bit 1 power, bit 6 reset), EEPROM ready (port 8 bit 6).
	m_gpio_in.fill(0xFF);
	if (m_test_mode)
		m_gpio_in[10] &= ~0x80;
	m_sio_buf.fill(0);
	m_sio_count = 0;
	m_sio_control = 0;
	m_sio_busy = 0;
	// Register F of a clock which runs: the PS2 firmwares write 0x38 and check (F & 0xF4) == 0x30, the PSX (DESR)
	// firmwares write 0x20 and expect 0x20, so the DESR has a different chip.
	m_chip.Reset(m_psx ? 0x20 : 0x30);
	m_chip.log_func = log_func;
	std::memset(m_adc_regs, 0, sizeof(m_adc_regs));
	std::memset(m_des_regs, 0, sizeof(m_des_regs));
	m_uart_rx.clear();
	m_uart_line.clear();
	m_cycles = 0;
	m_crashed = false;
	m_cpu.Reset();
	m_cpu.SetIRQ(false);
	m_cpu.SetFIQ(false);
}

void Dragon::PowerOn()
{
	// Port 4: bit 1 power button, bit 6 reset button, both active low.
	constexpr u32 MS = CLOCK / 1000;
	// After a reset the firmware reads the EEPROM and settles in standby, a press before that is lost (300 ms
	// was too short for 6.12).
	Run(1500 * MS);
	SetGPIOInput(4, GetGPIOInput(4) & ~2);
	Run(300 * MS);
	SetGPIOInput(4, GetGPIOInput(4) | 2);
	// The power-on sequence (table at 0xbacc in 5.14) takes about a second.
	Run(2000 * MS);
}

void Dragon::Run(u32 cycles)
{
	s64 left = cycles;
	while (left > 0)
	{
		// Run in slices so that the timers stay reasonably accurate.
		const s32 slice = static_cast<s32>(std::min<s64>(left, 256));
		s32 used = 0;
		if (debug_hook)
		{
			// One instruction at a time, for the dev tools.
			while (used < slice)
			{
				debug_hook(*this);
				m_cpu.Step();
				used++;
				if (m_cpu.IsIdle())
					break;
			}
		}
		else
			used = m_cpu.Run(slice);
		const u32 pc = m_cpu.GetPC();
		if (pc >= ROM_SIZE && !(pc >= RAM_BASE && pc < RAM_BASE + RAM_SIZE))
		{
			if (!m_crashed)
			{
				m_crashed = true;
				u32 hist[ARM7::HISTORY];
				m_cpu.GetHistory(hist);
				Log("MechaCon: the CPU left the ROM, PC %08X. Last PCs:", pc);
				for (u32 i = 0; i < ARM7::HISTORY; i += 8)
					Log("  %08X %08X %08X %08X %08X %08X %08X %08X", hist[i], hist[i + 1], hist[i + 2], hist[i + 3],
						hist[i + 4], hist[i + 5], hist[i + 6], hist[i + 7]);
			}
			return;
		}
		if (m_cpu.IsIdle())
			used = slice; // waiting for an interrupt: time passes anyway
		AdvanceTimers(static_cast<u32>(used));
		m_cycles += static_cast<u32>(used);
		left -= used;
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Memory
// ---------------------------------------------------------------------------------------------------------------------

template <typename T>
T Dragon::ReadMem(u32 addr)
{
	if (addr < ROM_SIZE)
	{
		T value;
		std::memcpy(&value, &m_rom[addr], sizeof(T));
		// The patch unit replaces whole words of the ROM.
		for (const PatchChannel& ch : m_patch)
		{
			if (ch.enabled && (ch.addr & ~3u) == (addr & ~3u))
			{
				const u32 shift = (addr & 3) * 8;
				const u64 mask = (sizeof(T) == 4) ? 0xFFFFFFFFull : ((1ull << (sizeof(T) * 8)) - 1);
				value = static_cast<T>((ch.value >> shift) & mask);
			}
		}
		return value;
	}
	if (addr >= RAM_BASE && addr < RAM_BASE + RAM_SIZE * 4)
	{
		T value;
		std::memcpy(&value, &m_ram[(addr - RAM_BASE) & (RAM_SIZE - 1)], sizeof(T));
		return value;
	}
	return static_cast<T>(IORead(addr, sizeof(T)));
}

template <typename T>
void Dragon::WriteMem(u32 addr, T value)
{
	if (addr >= RAM_BASE && addr < RAM_BASE + RAM_SIZE * 4)
	{
		std::memcpy(&m_ram[(addr - RAM_BASE) & (RAM_SIZE - 1)], &value, sizeof(T));
		return;
	}
	if (addr < ROM_SIZE)
	{
		Log("MechaCon: write to ROM %08X = %X (pc %08X)", addr, static_cast<u32>(value), m_cpu.GetPC());
		return;
	}
	IOWrite(addr, value, sizeof(T));
}

u8 Dragon::Read8(u32 addr) { return ReadMem<u8>(addr); }
u16 Dragon::Read16(u32 addr) { return ReadMem<u16>(addr); }
u32 Dragon::Read32(u32 addr) { return ReadMem<u32>(addr); }
void Dragon::Write8(u32 addr, u8 value) { WriteMem(addr, value); }
void Dragon::Write16(u32 addr, u16 value) { WriteMem(addr, value); }
void Dragon::Write32(u32 addr, u32 value) { WriteMem(addr, value); }

u8 Dragon::GetGPIOOutput(int port) const
{
	auto it = m_io.find(GPIO_BASE + (port & 15) * 0x10);
	return (it != m_io.end()) ? static_cast<u8>(it->second) : 0;
}

u32 Dragon::IORead(u32 addr, int size)
{
	if (addr >= INTC_BASE && addr < INTC_BASE + 0x100)
	{
		const u32 word = IntcRead((addr - INTC_BASE) & ~3u);
		return word >> ((addr & 3) * 8);
	}
	if (addr >= HOSTIF_BASE && addr < HOSTIF_BASE + 0x200)
		return HostIfRead(addr - HOSTIF_BASE, size);
	if (addr >= TIMER_BASE && addr < TIMER_BASE + 0x30)
	{
		const int n = (addr - TIMER_BASE) >> 4;
		switch ((addr - TIMER_BASE) & 0xF)
		{
			case 0x0: return m_timer[n].control;
			case 0x4: return m_timer[n].reload;
			case 0x8: return m_timer[n].counter;
			default: break;
		}
	}
	if (addr == UART_BASE + 0x1C)
		return 0x20 | (m_io[addr] & ~0x24Cu); // TX empty, no receive errors
	if (addr == UART_BASE + 0x20)
	{
		if (m_uart_rx.empty())
			return 0;
		const u8 v = m_uart_rx.front();
		m_uart_rx.pop_front();
		if (!m_uart_rx.empty())
			RaiseSource(SRC_UART_RX);
		return v;
	}
	if (addr == UART_BASE + 0x28)
		return static_cast<u32>(std::min<size_t>(m_uart_rx.size(), 31));
	if (addr == KEYSTORE_BASE + 8)
		return m_keystore[m_keystore_index++ & 0x1FF];
	if (addr == KEYSTORE_BASE)
		return m_keystore_index;
	if (addr >= DES_BASE && addr < DES_BASE + 0x30)
		return m_des_regs[(addr - DES_BASE) >> 2] >> ((addr & 3) * 8);
	if (addr >= ADC_BASE && addr < ADC_BASE + 0x10)
		return m_adc_regs[(addr - ADC_BASE) >> 2] >> ((addr & 3) * 8);
	if (addr >= SIO_BASE && addr < SIO_BASE + 0x500)
	{
		const u32 off = addr - SIO_BASE;
		if (off >= 0x100)
		{
			u32 v = 0;
			for (int i = 0; i < size; i++)
				v |= m_sio_buf[(off - 0x100 + i) & 0x3FF] << (i * 8);
			return v;
		}
		switch (off & ~3u)
		{
			case 0x08: return m_sio_count;
			case 0x10: return (m_sio_control >> ((off & 3) * 8)) & 0xFF;
			default: break;
		}
	}
	if (addr >= PATCH_BASE && addr < PATCH_BASE + 0x60)
	{
		const u32 off = addr - PATCH_BASE;
		if (off < 0x40)
		{
			const PatchChannel& ch = m_patch[off >> 4];
			switch (off & 0xC)
			{
				case 0x0: return ch.enabled;
				case 0x4: return ch.addr;
				case 0x8: return ch.value;
				default: return 0;
			}
		}
		return 0;
	}

	u32 value = 0;
	auto it = m_io.find(addr & ~3u);
	if (it != m_io.end())
		value = it->second >> ((addr & 3) * 8);
	// GPIO data registers: pins configured as inputs (direction register at +0x100, 1 = output) read the input level.
	if (addr >= GPIO_BASE && addr < GPIO_BASE + 0x100 && (addr & 0xF) == 0)
	{
		const int port = (addr - GPIO_BASE) >> 4;
		auto dir_it = m_io.find(GPIO_BASE + 0x100 + port * 0x10);
		const u8 dir = (dir_it != m_io.end()) ? static_cast<u8>(dir_it->second) : 0;
		value = (value & dir) | (m_gpio_in[port] & ~dir);
		return value;
	}
	if (log_unknown)
	{
		u8& n = m_io_logged[(addr << 1) | 0];
		if (n < 4)
		{
			n++;
			Log("MechaCon: read%d  %08X -> %X (pc %08X)", size * 8, addr, value, m_cpu.GetPC());
		}
	}
	return value;
}

void Dragon::IOWrite(u32 addr, u32 value, int size)
{
	if (addr >= INTC_BASE && addr < INTC_BASE + 0x100)
	{
		IntcWrite(addr - INTC_BASE, value, size);
		return;
	}
	if (addr >= HOSTIF_BASE && addr < HOSTIF_BASE + 0x200)
	{
		HostIfWrite(addr - HOSTIF_BASE, value, size);
		return;
	}
	if (addr >= TIMER_BASE && addr < TIMER_BASE + 0x30)
	{
		Timer& t = m_timer[(addr - TIMER_BASE) >> 4];
		switch ((addr - TIMER_BASE) & 0xF)
		{
			case 0x0: t.control = static_cast<u8>(value); break;
			case 0x4: t.reload = static_cast<u16>(value); break;
			case 0x8: t.counter = static_cast<u16>(value); break;
			default: break;
		}
		return;
	}
	if (addr == UART_BASE + 0x14)
	{
		const char c = static_cast<char>(value);
		if (c == '\n' || c == '\r')
		{
			if (!m_uart_line.empty())
				Log("MechaCon UART: %s", m_uart_line.c_str());
			m_uart_line.clear();
		}
		else if (m_uart_line.size() < 256)
		{
			m_uart_line += (c >= 0x20 && c < 0x7F) ? c : '.';
		}
		RaiseSource(SRC_UART_TX); // sent at once
		return;
	}
	if (addr == KEYSTORE_BASE)
	{
		m_keystore_index = value & 0x1FF;
		return;
	}
	if (addr >= DES_BASE && addr < DES_BASE + 0x30)
	{
		const u32 n = (addr - DES_BASE) >> 2;
		const u32 shift = (addr & 3) * 8;
		const u32 mask = (size == 4 ? 0xFFFFFFFFu : ((1u << (size * 8)) - 1)) << shift;
		m_des_regs[n] = (m_des_regs[n] & ~mask) | ((value << shift) & mask);
		if (n == 0 && shift == 0)
			DesStart(value & 1);
		return;
	}
	if (addr >= ADC_BASE && addr < ADC_BASE + 0x10)
	{
		const u32 n = (addr - ADC_BASE) >> 2;
		const u32 shift = (addr & 3) * 8;
		const u32 mask = (size == 4 ? 0xFFFFFFFFu : ((1u << (size * 8)) - 1)) << shift;
		m_adc_regs[n] = (m_adc_regs[n] & ~mask) | ((value << shift) & mask);
		if (n == 1 && (m_adc_regs[1] & 4))
		{
			// Conversion done at once, the firmware polls the raw pending bit.
			m_adc_regs[1] &= ~4u;
			m_adc_regs[3] = m_adc_input[m_adc_regs[0] & 7];
			RaiseSource(SRC_ADC);
		}
		return;
	}
	if (addr >= SIO_BASE && addr < SIO_BASE + 0x500)
	{
		const u32 off = addr - SIO_BASE;
		if (off >= 0x100)
		{
			for (int i = 0; i < size; i++)
				m_sio_buf[(off - 0x100 + i) & 0x3FF] = static_cast<u8>(value >> (i * 8));
			return;
		}
		if ((off & ~3u) == 0x08)
		{
			m_sio_count = value & 0xFF;
			return;
		}
		if ((off & ~3u) == 0x10)
		{
			const u32 shift = (off & 3) * 8;
			const u32 mask = (size == 4 ? 0xFFFFFFFFu : ((1u << (size * 8)) - 1)) << shift;
			const u32 old = m_sio_control;
			m_sio_control = (m_sio_control & ~mask) | ((value << shift) & mask);
			if ((m_sio_control & 0x80) && !(old & 0x80))
				SerialStart();
			return;
		}
		// +0x00 and +0x0C (mode) have no effect here.
	}
	if (addr >= PATCH_BASE && addr < PATCH_BASE + 0x60)
	{
		const u32 off = addr - PATCH_BASE;
		if (off == 0x50 || off == 0x52)
		{
			// Key register: 0xCF7EE669 unlocks, 0xF6D778C7 locks (written as two halfwords, low first).
			if (size == 4)
			{
				m_patch_unlocked = (value == 0xCF7EE669u) ? true : (value == 0xF6D778C7u ? false : m_patch_unlocked);
			}
			else if (off == 0x50)
			{
				m_patch_key_low = static_cast<u16>(value);
			}
			else
			{
				const u32 key = (value << 16) | m_patch_key_low;
				if (key == 0xCF7EE669u)
					m_patch_unlocked = true;
				else if (key == 0xF6D778C7u)
					m_patch_unlocked = false;
			}
			return;
		}
		if (off < 0x40 && m_patch_unlocked)
		{
			PatchChannel& ch = m_patch[off >> 4];
			switch (off & 0xC)
			{
				case 0x0: ch.enabled = static_cast<u8>(value & 1); break;
				case 0x4: ch.addr = value; break;
				case 0x8: ch.value = value; break;
				default: break;
			}
			Log("MechaCon: ROM patch %u: %s %08X = %08X", off >> 4, ch.enabled ? "on" : "off", ch.addr, ch.value);
		}
		return;
	}

	u32& word = m_io[addr & ~3u];
	const u32 shift = (addr & 3) * 8;
	const u32 mask = (size == 4 ? 0xFFFFFFFFu : ((1u << (size * 8)) - 1)) << shift;
	word = (word & ~mask) | ((value << shift) & mask);
	if (log_unknown)
	{
		u8& n = m_io_logged[(addr << 1) | 1];
		if (n < 4)
		{
			n++;
			Log("MechaCon: write%d %08X <- %X (pc %08X)", size * 8, addr, value, m_cpu.GetPC());
		}
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Interrupt controller
// ---------------------------------------------------------------------------------------------------------------------
// Vectored, one priority byte per source at +0x30..+0x4F, the vector number at +0x74 and end of interrupt at +0x78.
// It drives the IRQ line. +0x80/+0x84 are a second, simple status for the FIQ line (unused here).

void Dragon::RaiseSource(int source)
{
	m_intc_pending |= 1u << source;
	UpdateInterrupts();
}

void Dragon::UpdateInterrupts()
{
	const u32 active = (m_intc_pending | m_intc_level) & m_intc_enable;
	const int current = m_intc_in_service.empty() ? -1 : m_intc_priority[m_intc_in_service.back()];
	bool irq = false;
	for (int i = 0; i < 32; i++)
	{
		if ((active & (1u << i)) && static_cast<int>(m_intc_priority[i]) > current && m_intc_priority[i] > m_intc_threshold)
		{
			irq = true;
			break;
		}
	}
	m_cpu.SetIRQ(irq);
	m_cpu.SetFIQ(m_irq_status != 0);
}

u32 Dragon::IntcRead(u32 offset)
{
	if (offset >= 0x30 && offset < 0x50)
	{
		const u32 i = offset - 0x30;
		return m_intc_priority[i] | (m_intc_priority[i + 1] << 8) | (m_intc_priority[i + 2] << 16) |
			   (m_intc_priority[i + 3] << 24);
	}
	switch (offset)
	{
		case 0x00: return m_intc_pending | m_intc_level;
		case 0x10: return m_intc_enable;
		case 0x70: return m_intc_threshold;
		case 0x74:
		{
			// Highest priority pending source: it becomes the one in service.
			const u32 active = (m_intc_pending | m_intc_level) & m_intc_enable;
			int best = -1;
			for (int i = 0; i < 32; i++)
			{
				if ((active & (1u << i)) && (best < 0 || m_intc_priority[i] > m_intc_priority[best]))
					best = i;
			}
			if (best < 0)
				return 0;
			m_intc_in_service.push_back(best);
			UpdateInterrupts();
			return static_cast<u32>(best);
		}
		case 0x80: return m_irq_status;
		default:
		{
			auto it = m_io.find(INTC_BASE + offset);
			return (it != m_io.end()) ? it->second : 0;
		}
	}
}

void Dragon::IntcWrite(u32 offset, u32 value, int size)
{
	if (offset >= 0x30 && offset < 0x50)
	{
		for (int i = 0; i < size; i++)
			m_intc_priority[offset - 0x30 + i] = static_cast<u8>(value >> (i * 8));
		UpdateInterrupts();
		return;
	}
	switch (offset & ~3u)
	{
		case 0x04: m_intc_pending &= ~value; break;
		case 0x10: m_intc_enable = value; break;
		case 0x14: m_intc_enable &= ~value; break;
		case 0x70: m_intc_threshold = static_cast<u8>(value); break;
		case 0x78:
			if (!m_intc_in_service.empty())
				m_intc_in_service.pop_back();
			break;
		case 0x84: m_irq_status &= ~value; break;
		default:
			m_io[INTC_BASE + (offset & ~3u)] = value;
			break;
	}
	UpdateInterrupts();
}

// ---------------------------------------------------------------------------------------------------------------------
// Timers
// ---------------------------------------------------------------------------------------------------------------------
// Timer 0 is the 1 ms tick of the OS: control 0x1C, reload 0x422 = 33.8688 MHz / 32 / 1000.

void Dragon::AdvanceTimers(u32 cycles)
{
	if (m_sio_busy > 0)
	{
		m_sio_busy -= static_cast<s32>(cycles);
		if (m_sio_busy <= 0)
		{
			m_sio_busy = 0;
			m_sio_control &= ~0x80u;
			RaiseSource(SRC_SIO);
		}
	}

	Timer& t = m_timer[0];
	if (t.reload == 0 || !(t.control & 0x10))
		return;
	t.prescale_acc += cycles;
	while (t.prescale_acc >= 32)
	{
		t.prescale_acc -= 32;
		if (t.counter == 0)
		{
			t.counter = t.reload;
			RaiseSource(SRC_TICK);
		}
		else
		{
			t.counter--;
		}
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// DSP host interface
// ---------------------------------------------------------------------------------------------------------------------

void Dragon::UpdateHostInterrupt()
{
	if (m_host_irq_e4 & ~m_host_irq_mask_e4)
		m_intc_level |= 1u << SRC_DSP;
	else
		m_intc_level &= ~(1u << SRC_DSP);
	UpdateInterrupts();
}

u32 Dragon::HostIfRead(u32 offset, int size)
{
	u32 value;
	switch (offset)
	{
		case HIF_SCMD:
			value = m_scmd;
			break;
		case HIF_SPARAM:
			if (!m_sparam.empty())
			{
				value = m_sparam.front();
				m_sparam.pop_front();
			}
			else
			{
				value = 0;
			}
			break;
		case HIF_SCTRL:
			value = m_scmd_busy ? 0x80 : 0x00;
			break;
		case HIF_SSTAT:
			value = m_sparam.empty() ? 0x80 : 0x00;
			break;
		case HIF_IRQ_E4:
			value = m_host_irq_e4;
			break;
		case HIF_IRQ_SUMMARY:
			value = (m_host_irq_e4 & ~m_host_irq_mask_e4) ? 0x04 : 0x00;
			break;
		default:
		{
			auto it = m_io.find(HOSTIF_BASE + (offset & ~3u));
			value = (it != m_io.end()) ? (it->second >> ((offset & 3) * 8)) : 0;
			if (log_unknown)
			{
				u8& n = m_io_logged[((HOSTIF_BASE + offset) << 1) | 0];
				if (n < 4)
				{
					n++;
					Log("MechaCon: DSP read%d  +%03X -> %X (pc %08X)", size * 8, offset, value, m_cpu.GetPC());
				}
			}
			break;
		}
	}
	return value;
}

void Dragon::HostIfWrite(u32 offset, u32 value, int size)
{
	switch (offset)
	{
		case HIF_SRESULT:
			if (m_sresult.size() < 16)
				m_sresult.push_back(static_cast<u8>(value));
			return;
		case HIF_SCTRL:
			// Bit 7 cleared: the command is done.
			if (!(value & 0x80))
				m_scmd_busy = false;
			return;
		case HIF_IRQ_E4:
			m_host_irq_e4 &= ~static_cast<u8>(value);
			UpdateHostInterrupt();
			return;
		default:
			break;
	}

	u32& word = m_io[HOSTIF_BASE + (offset & ~3u)];
	const u32 shift = (offset & 3) * 8;
	const u32 mask = (size == 4 ? 0xFFFFFFFFu : ((1u << (size * 8)) - 1)) << shift;
	word = (word & ~mask) | ((value << shift) & mask);
	if (log_unknown)
	{
		u8& n = m_io_logged[((HOSTIF_BASE + offset) << 1) | 1];
		if (n < 4)
		{
			n++;
			Log("MechaCon: DSP write%d +%03X <- %X (pc %08X)", size * 8, offset, value, m_cpu.GetPC());
		}
	}
}

void Dragon::HostWriteSCommand(u8 cmd)
{
	m_scmd = cmd;
	m_scmd_busy = true;
	m_sresult.clear();
	m_host_irq_e4 |= E4_SCOMMAND;
	UpdateHostInterrupt();
}

void Dragon::HostWriteSParam(u8 value)
{
	if (m_sparam.size() < 16)
		m_sparam.push_back(value);
}

u8 Dragon::HostReadSResult()
{
	if (m_sresult.empty())
		return 0;
	const u8 value = m_sresult.front();
	m_sresult.pop_front();
	return value;
}

void Dragon::HostResetSResult()
{
	m_sresult.clear();
}

u8 Dragon::HostReadSStatus() const
{
	u8 status = 0;
	if (m_scmd_busy)
		status |= 0x40;
	if (m_sresult.empty())
		status |= 0x80;
	if (m_sparam.empty())
		status |= 0x08;
	return status;
}

bool Dragon::RunUntilSCommandDone(u32 max_cycles)
{
	u32 done = 0;
	while (m_scmd_busy && done < max_cycles && !m_crashed)
	{
		Run(1024);
		done += 1024;
	}
	return !m_scmd_busy;
}

// ---------------------------------------------------------------------------------------------------------------------
// Save states
// ---------------------------------------------------------------------------------------------------------------------

void Dragon::DoState(StateStream& s)
{
	s.Marker(0x44524147); // "DRAG"
	m_cpu.DoState(s);
	s.Do(m_ram);
	s.Do(m_io);
	s.Do(m_patch);
	s.Do(m_patch_unlocked);
	s.Do(m_patch_key_low);
	s.Do(m_intc_pending);
	s.Do(m_intc_enable);
	s.Do(m_intc_priority);
	s.Do(m_intc_threshold);
	s.Do(m_intc_in_service);
	s.Do(m_intc_level);
	s.Do(m_irq_status);
	s.Do(m_timer);
	s.Do(m_scmd);
	s.Do(m_scmd_busy);
	s.Do(m_sparam);
	s.Do(m_sresult);
	s.Do(m_host_irq_e4);
	s.Do(m_host_irq_mask_e4);
	s.Do(m_gpio_in);
	s.Do(m_sio_buf);
	s.Do(m_sio_count);
	s.Do(m_sio_control);
	s.Do(m_sio_busy);
	m_chip.DoState(s);
	s.Do(m_adc_input);
	s.Do(m_des_regs);
	s.Do(m_adc_regs);
	s.Do(m_uart_rx);
	s.Do(m_uart_line);
	s.Do(m_keystore_index);
	s.Do(m_cycles);
	s.Do(m_crashed);
	s.Marker(0x444E4544); // "DEND"
}

// ---------------------------------------------------------------------------------------------------------------------
// Serial engine to the RTC + EEPROM chip (RTCEEPROM.cpp)
// ---------------------------------------------------------------------------------------------------------------------

void Dragon::SerialStart()
{
	// The slots hold two bytes each (bytes 0 and 1 of every 32-bit word), sent in order, full duplex.
	const u32 slots = std::max<u32>(m_sio_count, 1);
	std::vector<u8> data(slots * 2);
	for (u32 i = 0; i < slots * 2; i++)
		data[i] = m_sio_buf[((i / 2) * 4 + (i & 1)) & 0x3FF];
	if (log_serial)
	{
		std::string line;
		for (u8 b : data)
		{
			char hex[4];
			std::snprintf(hex, sizeof(hex), " %02X", b);
			line += hex;
		}
		Log("MechaCon: serial out%s", line.c_str());
	}
	m_chip.Transfer(data);
	if (log_serial)
	{
		std::string line;
		for (u8 b : data)
		{
			char hex[4];
			std::snprintf(hex, sizeof(hex), " %02X", b);
			line += hex;
		}
		Log("MechaCon: serial in %s", line.c_str());
	}
	for (u32 i = 0; i < slots * 2; i++)
		m_sio_buf[((i / 2) * 4 + (i & 1)) & 0x3FF] = data[i];
	// About 1 MHz serial clock.
	m_sio_busy = static_cast<s32>(slots * 16 * 32);
}

void Dragon::DesStart(bool encrypt)
{
	auto put = [](u8* p, u32 hi, u32 lo) {
		for (int i = 0; i < 4; i++)
		{
			p[i] = static_cast<u8>(hi >> (24 - i * 8));
			p[4 + i] = static_cast<u8>(lo >> (24 - i * 8));
		}
	};
	u8 key[8], data[8];
	put(key, m_des_regs[0x14 / 4], m_des_regs[0x10 / 4]);
	put(data, m_des_regs[0x1C / 4], m_des_regs[0x18 / 4]);
	DesContext dc;
	desInit(&dc, key, 8);
	if (encrypt)
		desEncryptBlock(&dc, data, data);
	else
		desDecryptBlock(&dc, data, data);
	m_des_regs[0x2C / 4] = (data[0] << 24) | (data[1] << 16) | (data[2] << 8) | data[3];
	m_des_regs[0x28 / 4] = (data[4] << 24) | (data[5] << 16) | (data[6] << 8) | data[7];
	m_des_regs[0x08 / 4] = 0; // done, no error
}

void Dragon::UARTReceive(const u8* data, size_t size)
{
	m_uart_rx.insert(m_uart_rx.end(), data, data + size);
	if (!m_uart_rx.empty())
		RaiseSource(SRC_UART_RX);
}
