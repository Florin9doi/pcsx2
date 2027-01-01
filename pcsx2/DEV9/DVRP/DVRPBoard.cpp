// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "DVRPBoard.h"
#include "FRDisasm.h"

#include "DVRPLog.h"

#include <algorithm>
#include <cstring>

namespace DVRP
{
	// MB91301 I/O registers (direct area and the I/O area up to 0xFFF).
	enum : u32
	{
		IO_EIRR = 0x040,
		IO_ENIR = 0x041,
		IO_ELVR = 0x042,
		IO_DICR = 0x044,
		IO_HRCL = 0x045,
		IO_TMRLR0 = 0x048, // + 8 * channel
		IO_TMR0 = 0x04A,
		IO_TMCSR0 = 0x04E,
		IO_SSR0 = 0x060, // + 8 * channel
		IO_SODR0 = 0x061,
		IO_SCR0 = 0x062,
		IO_SMR0 = 0x063,
		IO_IBCR0 = 0x094, // I2C interface, + 0x20 * channel
		IO_IBSR0 = 0x095,
		IO_IDAR0 = 0x09D,
		IO_DMACA0 = 0x200, // + 8 * channel
		IO_DMACR = 0x240,
		IO_BSD0 = 0x3F0,
		IO_BSD1 = 0x3F4,
		IO_BSDC = 0x3F8,
		IO_ICR00 = 0x440,
		IO_ICR47 = 0x46F,
		IO_RSRR = 0x480,
		IO_DMASA0 = 0x1000,
	};

	enum : u16
	{
		TMCSR_TRG = 1 << 0,
		TMCSR_CNTE = 1 << 1,
		TMCSR_UF = 1 << 2,
		TMCSR_INTE = 1 << 3,
		TMCSR_RELD = 1 << 4,
	};

	enum : u8
	{
		SSR_TIE = 1 << 0,
		SSR_RIE = 1 << 1,
		SSR_TDRE = 1 << 3,
		SSR_RDRF = 1 << 4,
	};

	enum : u8
	{
		IBCR_INT = 1 << 0,
		IBCR_INTE = 1 << 1,
		IBCR_MSS = 1 << 4,
		IBCR_SCC = 1 << 5,
		IBCR_BEIE = 1 << 6,
		IBCR_BER = 1 << 7,
		IBSR_ADT = 1 << 0,
		IBSR_TRX = 1 << 3,
		IBSR_LRB = 1 << 4,
		IBSR_RSC = 1 << 6,
		IBSR_BB = 1 << 7,
	};

	// One byte on the I2C bus (9 clocks). Needs proper testing: the bus clock is assumed to be about 100 kHz.
	static constexpr s32 I2C_BYTE_CYCLES = 6000;

	enum : u32
	{
		VEC_EXTINT0 = 16,
		VEC_RELOAD0 = 24,
		VEC_UART_RX0 = 27,
		VEC_UART_TX0 = 30,
		VEC_DMAC0 = 33,
		VEC_I2C0 = 48,
		VEC_DELAYED = 63,
	};

	// DMAC (only the fields that are used).
	enum : u32
	{
		DMACA_DENB = 1u << 31,
		DMACA_PAUS = 1u << 30,
		DMACB_DADM = 1u << 24,
		DMACB_ERIE = 1u << 20,
		DMACB_EDIE = 1u << 19,
		DSS_END = 4, // needs proper testing: the code for a normal end is assumed, the firmware clears all of DSS
	};

	Board::Board()
		: m_cpu(*this)
		, m_sdram(std::make_unique<u8[]>(SDRAM_SIZE))
		, m_flash(std::make_unique<u8[]>(FLASH_SIZE))
	{
		std::memset(m_flash.get(), 0xFF, FLASH_SIZE);
		Reset();
	}

	Board::~Board() = default;

	bool Board::LoadFirmware(const std::vector<u8>& file, std::string* error)
	{
		auto be32 = [&file](size_t off) {
			return (static_cast<u32>(file[off]) << 24) | (static_cast<u32>(file[off + 1]) << 16) |
				   (static_cast<u32>(file[off + 2]) << 8) | file[off + 3];
		};

		// Header: "DVRP", header size, version, section count, ...; section 0 at 0x30:
		// record size, load address, size, checksum, then the entry address and the data.
		if (file.size() < 0x44 || std::memcmp(file.data(), "DVRP", 4) != 0)
		{
			*error = "not a DVRP firmware file";
			return false;
		}
		const u32 load = be32(0x34);
		const u32 size = be32(0x38);
		const u32 entry = be32(0x40);
		if (load < SDRAM_BASE || load - SDRAM_BASE + static_cast<u64>(size) > SDRAM_SIZE || 0x44 + static_cast<u64>(size) > file.size())
		{
			*error = fmt::format("unexpected section 0: load {:#x} size {:#x}", load, size);
			return false;
		}
		std::memset(m_sdram.get(), 0, SDRAM_SIZE);
		std::memcpy(m_sdram.get() + (load - SDRAM_BASE), file.data() + 0x44, size);
		m_entry = entry;
		m_firmware_loaded = true;
		DVRP_LOG("DVRP: firmware version {:x}, {:#x} bytes at {:#x}, entry {:#x}", be32(0x8), size, load, entry);
		Reset();
		return true;
	}

	void Board::Reset()
	{
		m_io.fill(0);
		m_iram.fill(0);
		m_dram.fill(0);
		m_dma_addr.fill(0);
		for (Timer& t : m_timers)
			t = {};
		for (std::string& s : m_uart_line)
			s.clear();
		for (u32 i = 0; i <= IO_ICR47 - IO_ICR00; i++)
			m_io[IO_ICR00 + i] = 0x1F;
		m_io[IO_HRCL] = 0x1F;
		for (u32 ch = 0; ch < 3; ch++)
		{
			m_io[IO_SSR0 + 8 * ch] = SSR_TDRE;
			m_io[IO_SCR0 + 8 * ch] = 0x04;
		}
		m_io[IO_RSRR] = 0x80; // power-on reset
		for (I2c& i : m_i2c)
			i = {};
		m_host = {};
		m_ata.Reset();
		m_ata_irq = false;
		m_ata_dmarq = false;
		m_ext_regs.clear();

		// The boot loader in the DVRP flash is not emulated: the firmware starts at its entry with the bus already set up.
		m_cpu.ResetTo(m_entry);
		m_cpu.trace_opaque = this;
		m_cpu.undefined_hook = &Board::UndefinedHook;
		UpdateInterrupts();
	}

	void Board::Run(s32 cycles)
	{
		if (!m_firmware_loaded)
			return;
		m_cpu.trace_hook = trace ? &Board::TraceHook : nullptr;
		RunNoTraceSetup(cycles);
	}

	void Board::RunNoTraceSetup(s32 cycles)
	{
		if (!m_firmware_loaded)
			return;
		// Small slices, so that the timers stay close to the CPU.
		while (cycles > 0)
		{
			const s32 slice = std::min<s32>(cycles, 64);
			const s32 ran = m_cpu.Run(slice);
			StepTimers(ran);
			cycles -= ran;
		}
	}

	static u16 FetchForDisasm(void* opaque, u32 addr)
	{
		return static_cast<Board*>(opaque)->Fetch16(addr);
	}

	std::string Board::Disassemble(u32 pc, u32* length)
	{
		return FRDisassemble(&FetchForDisasm, this, pc, length);
	}

	void Board::TraceHook(void* opaque, u32 pc)
	{
		Board* b = static_cast<Board*>(opaque);
		u32 len;
		const std::string text = b->Disassemble(pc, &len);
		FRCpu& c = b->m_cpu;
		DVRP_LOG("{:08x}: {:<28} r0={:x} r1={:x} r2={:x} r4={:x} r12={:x} r13={:x} r14={:x} r15={:x} ps={:x}", pc, text,
			c.GetReg(0), c.GetReg(1), c.GetReg(2), c.GetReg(4), c.GetReg(12), c.GetReg(13), c.GetReg(14), c.GetReg(15), c.GetPS());
	}

	void Board::UndefinedHook(void* opaque, u32 pc, u16 opcode)
	{
		DVRP_LOG("DVRP: undefined instruction {:04x} at {:08x}", opcode, pc);
	}

	// ---------------------------------------------------------------------------------------------------------------
	// Bus

	static inline u16 LoadBE16(const u8* p) { return static_cast<u16>((p[0] << 8) | p[1]); }
	static inline u32 LoadBE32(const u8* p)
	{
		return (static_cast<u32>(p[0]) << 24) | (static_cast<u32>(p[1]) << 16) | (static_cast<u32>(p[2]) << 8) | p[3];
	}
	static inline void StoreBE16(u8* p, u16 v)
	{
		p[0] = static_cast<u8>(v >> 8);
		p[1] = static_cast<u8>(v);
	}
	static inline void StoreBE32(u8* p, u32 v)
	{
		p[0] = static_cast<u8>(v >> 24);
		p[1] = static_cast<u8>(v >> 16);
		p[2] = static_cast<u8>(v >> 8);
		p[3] = static_cast<u8>(v);
	}

	// Returns the backing memory of an address in RAM, or nullptr.
#define DVRP_RAM_PTR(addr) \
	(((addr) - SDRAM_BASE < SDRAM_SIZE) ? &m_sdram[(addr) - SDRAM_BASE] : \
	 ((addr) - DRAM_BASE < DRAM_SIZE)   ? &m_dram[(addr) - DRAM_BASE] : \
	 ((addr) - IRAM_BASE < IRAM_SIZE)   ? &m_iram[(addr) - IRAM_BASE] : nullptr)

	u16 Board::Fetch16(u32 addr)
	{
		addr &= ~1u;
		if (const u8* p = DVRP_RAM_PTR(addr))
			return LoadBE16(p);
		return static_cast<u16>(ExtRead(addr, Width::Half));
	}

	u8 Board::Read8(u32 addr)
	{
		if (const u8* p = DVRP_RAM_PTR(addr))
			return *p;
		if (addr < 0x1000)
			return IORead8(addr);
		return static_cast<u8>(ExtRead(addr, Width::Byte));
	}

	u16 Board::Read16(u32 addr)
	{
		addr &= ~1u;
		if (const u8* p = DVRP_RAM_PTR(addr))
			return LoadBE16(p);
		if (addr < 0x1028)
			return static_cast<u16>(IORead(addr, Width::Half));
		return static_cast<u16>(ExtRead(addr, Width::Half));
	}

	u32 Board::Read32(u32 addr)
	{
		addr &= ~3u;
		if (const u8* p = DVRP_RAM_PTR(addr))
			return LoadBE32(p);
		if (addr < 0x1028)
			return IORead(addr, Width::Word);
		return ExtRead(addr, Width::Word);
	}

	void Board::Write8(u32 addr, u8 value)
	{
		if (addr - watch_start < watch_end - watch_start) [[unlikely]]
			DVRP_LOG("DVRP: watch: write8 {:08x} = {:x} (pc {:08x})", addr, value, m_cpu.GetPC());
		if (u8* p = DVRP_RAM_PTR(addr))
		{
			*p = value;
			return;
		}
		if (addr < 0x1000)
			return IOWrite8(addr, value);
		ExtWrite(addr, value, Width::Byte);
	}

	void Board::Write16(u32 addr, u16 value)
	{
		if (addr - watch_start < watch_end - watch_start) [[unlikely]]
			DVRP_LOG("DVRP: watch: write16 {:08x} = {:x} (pc {:08x})", addr, value, m_cpu.GetPC());
		addr &= ~1u;
		if (u8* p = DVRP_RAM_PTR(addr))
		{
			StoreBE16(p, value);
			return;
		}
		if (addr < 0x1028)
			return IOWrite(addr, value, Width::Half);
		ExtWrite(addr, value, Width::Half);
	}

	void Board::Write32(u32 addr, u32 value)
	{
		if (addr - watch_start < watch_end - watch_start) [[unlikely]]
			DVRP_LOG("DVRP: watch: write32 {:08x} = {:x} (pc {:08x})", addr, value, m_cpu.GetPC());
		addr &= ~3u;
		if (u8* p = DVRP_RAM_PTR(addr))
		{
			StoreBE32(p, value);
			return;
		}
		if (addr < 0x1028)
			return IOWrite(addr, value, Width::Word);
		ExtWrite(addr, value, Width::Word);
	}

#undef DVRP_RAM_PTR

	// ---------------------------------------------------------------------------------------------------------------
	// Internal I/O

	u32 Board::IORead(u32 addr, Width w)
	{
		if (addr >= IO_DMASA0)
		{
			const u32 i = (addr - IO_DMASA0) / 4;
			return (i < m_dma_addr.size()) ? m_dma_addr[i] : 0;
		}
		u32 v = 0;
		for (u32 i = 0; i < static_cast<u32>(w); i++)
			v = (v << 8) | IORead8(addr + i);
		return v;
	}

	void Board::IOWrite(u32 addr, u32 value, Width w)
	{
		if (addr >= IO_BSD0 && addr < IO_BSD0 + 0x10 && w == Width::Word)
		{
			// Bit search module: position (from the MSB) of the first 0, the first 1, or the first change.
			u32 v = value;
			if (addr == IO_BSD0)
				v = ~value;
			else if (addr == IO_BSDC)
				v = (value & 0x80000000u) ? ~value : value;
			else if (addr != IO_BSD1)
				return;
			const u32 result = std::countl_zero(v);
			StoreBE32(&m_io[IO_BSD0 + 0xC], result);
			if (addr == IO_BSD1)
				StoreBE32(&m_io[IO_BSD1], value);
			return;
		}
		if (addr >= IO_DMASA0)
		{
			const u32 i = (addr - IO_DMASA0) / 4;
			if (i < m_dma_addr.size())
				m_dma_addr[i] = value;
			return;
		}
		const u32 n = static_cast<u32>(w);
		const bool dmac = addr + n > IO_DMACA0 && addr < IO_DMACR;
		const u32 dmac_ch = dmac ? (addr - IO_DMACA0) / 8 : 0;
		const bool was_enabled = dmac && (m_io[IO_DMACA0 + 8 * dmac_ch] & 0x80);
		for (u32 i = 0; i < n; i++)
			IOWrite8(addr + i, static_cast<u8>(value >> (8 * (n - 1 - i))));
		if (dmac && !was_enabled && (m_io[IO_DMACA0 + 8 * dmac_ch] & 0x80))
		{
			const u8* r = &m_io[IO_DMACA0 + 8 * dmac_ch];
			DVRP_DEVLOG("DVRP: DMAC{} start: A={:08x} B={:08x} DA={:08x} device {:02x}", dmac_ch, LoadBE32(r),
				LoadBE32(r + 4), m_dma_addr[dmac_ch * 2 + 1], ExtRegByte(0x010100B0 + 0x20 * dmac_ch));
		}
		// After the whole access: a word write to DMACA sets DENB in its first byte and DTC in the last ones.
		if (addr + n > IO_DMACA0 && addr < IO_DMACR + 4)
		{
			UpdateInterrupts();
			RunDmac();
		}
	}

	u8 Board::IORead8(u32 addr)
	{
		if (addr >= IO_TMRLR0 && addr < IO_TMRLR0 + 3 * 8)
		{
			const u32 ch = (addr - IO_TMRLR0) / 8;
			const u32 reg = (addr - IO_TMRLR0) % 8;
			if (reg == 2)
				return static_cast<u8>(m_timers[ch].count >> 8);
			if (reg == 3)
				return static_cast<u8>(m_timers[ch].count);
			if (reg == 6)
				return static_cast<u8>(m_timers[ch].control >> 8);
			if (reg == 7)
				return static_cast<u8>(m_timers[ch].control);
		}
		return m_io[addr];
	}

	void Board::IOWrite8(u32 addr, u8 value)
	{
		switch (addr)
		{
			case IO_EIRR: // writing 0 clears a request
				m_io[addr] &= value;
				UpdateInterrupts();
				return;
			case IO_ENIR:
			case IO_DICR:
				m_io[addr] = value;
				UpdateInterrupts();
				return;
			default:
				break;
		}

		if (addr >= IO_TMRLR0 && addr < IO_TMRLR0 + 3 * 8)
		{
			const u32 ch = (addr - IO_TMRLR0) / 8;
			const u32 reg = (addr - IO_TMRLR0) % 8;
			Timer& t = m_timers[ch];
			if (reg == 0)
				t.reload = static_cast<u16>((t.reload & 0x00FF) | (value << 8));
			else if (reg == 1)
				t.reload = static_cast<u16>((t.reload & 0xFF00) | value);
			else if (reg == 6)
				t.control = static_cast<u16>((t.control & 0x00FF) | ((value & 0x3F) << 8));
			else if (reg == 7)
			{
				// UF is cleared by writing 0, TRG reloads the counter.
				u16 c = static_cast<u16>((t.control & 0xFF00) | (value & ~(TMCSR_TRG | TMCSR_UF)));
				c |= (t.control & TMCSR_UF) & (value | ~TMCSR_UF);
				if (value & TMCSR_TRG)
				{
					t.count = t.reload;
					t.prescale = 0;
				}
				t.control = c;
				UpdateInterrupts();
			}
			return;
		}

		if (addr == IO_IBCR0 || addr == IO_IBCR0 + 0x20)
		{
			I2cControl((addr - IO_IBCR0) / 0x20, value);
			return;
		}
		if (addr == IO_IBSR0 || addr == IO_IBSR0 + 0x20)
			return; // read only

		if (addr >= IO_SSR0 && addr < IO_SSR0 + 3 * 8)
		{
			const u32 ch = (addr - IO_SSR0) / 8;
			const u32 reg = (addr - IO_SSR0) % 8;
			if (reg == 0) // SSR: only the interrupt enables are writable
			{
				m_io[addr] = static_cast<u8>((m_io[addr] & ~(SSR_TIE | SSR_RIE)) | (value & (SSR_TIE | SSR_RIE)));
				UpdateInterrupts();
				return;
			}
			if (reg == 1)
			{
				UartTx(ch, value);
				return;
			}
		}

		if (addr >= IO_ICR00 && addr <= IO_ICR47)
		{
			m_io[addr] = (value & 0x1F) | 0x10;
			UpdateInterrupts();
			return;
		}


		m_io[addr] = value;
	}

	// Commands the OSD sends all the time: 5107 (dvrioctl2_get_sircs) reads the codes of the remote control every
	// frame. They are logged when their arguments or reply change.
	static bool IsPolledCommand(u16 cmd)
	{
		return cmd == 0x5107;
	}

	// I2C interface, master mode only. There are no devices behind it: every byte is acknowledged and reads give 0.
	// The firmware of v1 sets the audio input with it (device 96h), without an acknowledge the command fails.
	// Needs proper testing: the devices and what they answer are unknown.
	void Board::I2cControl(u32 ch, u8 value)
	{
		I2c& i2c = m_i2c[ch];
		u8& ibcr = m_io[IO_IBCR0 + 0x20 * ch];
		u8& ibsr = m_io[IO_IBSR0 + 0x20 * ch];
		u8& idar = m_io[IO_IDAR0 + 0x20 * ch];
		const u8 old = ibcr;
		// INT and BER are cleared by writing 0, SCC (repeated start) reads as 0.
		ibcr = static_cast<u8>((value & ~(IBCR_SCC | IBCR_INT | IBCR_BER)) | (old & value & (IBCR_INT | IBCR_BER)));

		auto start = [&](bool repeated) {
			if (!repeated)
				i2c.log.clear();
			i2c.log += fmt::format(" {}{:02x}", repeated ? "Sr " : "S ", idar);
			ibsr = static_cast<u8>((ibsr & ~(IBSR_TRX | IBSR_LRB | IBSR_RSC)) | IBSR_BB | IBSR_ADT |
								   ((idar & 1) ? 0 : IBSR_TRX) | (repeated ? IBSR_RSC : 0));
			ibcr &= ~IBCR_INT;
			i2c.delay = I2C_BYTE_CYCLES;
		};

		if (!(old & IBCR_MSS) && (value & IBCR_MSS))
			start(false);
		else if ((old & IBCR_MSS) && (value & IBCR_MSS) && (value & IBCR_SCC))
			start(true);
		else if ((old & IBCR_MSS) && !(value & IBCR_MSS))
		{
			ibsr &= ~(IBSR_BB | IBSR_TRX | IBSR_ADT | IBSR_RSC | IBSR_LRB);
			ibcr &= ~IBCR_INT;
			i2c.delay = 0;
			// One key per device (the address byte of the first start).
			std::string note;
			if (LogIfChanged(fmt::format("i2c{}{}", ch, i2c.log.substr(0, 6)), i2c.log, &note))
				DVRP_DEVLOG("DVRP: I2C{}:{} P{}", ch, i2c.log, note);
		}
		else if ((old & IBCR_MSS) && (old & IBCR_INT) && !(value & IBCR_INT))
		{
			// next byte
			ibsr &= ~(IBSR_ADT | IBSR_RSC | IBSR_LRB);
			if (ibsr & IBSR_TRX)
				i2c.log += fmt::format(" {:02x}", idar);
			else
			{
				idar = 0;
				i2c.log += " <00";
			}
			i2c.delay = I2C_BYTE_CYCLES;
		}
		UpdateInterrupts();
	}

	bool Board::LogIfChanged(const std::string& key, const std::string& text, std::string* note)
	{
		Repeated& r = m_log_last[key];
		if (r.count > 0 && r.text == text)
		{
			r.count++;
			return false;
		}
		*note = (r.count > 1) ? fmt::format(" (the previous one {} times)", r.count) : std::string();
		r.text = text;
		r.count = 1;
		return true;
	}

	void Board::UartTx(u32 ch, u8 value)
	{
		std::string& line = m_uart_line[ch];
		if (value == '\n' || value == '\r' || line.size() >= 200)
		{
			if (!line.empty())
				DVRP_LOG("DVRP UART{}: {}", ch, line);
			line.clear();
			if (value == '\n' || value == '\r')
				return;
		}
		line.push_back(static_cast<char>(value));
	}

	// ---------------------------------------------------------------------------------------------------------------
	// Timers and interrupts

	void Board::StepTimers(s32 cycles)
	{
		bool changed = false;
		for (Timer& t : m_timers)
		{
			if (!(t.control & TMCSR_CNTE))
				continue;
			const u32 csl = (t.control >> 10) & 3;
			if (csl == 3)
				continue; // external clock
			// Needs proper testing: count clock assumed to be the CPU clock / 2 (CLKP) / 2, 8 or 32.
			static constexpr s32 dividers[3] = {4, 16, 64};
			t.prescale += cycles;
			while (t.prescale >= dividers[csl])
			{
				t.prescale -= dividers[csl];
				if (t.count == 0)
				{
					t.control |= TMCSR_UF;
					changed = true;
					if (t.control & TMCSR_RELD)
						t.count = t.reload;
					else
					{
						t.control &= ~TMCSR_CNTE;
						break;
					}
				}
				else
				{
					t.count--;
				}
			}
		}
		for (u32 ch = 0; ch < m_i2c.size(); ch++)
		{
			I2c& i2c = m_i2c[ch];
			if (i2c.delay > 0 && (i2c.delay -= cycles) <= 0)
			{
				i2c.delay = 0;
				m_io[IO_IBCR0 + 0x20 * ch] |= IBCR_INT;
				changed = true;
			}
		}
		if (changed)
			UpdateInterrupts();
	}

	void Board::UpdateInterrupts()
	{
		u32 best_level = 31;
		u32 best_vector = 0;
		auto request = [&](u32 vector) {
			const u32 level = m_io[IO_ICR00 + vector - 16] & 0x1F;
			if (level < best_level)
			{
				best_level = level;
				best_vector = vector;
			}
		};

		const u8 ext = m_io[IO_EIRR] & m_io[IO_ENIR];
		for (u32 i = 0; i < 8; i++)
			if (ext & (1u << i))
				request(VEC_EXTINT0 + i);
		for (u32 ch = 0; ch < 3; ch++)
		{
			const Timer& t = m_timers[ch];
			if ((t.control & TMCSR_UF) && (t.control & TMCSR_INTE))
				request(VEC_RELOAD0 + ch);
			const u8 ssr = m_io[IO_SSR0 + 8 * ch];
			if ((ssr & SSR_TDRE) && (ssr & SSR_TIE))
				request(VEC_UART_TX0 + ch);
			if ((ssr & SSR_RDRF) && (ssr & SSR_RIE))
				request(VEC_UART_RX0 + ch);
		}
		for (u32 ch = 0; ch < 5; ch++)
		{
			const u32 b = LoadBE32(&m_io[IO_DMACA0 + 8 * ch + 4]);
			const u32 dss = (b >> 16) & 7;
			if (dss == DSS_END ? (b & DMACB_EDIE) : (dss && (b & DMACB_ERIE)))
				request(VEC_DMAC0 + ch);
		}
		for (u32 ch = 0; ch < m_i2c.size(); ch++)
		{
			const u8 ibcr = m_io[IO_IBCR0 + 0x20 * ch];
			if (((ibcr & IBCR_INT) && (ibcr & IBCR_INTE)) || ((ibcr & IBCR_BER) && (ibcr & IBCR_BEIE)))
				request(VEC_I2C0 + ch);
		}
		if (m_io[IO_DICR] & 1)
			request(VEC_DELAYED);

		m_cpu.SetInterruptRequest(best_vector, best_level);
	}

	// ---------------------------------------------------------------------------------------------------------------
	// DMAC

	void Board::RunDmac()
	{
		bool changed = false;
		for (u32 ch = 0; ch < 5; ch++)
			changed |= RunDmacChannel(ch);
		if (changed)
		{
			UpdateInterrupts();
			UpdateAtaIrq();
		}
	}

	// Only what the firmware uses for the host data: channel 0 or 1 started by the DREQ pin (from the host ASIC),
	// fly-by between the memory at DMADA and the host FIFO. Every block of BLK units is moved when the FIFO has
	// it (IOP to DVRP) or at once (DVRP to IOP). Needs proper testing.
	bool Board::RunDmacChannel(u32 ch)
	{
		u8* const regs = &m_io[IO_DMACA0 + 8 * ch];
		u32 a = LoadBE32(regs);
		u32 b = LoadBE32(regs + 4);
		if (!(a & DMACA_DENB) || (a & DMACA_PAUS))
			return false;

		const u32 is = (a >> 24) & 0x1F;
		const u32 type = b >> 30; // 1: fly-by memory to I/O, 2: fly-by I/O to memory
		if (ch > 1 || (is != 0x0E && is != 0x0F) || (type != 1 && type != 2))
		{
			const u64 key = (static_cast<u64>(ch) << 32) | 0xD4AC0000u;
			if (m_unknown_seen[key]++ == 0)
				DVRP_LOG("DVRP: DMAC{} mode not emulated: A={:08x} B={:08x} SA={:08x} DA={:08x}", ch, a, b,
					m_dma_addr[ch * 2], m_dma_addr[ch * 2 + 1]);
			return false;
		}

		// The host ASIC connects the DREQ of the channel to a device, low bits of its register at 0x010100B0 (ch 0)
		// or 0x010100D0 (ch 1): 0 the host interface, 2 the HDD. Others aren't known.
		const u32 device = ExtRegByte(0x010100B0 + 0x20 * ch) & 0x0F;
		if (device != 0 && device != 2)
		{
			const u64 key = (static_cast<u64>(ch) << 32) | 0xD4AD0000u | device;
			if (m_unknown_seen[key]++ == 0)
				DVRP_LOG("DVRP: DMAC{} with device {} not emulated", ch, device);
			return false;
		}

		const u32 unit = 1u << ((b >> 26) & 3); // WS: byte, half-word, word
		const u32 blk = ((a >> 16) & 0xF) ? ((a >> 16) & 0xF) : 16;
		const u32 block_bytes = blk * unit;
		const s32 step = static_cast<s32>(b & 0xFF) * ((b & DMACB_DADM) ? -1 : 1);
		u32& mem = m_dma_addr[ch * 2 + 1];
		u32 dtc = (a & 0xFFFF) ? (a & 0xFFFF) : 0x10000;
		std::deque<u8>& fifo = (type == 2) ? m_host.to_fr : m_host.to_iop;

		bool moved = false;
		std::vector<u8> block(block_bytes);
		while (dtc > 0)
		{
			// The data keeps its byte order: a string from the IOP reads the same on the DVRP.
			if (type == 2)
			{
				if (device == 2)
				{
					if (m_ata.DmaAvailable() < block_bytes)
						break;
					m_ata.DmaRead(block.data(), block_bytes);
				}
				else
				{
					if (fifo.size() < block_bytes)
						break;
					std::copy(fifo.begin(), fifo.begin() + block_bytes, block.begin());
					fifo.erase(fifo.begin(), fifo.begin() + block_bytes);
				}
			}
			else if (device == 2 ? (m_ata.DmaSpace() < block_bytes) : (fifo.size() >= m_host.iop_wants))
			{
				break;
			}

			u32 pos = 0;
			for (u32 i = 0; i < blk; i++)
			{
				for (u32 j = 0; j < unit; j++, pos++)
				{
					if (type == 2)
						Write8(mem + j, block[pos]);
					else
						block[pos] = Read8(mem + j);
				}
				mem += step;
			}

			if (type == 1)
			{
				if (device == 2)
					m_ata.DmaWrite(block.data(), block_bytes);
				else
					fifo.insert(fifo.end(), block.begin(), block.end());
			}
			dtc--;
			moved = true;
		}
		if (!moved)
			return false;

		a = (a & 0xFFFF0000u) | (dtc & 0xFFFF);
		if (dtc == 0)
		{
			DVRP_DEVLOG("DVRP: DMAC{} done, {} {} {:08x}", ch, (device == 2) ? "HDD" : "IOP", (type == 2) ? "to" : "from", mem);
			a &= ~DMACA_DENB;
			b = (b & ~(7u << 16)) | (DSS_END << 16);
		}
		StoreBE32(regs, a);
		StoreBE32(regs + 4, b);
		return true;
	}

	void Board::HostDmaWrite(const u8* data, u32 size)
	{
		{
			std::string text;
			for (u32 i = 0; i < size && i < 48; i++)
				text += (data[i] >= 0x20 && data[i] < 0x7F) ? static_cast<char>(data[i]) : '.';
			DVRP_DEVLOG("DVRP: DMA from the IOP, {} bytes: {}", size, text);
		}
		m_host.to_fr.insert(m_host.to_fr.end(), data, data + size);
		RunDmac();
		m_host.sync &= ~2;
	}

	void Board::HostDmaReadBegin(u32 size)
	{
		m_host.iop_wants = size;
		RunDmac();
	}

	void Board::HostDmaReadEnd(u8* data, u32 size)
	{
		RunDmac();
		m_host.iop_wants = 0;
		std::deque<u8>& fifo = m_host.to_iop;
		const u32 n = std::min<u32>(size, static_cast<u32>(fifo.size()));
		std::copy(fifo.begin(), fifo.begin() + n, data);
		fifo.erase(fifo.begin(), fifo.begin() + n);
		{
			std::string hex;
			for (u32 i = 0; i < n && i < 32; i++)
				hex += fmt::format("{:02x}{}", data[i], (i % 4 == 3) ? " " : "");
			DVRP_DEVLOG("DVRP: DMA to the IOP, {} bytes: {}", n, hex);
		}
		if (n < size)
		{
			DVRP_LOG("DVRP: DMA read of {} bytes, only {} available", size, n);
			std::memset(data + n, 0, size - n);
		}
		m_host.sync &= ~2;
	}

	// ---------------------------------------------------------------------------------------------------------------
	// External bus

	u32 Board::ExtRead(u32 addr, Width w)
	{
		if (u32 v; HostAsicRead(addr, w, &v))
			return v;
		if (addr - FLASH_BASE < FLASH_SIZE)
		{
			const u32 off = addr - FLASH_BASE;
			if (w == Width::Word)
				return (static_cast<u32>(FlashRead(off)) << 16) | FlashRead(off + 2);
			const u16 v = FlashRead(off & ~1u);
			return (w == Width::Byte) ? ((off & 1) ? (v & 0xFF) : (v >> 8)) : v;
		}
		u32 v = 0;
		for (u32 i = 0; i < static_cast<u32>(w); i++)
		{
			const auto it = m_ext_regs.find(addr + i);
			v = (v << 8) | ((it != m_ext_regs.end()) ? it->second : 0);
		}
		// Needs proper testing: guesses that let the firmware go on. Bits that the firmware sets and then waits for to
		// clear are done at once, status bits it waits for are set.
		struct Guess
		{
			u32 addr;
			u32 clear;
			u32 set;
		};
		static constexpr Guess guesses[] = {
			{0x010100A0, 0x00, 0x80}, // CS1 ASIC ready
			{0x01010029, 0x80, 0x00}, // reset (low byte of the halfword at 0x28)
			{0x01010210, 0x03, 0x00}, // FIFO flushes
			{0x01010240, 0x03, 0x00},
			{0x01010340, 0x03, 0x00},
		};
		for (u32 i = 0; i < static_cast<u32>(w); i++)
		{
			for (const Guess& g : guesses)
			{
				if (g.addr != addr + i)
					continue;
				const u32 shift = 8 * (static_cast<u32>(w) - 1 - i);
				v = (v & ~(g.clear << shift)) | (g.set << shift);
			}
		}
		LogUnknown("read", addr, v, w);
		return v;
	}

	void Board::ExtWrite(u32 addr, u32 value, Width w)
	{
		if (HostAsicWrite(addr, value, w))
			return;
		if (addr - FLASH_BASE < FLASH_SIZE)
		{
			const u32 off = addr - FLASH_BASE;
			if (w == Width::Word)
			{
				FlashWrite(off, static_cast<u16>(value >> 16));
				FlashWrite(off + 2, static_cast<u16>(value));
			}
			else
				FlashWrite(off & ~1u, static_cast<u16>(value));
			return;
		}
		const u32 n = static_cast<u32>(w);
		for (u32 i = 0; i < n; i++)
			m_ext_regs[addr + i] = static_cast<u8>(value >> (8 * (n - 1 - i)));
		LogUnknown("write", addr, value, w);
	}

	// ---------------------------------------------------------------------------------------------------------------
	// Host interface

	static constexpr u32 HOST_ASIC = 0x01010000;
	static constexpr u32 HOST_FIFO_SIZE = 64;

	enum : u32
	{
		HOST_INTR = 0x00, // FR: interrupt bits to the IOP (bit 1 command ack, bit 2 completion, bit 3 DMA ack)
		HOST_CMD = 0x10,
		HOST_ARG = 0x14,
		HOST_ARG_LEVEL = 0x18,
		HOST_CAUSE = 0x20,
		HOST_RET = 0x24,
		HOST_RET_CTRL = 0x28,
		HOST_STATUS = 0x30, // 4 status words, the IOP polls 0x230 for the running tasks
		HOST_ASIC_READY = 0xA0,
		HOST_ASIC_STAT = 0xA4,
		HOST_ASIC_MASK = 0xA8,
		HOST_ATA = 0x140, // ATA task file, 4 bytes per register, 0x160 alternate status / device control
		HOST_ATA_END = 0x164,
		HOST_ATA_RESET = 0x178, // bit 7: reset of the drive (needs proper testing), bit 1: DMA direction
		HOST_ASIC_ATA_IRQ = 0x10, // bits of HOST_ASIC_STAT
		HOST_ASIC_ATA_DMARQ = 0x20, // the firmware starts the DMAC after it (needs proper testing)
	};

	u8 Board::ExtRegByte(u32 addr) const
	{
		const auto it = m_ext_regs.find(addr);
		return (it != m_ext_regs.end()) ? it->second : 0;
	}

	void Board::UpdateAtaIrq()
	{
		const bool irq = m_ata.Irq();
		const bool dmarq = m_ata.DmaRequest();
		if ((irq && !m_ata_irq) || (dmarq && !m_ata_dmarq))
		{
			m_host.asic_stat |= (irq && !m_ata_irq ? HOST_ASIC_ATA_IRQ : 0) | (dmarq && !m_ata_dmarq ? HOST_ASIC_ATA_DMARQ : 0);
			UpdateAsicIrq();
		}
		m_ata_irq = irq;
		m_ata_dmarq = dmarq;
	}

	bool Board::HostAsicRead(u32 addr, Width w, u32* value)
	{
		if (addr - HOST_ASIC >= 0x200)
			return false;
		const u32 off = addr - HOST_ASIC;
		if (off >= HOST_ATA && off < HOST_ATA_END && (w != Width::Byte || (off & 3) == 1))
		{
			const u16 v = m_ata.Read((off - HOST_ATA) / 4);
			UpdateAtaIrq();
			*value = (w == Width::Word) ? (static_cast<u32>(v) << 16) : (w == Width::Byte) ? (v & 0xFF) : v;
			return true;
		}
		Host& h = m_host;
		u32 v;
		switch (off)
		{
			case HOST_INTR: v = h.intr_stat; break;
			case HOST_CMD: v = h.cmd; break;
			case HOST_ARG:
				v = 0;
				if (!h.args.empty())
				{
					v = h.args.front();
					h.args.pop_front();
				}
				break;
			case HOST_ARG_LEVEL:
			{
				const u32 n = static_cast<u32>(h.args.size());
				v = ((n & 0x3F) << 2) | (n >= HOST_FIFO_SIZE ? 1 : 0);
				break;
			}
			case HOST_RET_CTRL:
				// Bit 1: the IOP can take a reply: it has acknowledged the interrupt of the last one and read its words.
				// pvrdrv acknowledges in the interrupt handler but reads the words later in the waiting thread, so
				// with the interrupt bits alone a completion was queued behind the unread words of the ack, the ack
				// took all of them and the completion found none ("Complete parameter error"). Needs proper testing.
				v = ((h.intr_stat & 0x1E) || !h.ret.empty()) ? 0 : 0x0002;
				break;
			case HOST_STATUS:
			case HOST_STATUS + 4:
			case HOST_STATUS + 8:
			case HOST_STATUS + 12:
				v = h.status[(off - HOST_STATUS) / 4];
				break;
			case HOST_ASIC_READY:
				*value = 0x80;
				return true;
			case HOST_ASIC_STAT: *value = h.asic_stat; return true;
			case HOST_ASIC_MASK: *value = h.asic_mask; return true;
			default:
				return false;
		}
		// The command registers are 16 bit, at the start of a word.
		*value = (w == Width::Word) ? (v << 16) : (w == Width::Byte) ? (v >> 8) : v;
		return true;
	}

	bool Board::HostAsicWrite(u32 addr, u32 value, Width w)
	{
		if (addr - HOST_ASIC >= 0x200)
			return false;
		const u32 off = addr - HOST_ASIC;
		if (off >= HOST_ATA && off < HOST_ATA_END && (w != Width::Byte || (off & 3) == 1))
		{
			m_ata.Write((off - HOST_ATA) / 4, static_cast<u16>((w == Width::Word) ? (value >> 16) : value));
			RunDmac();
			UpdateAtaIrq();
			return true;
		}
		if (off == HOST_ATA_RESET && w == Width::Byte && (value & 0x80))
		{
			m_ata.Reset();
			UpdateAtaIrq();
			return false; // also kept as a plain register
		}
		Host& h = m_host;
		const u16 v16 = static_cast<u16>((w == Width::Word) ? (value >> 16) : value);
		switch (off)
		{
			case HOST_INTR:
				if (v16 & 0x1E)
				{
					std::string data;
					for (const u16 r : h.ret)
						data += fmt::format(" {:04x}", r);
					std::string note;
					if (!IsPolledCommand(h.cause) || LogIfChanged(fmt::format("ret{:04x}", h.cause), data, &note))
						DVRP_DEVLOG("DVRP: {} {:04x}:{}{}", (v16 & 4) ? "done" : (v16 & 2) ? "ack" : (v16 & 8) ? "DMA ack" : "DMA end",
							h.cause, data, note);
				}
				h.intr_stat |= v16;
				UpdateHostIrq();
				return true;
			case HOST_CAUSE:
				h.cause = v16;
				return true;
			case HOST_RET:
				if (h.ret.size() < HOST_FIFO_SIZE)
					h.ret.push_back(v16);
				return true;
			case HOST_RET_CTRL:
				if (v16 & 0x80)
					h.ret.clear();
				return true;
			case HOST_STATUS:
			case HOST_STATUS + 4:
			case HOST_STATUS + 8:
			case HOST_STATUS + 12:
				// 0x230 bit 1 (ready for a command) is cleared and set again for every command, it isn't logged.
				if ((h.status[(off - HOST_STATUS) / 4] ^ v16) & ((off == HOST_STATUS) ? ~2u : ~0u))
					DVRP_LOG("DVRP: status {:x} = {:04x}", 0x230 + off - HOST_STATUS, v16);
				h.status[(off - HOST_STATUS) / 4] = v16;
				return true;
			case HOST_ASIC_STAT:
				if (w != Width::Word)
					return false;
				h.asic_stat &= value; // writing 0 clears
				UpdateAsicIrq();
				return true;
			case HOST_ASIC_MASK:
				if (w != Width::Word)
					return false;
				h.asic_mask = value;
				UpdateAsicIrq();
				return true;
			default:
				return false;
		}
	}

	void Board::UpdateAsicIrq()
	{
		// The ASIC drives external interrupt 1 of the MB91301 (level).
		if (m_host.asic_stat & m_host.asic_mask)
		{
			if (!(m_io[IO_EIRR] & 2))
			{
				m_io[IO_EIRR] |= 2;
				UpdateInterrupts();
			}
		}
	}

	void Board::UpdateHostIrq()
	{
		const bool irq = (m_host.intr_stat & m_host.intr_mask) != 0;
		if (irq != m_host.irq)
		{
			m_host.irq = irq;
			if (host_irq)
				host_irq(host_opaque, irq);
		}
	}

	u16 Board::HostRead(u32 offset)
	{
		Host& h = m_host;
		switch (offset)
		{
			case 0x004: return h.dma_dir;
			case 0x008: return h.reset;
			case 0x100: return h.sync;
			case 0x108: return h.dma_blocks;
			case 0x10C: return h.dma_width;
			case 0x120:
			case 0x122:
			{
				m_host.iop_wants = 2;
				RunDmac();
				m_host.iop_wants = 0;
				u16 v = 0;
				for (u32 i = 0; i < 2 && !h.to_iop.empty(); i++)
				{
					v |= static_cast<u16>(h.to_iop.front() << (8 * i));
					h.to_iop.pop_front();
				}
				return v;
			}
			case 0x200: return h.intr_stat;
			case 0x208: return h.intr_mask;
			case 0x210: return h.cmd;
			case 0x218: return 0;
			case 0x220: return h.cause;
			case 0x224:
			{
				u16 v = 0;
				if (!h.ret.empty())
				{
					v = h.ret.front();
					h.ret.pop_front();
				}
				return v;
			}
			case 0x228: return static_cast<u16>(h.ret.size() << 2);
			case 0x230:
			case 0x234:
			case 0x238:
			case 0x23C:
				return h.status[(offset - 0x230) / 4];
			default:
				DVRP_LOG("DVRP: host read {:x} (not emulated)", offset);
				return 0;
		}
	}

	void Board::HostWrite(u32 offset, u16 value)
	{
		Host& h = m_host;
		switch (offset)
		{
			case 0x004: // DMA direction
				h.dma_dir = static_cast<u8>(value);
				return;
			case 0x008: // bit 0 cleared and set again resets the DVRP (needs proper testing, not emulated)
				h.reset = value;
				return;
			case 0x100:
				// Bit 0: switch to the direction in 0x004, done at once. Bit 1: a DMA starts, cleared when it ends.
				h.sync = static_cast<u16>(value & ~1u);
				return;
			case 0x108:
				h.dma_blocks = value;
				return;
			case 0x10C:
				h.dma_width = value;
				return;
			case 0x120: // the rest of a transfer that isn't a whole block, low half first
				h.pio_low = value;
				return;
			case 0x122:
			{
				const u8 bytes[4] = {static_cast<u8>(h.pio_low), static_cast<u8>(h.pio_low >> 8),
					static_cast<u8>(value), static_cast<u8>(value >> 8)};
				h.to_fr.insert(h.to_fr.end(), bytes, bytes + 4);
				RunDmac();
				return;
			}
			case 0x204: // acknowledge
				h.intr_stat &= ~value;
				UpdateHostIrq();
				return;
			case 0x208:
				h.intr_mask = value;
				UpdateHostIrq();
				return;
			case 0x210:
			{
				std::string args;
				for (const u16 a : h.args)
					args += fmt::format(" {:04x}", a);
				std::string note;
				if (!IsPolledCommand(value) || LogIfChanged(fmt::format("cmd{:04x}", value), args, &note))
					DVRP_DEVLOG("DVRP: command {:04x}:{}{}", value, args, note);
				h.cmd = value;
				h.asic_stat |= 1;
				UpdateAsicIrq();
				return;
			}
			case 0x214:
				if (h.args.size() < HOST_FIFO_SIZE)
					h.args.push_back(value);
				return;
			case 0x218: // bit 7 empties the argument FIFO, written before each command (needs proper testing)
				if (value & 0x80)
					h.args.clear();
				return;
			default:
				DVRP_LOG("DVRP: host write {:x} = {:04x} (not emulated)", offset, value);
				return;
		}
	}

	// Flash: commands take effect at once, so the status polling sees the final data (DQ7 matches) immediately.
	u16 Board::FlashRead(u32 offset)
	{
		if (m_flash_autoselect)
		{
			switch ((offset >> 1) & 0xFF)
			{
				case 0x00: return 0x0004; // Fujitsu
				case 0x01: return 0x22F9; // MBM29DL323BE-like bottom boot device (assumed)
				case 0x02: return 0x0000; // sector not protected
				default: return 0x0000;
			}
		}
		return LoadBE16(&m_flash[offset]);
	}

	void Board::FlashWrite(u32 offset, u16 value)
	{
		const u32 cmd_addr = (offset >> 1) & 0x7FF;
		const u8 data = static_cast<u8>(value);

		if (m_flash_program)
		{
			// Programming can only clear bits.
			const u16 old = LoadBE16(&m_flash[offset]);
			StoreBE16(&m_flash[offset], old & value);
			m_flash_program = false;
			m_flash_cycle = 0;
			return;
		}
		if (data == 0xF0)
		{
			m_flash_cycle = 0;
			m_flash_autoselect = false;
			m_flash_erase_setup = false;
			return;
		}
		switch (m_flash_cycle)
		{
			case 0:
			case 3:
				m_flash_cycle = (cmd_addr == 0x555 && data == 0xAA) ? m_flash_cycle + 1 : 0;
				return;
			case 1:
			case 4:
				m_flash_cycle = (cmd_addr == 0x2AA && data == 0x55) ? m_flash_cycle + 1 : 0;
				return;
			case 2:
				m_flash_cycle = 0;
				if (cmd_addr != 0x555)
					return;
				if (data == 0x90)
					m_flash_autoselect = true;
				else if (data == 0xA0)
					m_flash_program = true;
				else if (data == 0x80)
				{
					m_flash_erase_setup = true;
					m_flash_cycle = 3;
				}
				return;
			case 5:
				m_flash_cycle = 0;
				if (!m_flash_erase_setup)
					return;
				m_flash_erase_setup = false;
				if (data == 0x10 && cmd_addr == 0x555)
				{
					std::memset(m_flash.get(), 0xFF, FLASH_SIZE);
					DVRP_LOG("DVRP: flash chip erase");
				}
				else if (data == 0x30)
				{
					const u32 start = (offset < 0x10000) ? (offset & ~0x1FFFu) : (offset & ~0xFFFFu);
					const u32 size = (offset < 0x10000) ? 0x2000 : 0x10000;
					std::memset(&m_flash[start], 0xFF, size);
					DVRP_LOG("DVRP: flash sector erase {:#x}+{:#x}", FLASH_BASE + start, size);
					// More sectors may follow in the same command.
					m_flash_cycle = 5;
					m_flash_erase_setup = true;
				}
				return;
			default:
				m_flash_cycle = 0;
				return;
		}
	}

	void Board::LogUnknown(const char* what, u32 addr, u32 value, Width w)
	{
		if (!log_unknown)
			return;
		const u64 key = (static_cast<u64>(addr) << 1) | (what[0] == 'w');
		u32& count = m_unknown_seen[key];
		count++;
		if (count <= 3 && m_unknown_reports < 2000)
		{
			m_unknown_reports++;
			DVRP_LOG("DVRP: unknown {} {} {:08x} = {:x} (pc {:08x})", static_cast<int>(w) * 8, what, addr, value, m_cpu.GetPC());
		}
	}
} // namespace DVRP
