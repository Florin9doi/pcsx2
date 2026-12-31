// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "CDVD/Mecha/MechaBoard.h"
#include "CDVD/Mecha/RTCEEPROM.h"
#include "CDVD/Mecha/SPC970.h"

#include <array>
#include <deque>
#include <functional>
#include <string>
#include <vector>

// The MechaCon of firmware 1.xx-3.xx: Sony CXP101064/CXP102064/CXP103049, an SPC970 core with a mask ROM of
// 192 or 256 KB at the top of the address space, 12 KB RAM and its peripherals at 0x0100-0x02FF, and the DSP
// (CXD1869 and later, with the IOP's CDVD registers) at 0x8000.
//
// Everything here comes from reading firmware 3.08J, there is no documentation. Most of it is a guess that
// needs proper testing.

namespace Mecha
{
	class CXP final : public SPC970Bus, public Board
	{
	public:
		static constexpr u32 RAM_SIZE = 0x8000; // 0x0000-0x7FFF, the chip only has 0x0000-0x2FFF (guess)
		static constexpr u32 DSP_BASE = 0x8000;
		static constexpr u32 DSP_SIZE = 0x200;
		// CPU clock (guess): the DSP's 33.8688 MHz halved. The timers count at 33.8688 MHz / 32, which gives the
		// kernel's tick of 1 ms with its period of 0x422.
		u32 GetClock() const override { return CLOCK; }
		static constexpr u32 CLOCK = 16934400;
		static constexpr u32 TIMER_DIV = 16; // CPU cycles per timer count

		CXP();
		~CXP() override;

		static constexpr u32 EEPROM_SIZE = RTCEEPROM::EEPROM_SIZE;

		bool LoadFirmware(const std::vector<u8>& data);
		// The EEPROM (1 KB). Its contents are stored in the NVM file by the caller.
		void SetEEPROM(const u8* data) override;
		void GetEEPROM(u8* data) const override;
		bool IsEEPROMDirty() const override { return m_chip.eeprom_dirty; }
		void ClearEEPROMDirty() override { m_chip.eeprom_dirty = false; }
		// The RTC + EEPROM chip (its rtc_read/rtc_write let the caller keep the time).
		RTCEEPROM& GetRTCEEPROM() override { return m_chip; }
		void Reset();
		// Reset(), then the first 1.5 s, in which the firmware reads the EEPROM (no power button on these boards).
		void Start() override
		{
			Reset();
			Run(CLOCK * 3 / 2);
		}
		void Run(u32 cycles) override;
		// Nothing to do: the UART test protocol of these firmwares always answers. Port 2 bits 3/4 low at reset
		// (FE0006 in 3.08J) is not a test pin, it waits for a clocked 16 bit code which starts factory self-tests.
		void SetTestMode(bool test) override {}

		// Host (IOP) side of the S-command interface, registers 0x16-0x18 at 0x1F402000.
		void HostWriteSCommand(u8 cmd) override;
		void HostWriteSParam(u8 value) override;
		u8 HostReadSResult() override;
		u8 HostReadSStatus() const override;
		void HostResetSResult() override;
		bool RunUntilSCommandDone(u32 max_cycles) override;

		// Factory test UART (0x0190): bytes typed into its RX side.
		void UARTReceive(const u8* data, size_t size) override;

		void DoState(StateStream& s) override;

		u32 GetPC() const { return m_cpu.GetPC(); }
		bool HasCrashed() const override { return m_cpu.HasCrashed(); }
		SPC970& GetCPU() { return m_cpu; }
		u8 PeekRAM8(u32 addr) const { return m_ram[addr & (RAM_SIZE - 1)]; }

		// Called before every instruction when set (slow, for debugging tools).
		std::function<void(CXP&)> debug_hook;
		// Called for every write when set (debugging).
		std::function<void(u32 addr, u8 value)> write_hook;
		bool log_unknown = true;
		bool log_dsp = false;
		bool log_serial = false; // transfers to the RTC+EEPROM chip
		void (*log_func)(const char* msg) = nullptr;

		u8 Read8(u32 addr) override;
		void Write8(u32 addr, u8 value) override;
		u8 Fetch8(u32 addr) override;
		void InterruptTaken(u32 vector) override;

	private:
		void Log(const char* fmt, ...);
		u8 SFRRead(u32 addr);
		void SFRWrite(u32 addr, u8 value);
		u8 DSPRead(u32 addr);
		void DSPWrite(u32 addr, u8 value);

		void AdvanceTimers(u32 cycles);
		void SerialStart(int ch);
		void OldEEPROMTransfer(std::vector<u8>& data);
		void UpdateInterrupts();
		void SetFlag(int vector, bool on);

		SPC970 m_cpu;

		std::vector<u8> m_rom;
		u32 m_rom_base = 0;
		std::array<u8, RAM_SIZE> m_ram{};
		std::array<u8, 0x200> m_sfr{};
		std::array<u8, DSP_SIZE> m_dsp{};
		std::array<u16, 0x200> m_logged{}; // accesses logged per SFR/DSP register

		// Timers.
		u32 m_timer_frac = 0;
		u16 m_tick_count = 0; // 0x286 period, 0x28A bits 2-3
		u16 m_timer_a = 0; // 0x284, 0x28B bits 0-3
		u16 m_timer_b = 0; // 0x288, 0x28A bits 6-7

		// Serial engines: 0x170 (buffer 0x300) to the RTC+EEPROM chip, 0x174 (buffer 0x380) unknown.
		RTCEEPROM m_chip;
		s32 m_sio_busy[2] = {};
		// Boards of 1.xx/2.xx have an EEPROM (with its own protocol) and an RTC chip, the firmwares of 3.xx
		// also support the single chip of the Dragon boards (strap on port 8 bit 2), which is emulated for them.
		bool m_single_chip = false;
		bool m_old_write_enabled = false;

		// UART.
		std::deque<u8> m_uart_rx;
		std::string m_uart_line;

		// S-command interface.
		std::deque<u8> m_s_params;
		std::deque<u8> m_s_result;
		u8 m_s_cmd = 0;
		bool m_s_busy = false;

		u64 m_cycles = 0;
	};
} // namespace Mecha
