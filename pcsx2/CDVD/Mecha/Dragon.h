// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "ARM7.h"

#include <array>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

// Low level emulation of the "Dragon" MechaCon (CXR706080/CXR716080/CXR726080, firmware 5.xx and 6.xx): an ARM7TDMI
// with 16 KB of RAM, its peripherals and the MechaCon side of the CD/DVD DSP's host interface. Only the S-commands go
// to the firmware, the drive itself (N-commands, sectors, the servo) stays high level in CDVD.cpp.
//
// Everything about the hardware was worked out from the firmware (devtools/mechacon/), so the names are guesses and
// it needs proper testing on more firmware versions than the ones listed in CLAUDE.md.

namespace Mecha
{
	class Dragon final : public ARMBus
	{
	public:
		static constexpr u32 ROM_SIZE = 0x44000;
		static constexpr u32 RAM_BASE = 0x02000000;
		static constexpr u32 RAM_SIZE = 0x4000;
		static constexpr u32 EEPROM_SIZE = 0x400;
		// Clock of the core, the timers count at a fraction of it.
		static constexpr u32 CLOCK = 33868800;

		Dragon();
		~Dragon() override;

		// The firmware image (0x44000 bytes, shorter ones are padded).
		bool LoadFirmware(const std::vector<u8>& data);
		// The EEPROM (1 KB, 512 words). Its contents are stored in the NVM file by the caller.
		void SetEEPROM(const u8* data);
		void GetEEPROM(u8* data) const;
		bool IsEEPROMDirty() const { return m_eeprom_dirty; }
		void ClearEEPROMDirty() { m_eeprom_dirty = false; }

		void Reset();
		// Runs the MechaCon for the given number of its cycles.
		void Run(u32 cycles);

		// Host (IOP) side of the S-command interface, registers 0x16-0x18 at 0x1F402000.
		void HostWriteSCommand(u8 cmd);
		void HostWriteSParam(u8 value);
		u8 HostReadSResult();
		// Bit 6 busy, bit 7 result FIFO empty, bit 3 parameter FIFO empty (the S-status register).
		u8 HostReadSStatus() const;
		bool IsSCommandBusy() const { return m_scmd_busy; }
		void HostResetSResult();

		// Runs until the current S-command is finished, at most `max_cycles`. Returns false on a timeout.
		bool RunUntilSCommandDone(u32 max_cycles);

		// GPIO ports at 0x03101000 + 0x10 * port: input levels of the pins (outputs read back what was written).
		void SetGPIOInput(int port, u8 value) { m_gpio_in[port & 15] = value; }
		u8 GetGPIOInput(int port) const { return m_gpio_in[port & 15]; }
		u8 GetGPIOOutput(int port) const;
		// PSX (DESR): its clock chip differs. Takes effect at the next Reset().
		void SetPSX(bool psx) { m_psx = psx; }
		void SetKeyStore(const u16* data) { std::memcpy(m_keystore.data(), data, sizeof(u16) * m_keystore.size()); }
		void SetADCInput(int channel, u8 value) { m_adc_input[channel & 7] = value; }
		// Factory test UART (0x03003800): bytes typed into its RX side. The firmware's TESTMODE protocol is hex text
		// ending with CR or LF; what it sends back is logged a line at a time ("MechaCon UART:").
		void UARTReceive(const u8* data, size_t size);

		u8 PeekRAM8(u32 addr) const { return m_ram[(addr - RAM_BASE) & (RAM_SIZE - 1)]; }
		u32 PeekRAM32(u32 addr) const
		{
			u32 v;
			std::memcpy(&v, &m_ram[(addr - RAM_BASE) & (RAM_SIZE - 4)], 4);
			return v;
		}

		u32 GetPC() const { return m_cpu.GetPC(); }
		bool HasCrashed() const { return m_crashed; }
		ARM7& GetCPU() { return m_cpu; }

		// Presses the power button (GPIO port 4 bit 1) like a person would and waits until the console is on.
		// Call after Reset(), the firmware starts in standby.
		void PowerOn();

		// Clock: by default registers 0-6 (BCD seconds to year) follow the host clock. With these set, the
		// caller keeps the time: rtc_read fills the 7 registers, rtc_write gets one register written by the firmware.
		std::function<void(u8* regs)> rtc_read;
		std::function<void(int reg, u8 value)> rtc_write;

		// Called before every instruction when set (slow, for debugging tools).
		std::function<void(Dragon&)> debug_hook;
		// Debugging: log the first accesses to every unknown register.
		bool log_unknown = true;
		bool log_serial = false; // transfers to the RTC+EEPROM chip
		// Optional log sink (printf style); defaults to the PCSX2 console.
		void (*log_func)(const char* msg) = nullptr;

		u8 Read8(u32 addr) override;
		u16 Read16(u32 addr) override;
		u32 Read32(u32 addr) override;
		void Write8(u32 addr, u8 value) override;
		void Write16(u32 addr, u16 value) override;
		void Write32(u32 addr, u32 value) override;

		// Save states.
		struct SaveData;
		std::vector<u8> SaveState() const;
		bool LoadState(const std::vector<u8>& data);

	private:
		template <typename T>
		T ReadMem(u32 addr);
		template <typename T>
		void WriteMem(u32 addr, T value);

		u32 IORead(u32 addr, int size);
		void IOWrite(u32 addr, u32 value, int size);

		void Log(const char* fmt, ...);

		// Interrupt controller (0x03808000).
		void RaiseSource(int source);
		void UpdateInterrupts();
		u32 IntcRead(u32 offset);
		void IntcWrite(u32 offset, u32 value, int size);

		// Timers (0x03005400).
		void AdvanceTimers(u32 cycles);

		// DSP host interface (0x03600000).
		u32 HostIfRead(u32 offset, int size);
		void HostIfWrite(u32 offset, u32 value, int size);
		void UpdateHostInterrupt();

		ARM7 m_cpu;

		std::vector<u8> m_rom;
		std::array<u8, RAM_SIZE> m_ram{};
		std::array<u8, EEPROM_SIZE> m_eeprom{};
		bool m_eeprom_dirty = false;

		// Registers without a model: read back what was written.
		std::map<u32, u32> m_io;
		std::map<u32, u8> m_io_logged;

		// ROM patch unit (0x03880000): 4 channels which replace one word of ROM each.
		struct PatchChannel
		{
			u8 enabled;
			u32 addr;
			u32 value;
		};
		std::array<PatchChannel, 4> m_patch{};
		bool m_patch_unlocked = false;
		u16 m_patch_key_low = 0;

		// Interrupt controller.
		u32 m_intc_pending = 0;
		u32 m_intc_enable = 0;
		std::array<u8, 32> m_intc_priority{};
		u8 m_intc_threshold = 0;
		std::vector<int> m_intc_in_service;
		u32 m_intc_level = 0; // sources driven by a level (OR'ed into pending)
		u32 m_irq_status = 0; // simple FIQ status (0x80/0x84)

		// Timers: 3 channels.
		struct Timer
		{
			u8 control;
			u16 reload;
			u16 counter;
			u32 prescale_acc;
		};
		std::array<Timer, 3> m_timer{};

		// Host interface.
		u8 m_scmd = 0;
		bool m_scmd_busy = false;
		std::deque<u8> m_sparam;
		std::deque<u8> m_sresult;
		u8 m_host_irq_e4 = 0; // pending causes of the host interrupt (0x036000E4)
		u8 m_host_irq_mask_e4 = 0;

		std::array<u8, 16> m_gpio_in{};

		// Serial engine (0x03003000) to the RTC+EEPROM chip, buffer at 0x03003100-0x030034FF with 16 bits in each
		// 32-bit slot (an EEPROM read of 0xA2 bytes uses 0x148 bytes of it).
		void SerialStart();
		void SerialTransfer(std::vector<u8>& data);
		u8 RTCReadRegister(int reg) const;
		void RTCWriteRegister(int reg, u8 value);
		std::array<u8, 0x400> m_sio_buf{}; // up to 255 slots
		u32 m_sio_count = 0;
		u32 m_sio_control = 0;
		s32 m_sio_busy = 0; // cycles until the transfer is done
		// RTC: registers 0-6 are the time in BCD, kept as an offset to the host clock.
		std::array<u8, 16> m_rtc_regs{};
		s64 m_rtc_offset = 0;
		bool m_eeprom_write_enabled = false;
		bool m_psx = false;

		// A/D converter (0x03002000): +0 bits 0-2 channel, +4 bit 2 start, +0xC result, source 9 when done.
		std::array<u8, 8> m_adc_input{};

		// DES engine (0x03004100): +0x00 1 encrypt / 0 decrypt and start, +0x08 bit 0 busy, bit 1 error,
		// +0x10/+0x14 key (low/high half, big endian), +0x18/+0x1C data, +0x28/+0x2C result.
		void DesStart(bool encrypt);
		u32 m_des_regs[0x30 / 4] = {};
		u32 m_adc_regs[4] = {};

		// UART (0x03003800): +0x14 TX data, +0x1C status (bit 5 TX empty, bits 2/3/9 errors), +0x20 RX data,
		// +0x28 RX level (bits 0-4). Sources 11 RX, 12 TX.
		std::deque<u8> m_uart_rx;
		std::string m_uart_line;

		// Key store (0x03004F00): +0 index, each read of +8 returns one halfword and advances the index.
		// Its contents are the encrypted key store (eks.bin), the firmware holds the key to decrypt it.
		std::array<u16, 0x200> m_keystore{};
		u32 m_keystore_index = 0;

		u64 m_cycles = 0;
		bool m_crashed = false;
	};
} // namespace Mecha
