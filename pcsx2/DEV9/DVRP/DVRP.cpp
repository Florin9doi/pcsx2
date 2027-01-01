// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "DVRP.h"
#include "DVRPBoard.h"

#include "DEV9/ATA/ATA.h"
#include "DEV9/DEV9.h"
#include "IopDma.h"
#include "Config.h"
#include "R3000A.h"
#include "ps2/BiosTools.h"

#include "common/Console.h"
#include "common/FileSystem.h"
#include "common/Path.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <unordered_map>

namespace DVRP
{
	static constexpr int DVRP_INTR_INTRQ = 1 << 9;

	// Needs proper testing: the MB91301 is assumed to run at 66 MHz, the IOP at 36.864 MHz.
	static constexpr u32 FR_CYCLES_PER_IOP_CYCLE_X16 = 29;

	static std::unique_ptr<Board> s_board;
	static u32 s_last_iop_cycle = 0;
	static u32 s_cycle_frac = 0;

	// A DMA read of the IOP that waits for the firmware to supply the data (see Board::HostDmaReadBegin).
	static u8* s_read_data = nullptr;
	static u32 s_read_size = 0;
	static u32 s_read_start = 0;
	// Needs proper testing: how long the SPEED chip waits is not known. The drivers time out after 10 s or more.
	static constexpr u32 READ_TIMEOUT_IOP_CYCLES = 36'864'000; // 1 s

	static void HostIrq(void* opaque, bool asserted)
	{
		if (asserted)
			_DEV9irq(DVRP_INTR_INTRQ, 1);
		else
			dev9.irqcause &= ~DVRP_INTR_INTRQ;
	}

	// The HDD of the DVRP is the drive of DEV9's ATA.
	static ATA* SharedDrive()
	{
		return (EmuConfig.DEV9.HddEnable && dev9.ata) ? dev9.ata : nullptr;
	}

	// The drives of the PSX are larger than 40 GB: LBA28 reports the PS2 area (40 GB, DEV9's ATA caps it), LBA48 the
	// whole drive, with the partitions of the DVRP above the PS2 area. An image larger than 40 GiB is the whole drive
	// (e.g. a VHD extended to 120 GiB), the DVRP reads and writes all of it.
	// A 40 GiB image (a dump of the PS2 area only) gets a drive of 2^28 sectors, the sectors past its end are kept in
	// memory only (zeros until written). Needs proper testing: 2^28 assumed, the partitions of the v2 dump end just below.
	static constexpr u64 PS2_AREA_IMAGE_SECTORS = 40ull << 21;
	static constexpr u64 DUMP_DRIVE_SECTORS = 1ull << 28;

	static u64 DriveSectors(const ATA* ata)
	{
		const u64 image = ata->GetImageSectors();
		return (image > PS2_AREA_IMAGE_SECTORS) ? image : DUMP_DRIVE_SECTORS;
	}
	static std::unordered_map<u64, std::array<u8, 512>> s_beyond_image;
	static bool s_beyond_warned = false;

	static bool DiskRead(void*, u64 lba, u32 count, u8* buffer)
	{
		ATA* const ata = SharedDrive();
		if (!ata)
			return false;
		const u64 image = ata->GetImageSectors();
		const u32 in_image = (lba < image) ? static_cast<u32>(std::min<u64>(count, image - lba)) : 0;
		if (in_image && !ata->SharedReadSectors(lba, in_image, buffer))
			return false;
		for (u32 i = in_image; i < count; i++)
		{
			const auto it = s_beyond_image.find(lba + i);
			if (it != s_beyond_image.end())
				std::memcpy(buffer + i * 512, it->second.data(), 512);
			else
				std::memset(buffer + i * 512, 0, 512);
		}
		return true;
	}

	static bool DiskWrite(void*, u64 lba, u32 count, const u8* buffer)
	{
		ATA* const ata = SharedDrive();
		if (!ata)
			return false;
		const u64 image = ata->GetImageSectors();
		const u32 in_image = (lba < image) ? static_cast<u32>(std::min<u64>(count, image - lba)) : 0;
		if (in_image && !ata->SharedWriteSectors(lba, in_image, buffer))
			return false;
		if (in_image < count && !s_beyond_warned)
		{
			s_beyond_warned = true;
			Console.Warning("DVRP: write past the end of the HDD image (sector %llu), it is kept until shutdown only.",
				static_cast<unsigned long long>(lba + in_image));
		}
		for (u32 i = in_image; i < count; i++)
			std::memcpy(s_beyond_image[lba + i].data(), buffer + i * 512, 512);
		return true;
	}

	static const u8* DiskIdentify(void*)
	{
		static u8 data[512];
		std::memcpy(data, dev9.ata->GetIdentifyData(), sizeof(data));
		const u64 sectors = DriveSectors(dev9.ata);
		auto word = [](int i) { return static_cast<u16>(data[i * 2] | (data[i * 2 + 1] << 8)); };
		auto set_word = [](int i, u16 v) {
			data[i * 2] = static_cast<u8>(v);
			data[i * 2 + 1] = static_cast<u8>(v >> 8);
		};
		set_word(83, static_cast<u16>(word(83) | (1 << 10)));
		set_word(86, static_cast<u16>(word(86) | (1 << 10)));
		for (int i = 0; i < 4; i++)
			set_word(100 + i, static_cast<u16>(sectors >> (16 * i)));
		u8 sum = 0xA5;
		for (int i = 0; i < 510; i++)
			sum += data[i];
		data[510] = 0xA5;
		data[511] = static_cast<u8>(-sum);
		return data;
	}

	static const u8* DiskSceIdentify(void*)
	{
		return dev9.ata->GetSceSecurityData();
	}

	void Open()
	{
		Close();
		if (!BiosIsPSX)
			return;

		// The firmware is named like the BIOS: <bios>.dvrp (a .udm or .star file), or set in [Security] DvrpFirmwareFile.
		std::string path;
		const FileSystem::ManagedCFilePtr fp = OpenBiosFileSetting(EmuConfig.Security.DvrpFirmwareFile, "dvrp", &path);
		if (!fp)
		{
			Console.Warning("DVRP: no firmware (.dvrp next to the BIOS or DvrpFirmwareFile), the DVRP is not emulated.");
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
		if (SharedDrive())
		{
			Ata::Disk& disk = board->GetAta().disk;
			disk.read = &DiskRead;
			disk.write = &DiskWrite;
			disk.identify = &DiskIdentify;
			disk.sce_identify = &DiskSceIdentify;
			board->GetAta().Reset();
		}
		else
		{
			Console.Warning("DVRP: no HDD, the DVRP will not find its partitions.");
		}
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
		s_read_data = nullptr;
		s_read_size = 0;
		s_board.reset();
		s_beyond_image.clear();
		s_beyond_warned = false;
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

		if (s_read_data)
		{
			const bool timeout = (psxRegs.cycle - s_read_start) >= READ_TIMEOUT_IOP_CYCLES;
			if (s_board->HostDmaReadReady() || timeout)
			{
				if (timeout)
					Console.Error("DVRP: the firmware didn't supply the %u bytes the IOP is reading.", s_read_size);
				s_board->HostDmaReadEnd(s_read_data, s_read_size);
				s_read_data = nullptr;
				psxDMA8Interrupt();
			}
		}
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

	bool DmaRead(u8* data, u32 size)
	{
		Async();
		s_board->HostDmaReadBegin(size);
		if (s_board->HostDmaReadReady())
		{
			s_board->HostDmaReadEnd(data, size);
			return true;
		}
		s_read_data = data;
		s_read_size = size;
		s_read_start = psxRegs.cycle;
		return false;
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
