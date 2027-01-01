// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "CDVD/Mecha/ARM7.h"

#include "common/Pcsx2Defs.h"

#include <array>
#include <bitset>
#include <vector>



// The hardware of the PocketStation (SCPH-4000): ARM7TDMI, 2 KB RAM, 16 KB BIOS, 128 KB flash (the memory card file),
// 32x32 LCD, five buttons, timers, RTC and the serial port to the console. The kernel in the BIOS answers the memory card
// commands itself, byte by byte. Reference: psx-spx "Pocketstation" (devtools/pocketstation/ref/pocketstation.md).
// Not emulated: sound (DAC writes are dropped), infrared, data aborts, the garbage of 8 bit reads from flash and BIOS.
namespace PocketStation
{
	class Unit final : private Mecha::ARMBus
	{
	public:
		static constexpr u32 BIOS_SIZE = 0x4000;
		static constexpr u32 FLASH_SIZE = 0x20000;
		static constexpr u32 SECTOR_SIZE = 0x80;
		static constexpr u32 NUM_SECTORS = FLASH_SIZE / SECTOR_SIZE;

		enum Button : u8
		{
			BUTTON_ACTION = 1 << 0,
			BUTTON_RIGHT = 1 << 1,
			BUTTON_LEFT = 1 << 2,
			BUTTON_DOWN = 1 << 3,
			BUTTON_UP = 1 << 4,
		};

		struct Screen
		{
			std::array<u32, 32> rows; // bit 0 = left pixel, 1 = black, already turned for the viewer
			bool on;
			bool led;
			bool docked;
		};

		Unit(const u8* bios, const u8* flash);
		~Unit() override;

		// Cold start, like the reset button (the RTC starts at the time of the computer).
		void PowerOn();

		// In the slot of the console: supplies power and the serial port.
		void SetDocked(bool docked);
		bool IsDocked() const { return m_docked; }

		void SetButtons(u8 buttons);

		// Lets emulated time pass. Time used by transfers since the last call is taken off.
		void RunSeconds(double seconds);

		// One transfer of the console: /SEL low, the bytes, /SEL high. Returns the number of bytes that got an /ACK.
		u32 Transfer(const u8* in, u8* out, u32 size);

		void GetScreen(Screen* screen) const;

		// Sectors written by the kernel since the last call, the caller saves them to the card file.
		bool TakeDirtySector(u32* sector);
		const u8* GetFlash() const { return m_flash.data(); }

		void DoState(Mecha::StateStream& s);

	private:
		static constexpr u32 INT_FIQ_MASK = (1u << 6) | (1u << 13);
		static constexpr u32 INT_COM = 1u << 6;
		static constexpr u32 INT_RTC = 1u << 9;
		static constexpr u32 INT_DOCK = 1u << 11;
		static constexpr u32 INT_WAKEUP = (1u << 0) | (1u << 9) | (1u << 10) | (1u << 11);

		struct Timer
		{
			u32 reload = 0xFFFF;
			u32 count = 0xFFFF;
			u32 mode = 0;
			u32 prescale = 0;
		};

		// ARMBus
		u8 Read8(u32 addr) override;
		u16 Read16(u32 addr) override;
		u32 Read32(u32 addr) override;
		void Write8(u32 addr, u8 value) override;
		void Write16(u32 addr, u16 value) override;
		void Write32(u32 addr, u32 value) override;

		u32 ReadIO(u32 addr);
		void WriteIO(u32 addr, u32 value);
		void WriteFlash(u32 addr, u16 value);

		u32 GetClockHz() const;
		void RunCycles(s64 cycles);
		void Advance(u32 cycles);
		void AdvanceRTC(u32 ticks);
		void TickSecond();
		void IncrementRTCField(u32 field);
		void RaiseInterrupt(u32 bits);
		u32 GetIntInput() const;
		u32 GetIntLatch() const;
		void UpdateInterrupts();
		void UpdateComInterrupt();
		void UpdateVirtualMap();

		// Runs until the kernel sets /ACK, or gives up when it waits for /SEL high instead.
		bool RunUntilAck(u32 max_cycles);
		// Runs until the kernel reads the status of the serial port (it waits for a byte).
		void RunUntilPoll(u32 max_cycles);

		Mecha::ARM7 m_cpu;
		std::array<u8, BIOS_SIZE> m_bios = {};
		std::array<u8, FLASH_SIZE> m_flash = {};
		std::array<u8, 0x800> m_ram = {};
		std::array<u8, 0x100> m_extra_flash = {};
		std::bitset<NUM_SECTORS> m_dirty;

		// memory control
		u32 m_f_ctrl = 0;
		u32 m_f_bank_flg = 0;
		std::array<u32, 16> m_f_bank_val = {};
		std::array<s8, 16> m_virt_map = {}; // virtual bank -> physical bank, -1 = unmapped
		u32 m_f_wait1 = 0;
		u32 m_f_wait2 = 0x14;
		u32 m_flash_unlock = 0; // 0-2: steps of the unlock sequence, 3: unlocked
		s32 m_flash_sector = -1;
		u32 m_flash_written = 0;
		std::array<u8, SECTOR_SIZE> m_flash_page = {};

		// interrupts
		u32 m_int_latch = 0;
		u32 m_int_mask = 0;
		u8 m_buttons = 0;
		bool m_docked = false;
		bool m_com_irq_level = false;

		// timers and clock
		std::array<Timer, 3> m_timers;
		u32 m_clk_mode = 7;
		u32 m_clk_ready_delay = 0;
		bool m_halted = false;

		// RTC, BCD
		u32 m_rtc_mode = 0;
		u32 m_rtc_adjust_writes = 0;
		u8 m_rtc_sec = 0, m_rtc_min = 0, m_rtc_hour = 0, m_rtc_dow = 1;
		u8 m_rtc_day = 1, m_rtc_month = 1, m_rtc_year = 0;
		u32 m_rtc_sub = 0; // 32768 Hz ticks within the second
		u64 m_rtc_frac = 0; // remainder of CPU cycles -> 32768 Hz ticks

		// serial port
		u32 m_com_mode = 0;
		u32 m_com_ctrl1 = 0;
		u32 m_com_stat1 = 2; // bit 1: not selected
		u32 m_com_stat2 = 0;
		u8 m_com_rx = 0;
		u8 m_com_tx = 0;
		bool m_selected = false;
		bool m_ack = false;
		u32 m_com_polls = 0;

		// LCD, ports, sound, infrared
		u32 m_lcd_mode = 0;
		u32 m_lcd_cal = 0;
		std::array<u32, 32> m_vram = {};
		u32 m_iop_ctrl = 0;
		u32 m_iop_data = 0x22; // bit 1 LED (1 = off), bit 5 speaker (1 = off)
		u32 m_dac_ctrl = 0;
		u32 m_dac_data = 0;
		u32 m_batt_ctrl = 3;
		u32 m_irda_mode = 2;
		u32 m_irda_data = 0;

		// The kernel sets the clock to 1999-01-01 at a cold start, it is set to the time of the computer afterwards.
		double m_seconds_since_power_on = 0.0;
		bool m_clock_set = false;
		void SetClockToHostTime();

		s64 m_cycles_ahead = 0; // used by transfers, taken off the next RunSeconds
		double m_cycle_frac = 0.0;
	};
} // namespace PocketStation
