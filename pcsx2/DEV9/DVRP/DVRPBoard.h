// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "DVRPAta.h"
#include "FRCpu.h"

#include <array>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <vector>

// The DVRP board of the PSX (DESR): a Fujitsu MB91301 (FR core) with SDRAM, the peripherals of the MB91301 and the
// devices on its external bus. Only the parts that the firmware was seen to use are emulated.

namespace DVRP
{
	class Board final : public FRBus
	{
	public:
		static constexpr u32 SDRAM_BASE = 0x10000000;
		static constexpr u32 SDRAM_SIZE = 8 * 1024 * 1024;
		static constexpr u32 IRAM_BASE = 0x00010000;
		static constexpr u32 IRAM_SIZE = 0x10000;
		static constexpr u32 DRAM_BASE = 0x0003F000;
		static constexpr u32 DRAM_SIZE = 0x1000;
		// Parallel NOR flash on the external bus (16 bit, AMD command set, bottom boot: 8 x 8 KB, then 64 KB sectors).
		// It holds the boot loader, two firmware banks and the settings. Needs proper testing: size and ID assumed.
		static constexpr u32 FLASH_BASE = 0x00400000;
		static constexpr u32 FLASH_SIZE = 4 * 1024 * 1024;

		Board();
		~Board() override;

		// Loads a DVRP firmware file (.udm or .star, "DVRP" container): section 0 goes to SDRAM.
		// Returns false and sets error if the file can't be used.
		bool LoadFirmware(const std::vector<u8>& file, std::string* error);
		bool HasFirmware() const { return m_firmware_loaded; }

		void Reset();
		void Run(s32 cycles);
		// Run without touching the trace hook of the CPU.
		void RunNoTraceSetup(s32 cycles);

		FRCpu& GetCpu() { return m_cpu; }

		// Logging of accesses to devices that aren't emulated.
		bool log_unknown = true;
		// Traces every instruction (very slow).
		bool trace = false;
		// Debugging: logs writes to [watch_start, watch_end).
		u32 watch_start = 0, watch_end = 0;

		// FRBus
		u8 Read8(u32 addr) override;
		u16 Read16(u32 addr) override;
		u32 Read32(u32 addr) override;
		void Write8(u32 addr, u8 value) override;
		void Write16(u32 addr, u16 value) override;
		void Write32(u32 addr, u32 value) override;
		u16 Fetch16(u32 addr) override;

		// Host interface: the registers that the IOP sees at 0x10004000 (offset 0x000-0x3FF). The FR side of the same
		// mailbox is the ASIC at 0x01010000, with the same offsets for the command part (0x10-0x3C).
		u16 HostRead(u32 offset);
		void HostWrite(u32 offset, u16 value);
		// Called when the interrupt line to the IOP changes.
		void (*host_irq)(void* opaque, bool asserted) = nullptr;
		void* host_opaque = nullptr;

		// Data path between the IOP (DEV9 DMA channel 8, or the PIO registers 0x120/0x122) and the DMAC of the
		// MB91301. The IOP sets bit 1 of 0x100 before a DMA and waits until it is clear again.
		bool HostDmaActive() const { return (m_host.sync & 2) != 0; }
		void HostDmaWrite(const u8* data, u32 size);
		// A read by the IOP waits for the data, like the DMA of the SPEED chip waits for the DREQ of the DVRP: the
		// firmware often starts its DMAC only after the IOP has started reading. Begin lets the DMAC channel to the
		// IOP run, Ready tells when the FIFO holds the whole transfer, End copies it (zeros for anything missing).
		void HostDmaReadBegin(u32 size);
		bool HostDmaReadReady() const { return m_host.to_iop.size() >= m_host.iop_wants; }
		void HostDmaReadEnd(u8* data, u32 size);

		// The HDD, shared with the IOP.
		Ata& GetAta() { return m_ata; }

		u8* GetSDRAM() { return m_sdram.get(); }
		u8* GetFlash() { return m_flash.get(); }

		std::string Disassemble(u32 pc, u32* length);

	private:
		enum class Width
		{
			Byte = 1,
			Half = 2,
			Word = 4
		};

		u32 IORead(u32 addr, Width w);
		void IOWrite(u32 addr, u32 value, Width w);
		u8 IORead8(u32 addr);
		void IOWrite8(u32 addr, u8 value);
		u32 ExtRead(u32 addr, Width w);
		void ExtWrite(u32 addr, u32 value, Width w);
		void LogUnknown(const char* what, u32 addr, u32 value, Width w);
		bool HostAsicRead(u32 addr, Width w, u32* value);
		bool HostAsicWrite(u32 addr, u32 value, Width w);
		void UpdateHostIrq();
		void UpdateAsicIrq();
		void UpdateAtaIrq();
		u8 ExtRegByte(u32 addr) const;
		u16 FlashRead(u32 offset);
		void FlashWrite(u32 offset, u16 value);

		void RunDmac();
		bool RunDmacChannel(u32 ch);

		void UpdateInterrupts();
		void StepTimers(s32 cycles);
		void UartTx(u32 ch, u8 value);
		void I2cControl(u32 ch, u8 value);

		static void TraceHook(void* opaque, u32 pc);
		static void UndefinedHook(void* opaque, u32 pc, u16 opcode);

		FRCpu m_cpu;
		std::unique_ptr<u8[]> m_sdram;
		std::unique_ptr<u8[]> m_flash;
		u32 m_flash_cycle = 0; // position in the unlock sequence
		bool m_flash_autoselect = false;
		bool m_flash_erase_setup = false;
		bool m_flash_program = false;
		std::array<u8, IRAM_SIZE> m_iram = {};
		std::array<u8, DRAM_SIZE> m_dram = {};
		std::array<u8, 0x1000> m_io = {}; // 0x000-0xFFF, plain storage behind the emulated registers
		std::array<u32, 10> m_dma_addr = {}; // DMASA0/DMADA0 ... DMASA4/DMADA4 at 0x1000

		u32 m_entry = 0;
		bool m_firmware_loaded = false;

		struct Timer
		{
			u16 reload = 0;
			u16 count = 0;
			u16 control = 0;
			s32 prescale = 0;
		};
		std::array<Timer, 3> m_timers;

		std::array<std::string, 3> m_uart_line;

		struct I2c
		{
			s32 delay = 0; // CPU cycles until the current byte is on the bus (INT)
			std::string log; // the bytes of the current transfer, for the log
		};
		std::array<I2c, 2> m_i2c;

		// Mailbox between the IOP and the DVRP.
		struct Host
		{
			u16 cmd = 0;
			std::deque<u16> args;
			std::deque<u16> ret;
			u16 cause = 0;
			u16 intr_stat = 0; // to the IOP
			u16 intr_mask = 0;
			std::array<u16, 4> status = {}; // 0x30-0x3C
			u32 asic_stat = 0; // ASIC interrupt status (FR 0x010100A4), bit 0 = command from the IOP
			u32 asic_mask = 0; // FR 0x010100A8
			bool irq = false;
			u8 dma_dir = 0; // 0x004 bits 0-2: 0 DVRP to IOP, 1 IOP to DVRP (other values unknown)
			u16 reset = 0; // 0x008
			u16 sync = 0; // 0x100
			u16 dma_blocks = 0; // 0x108, blocks of 128 bytes
			u16 dma_width = 0; // 0x10C
			u16 pio_low = 0; // 0x120, the low half of a word for the FIFO
			std::deque<u8> to_fr; // data from the IOP, taken by a DMAC channel
			std::deque<u8> to_iop; // data for the IOP, put there by a DMAC channel
			u32 iop_wants = 0; // bytes the IOP is reading: a DMAC channel to the IOP only runs while it reads
		} m_host;

		Ata m_ata;
		bool m_ata_irq = false;
		bool m_ata_dmarq = false;

		// Registers of devices that aren't emulated: they read back what was written (byte granular).
		std::map<u32, u8> m_ext_regs;

		// Unknown device accesses already reported, by address and direction.
		std::map<u64, u32> m_unknown_seen;
		u32 m_unknown_reports = 0;

		// Polled accesses (the remote control codes every frame, status chips on the I2C bus) are logged when they
		// change: the text of the last one per key and how many identical ones were not logged since.
		struct Repeated
		{
			std::string text;
			u32 count = 0;
		};
		std::map<std::string, Repeated> m_log_last;
		// Returns false if text is the same as last time for key, else a note about the skipped repeats ("" if none).
		bool LogIfChanged(const std::string& key, const std::string& text, std::string* note);
	};
} // namespace DVRP
