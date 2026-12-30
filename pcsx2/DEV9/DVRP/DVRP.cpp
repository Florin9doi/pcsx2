// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "DVRP.h"
#include "DVRPBoard.h"

#include "DEV9/DEV9.h"
#include "R3000A.h"
#include "ps2/BiosTools.h"

#include "common/Console.h"
#include "common/FileSystem.h"
#include "common/Path.h"

#include <memory>

namespace DVRP
{
	static constexpr int DVRP_INTR_INTRQ = 1 << 9;

	// Needs proper testing: the MB91301 is assumed to run at 66 MHz, the IOP at 36.864 MHz.
	static constexpr u32 FR_CYCLES_PER_IOP_CYCLE_X16 = 29;

	static std::unique_ptr<Board> s_board;
	static u32 s_last_iop_cycle = 0;
	static u32 s_cycle_frac = 0;

	static void HostIrq(void* opaque, bool asserted)
	{
		if (asserted)
			_DEV9irq(DVRP_INTR_INTRQ, 1);
		else
			dev9.irqcause &= ~DVRP_INTR_INTRQ;
	}

	void Open()
	{
		Close();
		if (!BiosIsPSX)
			return;

		// The firmware is named like the BIOS: <bios>.dvrp (a .udm or .star file).
		std::string path;
		const FileSystem::ManagedCFilePtr fp = OpenBiosCompanionFile("dvrp", &path);
		if (!fp)
		{
			Console.Warning("DVRP: no firmware next to the BIOS (.dvrp), the DVRP is not emulated.");
			return;
		}
		const std::optional<std::vector<u8>> data = FileSystem::ReadBinaryFile(fp.get());
		if (!data.has_value())
		{
			Console.Error("DVRP: can't read the firmware '%s'.", path.c_str());
			return;
		}

		auto board = std::make_unique<Board>();
		std::string error;
		if (!board->LoadFirmware(*data, &error))
		{
			Console.Error("DVRP: '%s': %s.", path.c_str(), error.c_str());
			return;
		}
		board->host_irq = &HostIrq;
		board->log_unknown = false;
#ifdef PCSX2_DEVBUILD
		board->log_unknown = true;
#endif
		s_board = std::move(board);
		s_last_iop_cycle = psxRegs.cycle;
		s_cycle_frac = 0;
		Console.WriteLn("DVRP: firmware '%s' loaded.", Path::GetFileName(path).data());
	}

	void Close()
	{
		s_board.reset();
	}

	bool IsActive()
	{
		return static_cast<bool>(s_board);
	}

	void Async()
	{
		if (!s_board)
			return;
		const u32 delta = psxRegs.cycle - s_last_iop_cycle;
		s_last_iop_cycle = psxRegs.cycle;
		const u64 total = static_cast<u64>(delta) * FR_CYCLES_PER_IOP_CYCLE_X16 + s_cycle_frac;
		s_cycle_frac = static_cast<u32>(total & 15);
		u64 cycles = total >> 4;
		// After a long pause (loading a state), don't try to catch up.
		if (cycles > 10'000'000)
			cycles = 10'000'000;
		s_board->Run(static_cast<s32>(cycles));
	}

	bool OwnsDma(u16 dma_ctrl)
	{
		// Needs proper testing: ps2sdk's dev9 sets bit 4 (or 5) for the DVRP, but only with a SPEED revision of 17
		// or later, so the DMA bit of the DVRP (0x10004100 bit 1) is checked as well.
		return s_board && ((dma_ctrl & 0x30) || s_board->HostDmaActive());
	}

	void DmaWrite(const u8* data, u32 size)
	{
		Async();
		s_board->HostDmaWrite(data, size);
	}

	void DmaRead(u8* data, u32 size)
	{
		Async();
		s_board->HostDmaRead(data, size);
	}

	u32 Read(u32 addr, int width)
	{
		if (!s_board)
			return 0;
		const u32 off = addr - HOST_REGBASE;
		// The registers are 16 bit wide, 32 bit apart.
		const u16 v = s_board->HostRead(off & ~1u);
		if (width == 8)
			return (off & 1) ? (v >> 8) : (v & 0xFF);
		return v;
	}

	void Write(u32 addr, u32 value, int width)
	{
		if (!s_board)
			return;
		const u32 off = addr - HOST_REGBASE;
		s_board->HostWrite(off & ~1u, static_cast<u16>(value));
	}
} // namespace DVRP
