// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Types.h"

#include <vector>

// The HDD as the DVRP firmware sees it: an ATA device behind the host ASIC (FR 0x01010140, 4 bytes per register).
// The drive is the one the IOP uses (DEV9 ATA), reached through Disk. Only the commands of a plain ATA disk.
namespace DVRP
{
	class Ata
	{
	public:
		struct Disk
		{
			bool (*read)(void* opaque, u64 lba, u32 count, u8* buffer) = nullptr;
			bool (*write)(void* opaque, u64 lba, u32 count, const u8* buffer) = nullptr;
			// IDENTIFY DEVICE and SCE IDENTIFY DRIVE data, 512 bytes each. No drive if identify is null.
			const u8* (*identify)(void* opaque) = nullptr;
			const u8* (*sce_identify)(void* opaque) = nullptr;
			void* opaque = nullptr;
		};

		enum Reg : u32
		{
			REG_DATA,
			REG_ERROR, // features when written
			REG_NSECTOR,
			REG_LBA_LOW,
			REG_LBA_MID,
			REG_LBA_HIGH,
			REG_DEVICE,
			REG_STATUS, // command when written
			REG_ALT_STATUS, // device control when written
			REG_COUNT
		};

		Disk disk;

		void Reset();
		u16 Read(u32 reg);
		void Write(u32 reg, u16 value);
		// INTRQ: set at the end of a command, cleared by reading the status.
		bool Irq() const { return m_irq && !(m_control & CTL_NIEN); }

		// DMARQ: a DMA command waits for its data transfer.
		bool DmaRequest() const { return m_transfer == Transfer::DmaIn || m_transfer == Transfer::DmaOut; }

		// Data of a DMA command, in the order of the bytes on the disk.
		u32 DmaAvailable() const;
		void DmaRead(u8* data, u32 size);
		u32 DmaSpace() const;
		void DmaWrite(const u8* data, u32 size);

	private:
		enum : u8
		{
			STAT_ERR = 0x01,
			STAT_DRQ = 0x08,
			STAT_DSC = 0x10,
			STAT_DRDY = 0x40,
			STAT_BSY = 0x80,
			ERR_ABRT = 0x04,
			ERR_IDNF = 0x10,
			CTL_NIEN = 0x02,
			CTL_SRST = 0x04,
			CTL_HOB = 0x80,
		};

		enum class Transfer
		{
			None,
			PioIn, // device to DVRP
			PioOut,
			DmaIn,
			DmaOut,
		};

		bool HasDrive() const { return disk.identify != nullptr; }
		bool SlaveSelected() const { return (m_device & 0x10) != 0; }
		u64 MaxSectors() const;
		u64 GetLba(bool lba48) const;
		u32 GetCount(bool lba48) const;
		void SetLba(u64 lba, bool lba48);
		void Execute(u8 cmd);
		void Abort();
		void Complete(u8 extra_status = 0);
		void StartRead(bool lba48, Transfer mode);
		void StartWrite(bool lba48, Transfer mode);
		void FinishWrite();
		void StartPioIn(const u8* data, u32 size);

		u8 m_feature[2] = {}; // [0] current, [1] previous (HOB) for LBA48 commands
		u8 m_nsector[2] = {};
		u8 m_lba_low[2] = {};
		u8 m_lba_mid[2] = {};
		u8 m_lba_high[2] = {};
		u8 m_device = 0;
		u8 m_status = 0;
		u8 m_error = 0;
		u8 m_control = 0;
		bool m_irq = false;

		Transfer m_transfer = Transfer::None;
		std::vector<u8> m_buffer;
		u32 m_pos = 0;
		u64 m_write_lba = 0;
	};
} // namespace DVRP
