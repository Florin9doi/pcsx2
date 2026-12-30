// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "DVRPAta.h"
#include "DVRPLog.h"

#include <algorithm>
#include <cstring>

namespace DVRP
{
	// Commands complete at once, so BSY is never seen. Needs proper testing.

	void Ata::Reset()
	{
		std::memset(m_feature, 0, sizeof(m_feature));
		std::memset(m_nsector, 0, sizeof(m_nsector));
		std::memset(m_lba_low, 0, sizeof(m_lba_low));
		std::memset(m_lba_mid, 0, sizeof(m_lba_mid));
		std::memset(m_lba_high, 0, sizeof(m_lba_high));
		// Signature of an ATA device.
		m_nsector[0] = 1;
		m_lba_low[0] = 1;
		m_device = 0;
		m_error = 1;
		m_status = HasDrive() ? (STAT_DRDY | STAT_DSC) : 0;
		m_irq = false;
		m_transfer = Transfer::None;
		m_buffer.clear();
		m_pos = 0;
	}

	u16 Ata::Read(u32 reg)
	{
		if (!HasDrive() || (SlaveSelected() && reg != REG_DEVICE))
			return 0;
		const int hob = (m_control & CTL_HOB) ? 1 : 0;
		switch (reg)
		{
			case REG_DATA:
			{
				if (m_transfer != Transfer::PioIn || m_pos + 2 > m_buffer.size())
					return 0;
				// The first byte of the device is on the upper lane, so data keeps its order in the DVRP's memory.
				const u16 v = static_cast<u16>((m_buffer[m_pos] << 8) | m_buffer[m_pos + 1]);
				m_pos += 2;
				if (m_pos >= m_buffer.size())
				{
					m_transfer = Transfer::None;
					m_status &= ~STAT_DRQ;
				}
				return v;
			}
			case REG_ERROR: return m_error;
			case REG_NSECTOR: return m_nsector[hob];
			case REG_LBA_LOW: return m_lba_low[hob];
			case REG_LBA_MID: return m_lba_mid[hob];
			case REG_LBA_HIGH: return m_lba_high[hob];
			case REG_DEVICE: return m_device;
			case REG_STATUS:
				m_irq = false;
				return m_status;
			case REG_ALT_STATUS: return m_status;
			default: return 0;
		}
	}

	void Ata::Write(u32 reg, u16 value)
	{
		const u8 v = static_cast<u8>(value);
		auto shift = [v](u8* r) {
			r[1] = r[0];
			r[0] = v;
		};
		if (reg != REG_ALT_STATUS && reg != REG_DATA)
			m_control &= ~CTL_HOB; // a write to a register clears HOB
		switch (reg)
		{
			case REG_DATA:
				if (m_transfer != Transfer::PioOut || m_pos + 2 > m_buffer.size())
					return;
				m_buffer[m_pos] = static_cast<u8>(value >> 8);
				m_buffer[m_pos + 1] = static_cast<u8>(value);
				m_pos += 2;
				if (m_pos >= m_buffer.size())
					FinishWrite();
				return;
			case REG_ERROR: shift(m_feature); return;
			case REG_NSECTOR: shift(m_nsector); return;
			case REG_LBA_LOW: shift(m_lba_low); return;
			case REG_LBA_MID: shift(m_lba_mid); return;
			case REG_LBA_HIGH: shift(m_lba_high); return;
			case REG_DEVICE: m_device = v; return;
			case REG_STATUS:
				if (!HasDrive() || SlaveSelected())
					return;
				Execute(v);
				return;
			case REG_ALT_STATUS:
				if ((v & CTL_SRST) && !(m_control & CTL_SRST))
				{
					m_control = v;
					Reset();
				}
				m_control = v;
				return;
			default:
				return;
		}
	}

	u64 Ata::MaxSectors() const
	{
		const u8* id = disk.identify(disk.opaque);
		auto word = [id](u32 i) { return static_cast<u64>(id[2 * i] | (id[2 * i + 1] << 8)); };
		if (word(83) & (1 << 10))
			return word(100) | (word(101) << 16) | (word(102) << 32) | (word(103) << 48);
		return word(60) | (word(61) << 16);
	}

	u64 Ata::GetLba(bool lba48) const
	{
		if (lba48)
			return static_cast<u64>(m_lba_low[0]) | (static_cast<u64>(m_lba_mid[0]) << 8) |
				   (static_cast<u64>(m_lba_high[0]) << 16) | (static_cast<u64>(m_lba_low[1]) << 24) |
				   (static_cast<u64>(m_lba_mid[1]) << 32) | (static_cast<u64>(m_lba_high[1]) << 40);
		// Needs proper testing: CHS addressing isn't supported, the firmware sets LBA mode.
		return m_lba_low[0] | (m_lba_mid[0] << 8) | (m_lba_high[0] << 16) | ((m_device & 0x0F) << 24);
	}

	u32 Ata::GetCount(bool lba48) const
	{
		if (lba48)
		{
			const u32 n = m_nsector[0] | (m_nsector[1] << 8);
			return n ? n : 65536;
		}
		return m_nsector[0] ? m_nsector[0] : 256;
	}

	void Ata::SetLba(u64 lba, bool lba48)
	{
		m_lba_low[0] = static_cast<u8>(lba);
		m_lba_mid[0] = static_cast<u8>(lba >> 8);
		m_lba_high[0] = static_cast<u8>(lba >> 16);
		if (lba48)
		{
			m_lba_low[1] = static_cast<u8>(lba >> 24);
			m_lba_mid[1] = static_cast<u8>(lba >> 32);
			m_lba_high[1] = static_cast<u8>(lba >> 40);
		}
		else
		{
			m_device = static_cast<u8>((m_device & 0xF0) | ((lba >> 24) & 0x0F));
		}
	}

	void Ata::Abort()
	{
		m_transfer = Transfer::None;
		m_error = ERR_ABRT;
		m_status = STAT_DRDY | STAT_DSC | STAT_ERR;
		m_irq = true;
	}

	void Ata::Complete(u8 extra_status)
	{
		m_error = 0;
		m_status = STAT_DRDY | STAT_DSC | extra_status;
		m_irq = true;
	}

	void Ata::StartPioIn(const u8* data, u32 size)
	{
		m_buffer.assign(data, data + size);
		m_pos = 0;
		m_transfer = Transfer::PioIn;
		Complete(STAT_DRQ);
	}

	void Ata::StartRead(bool lba48, Transfer mode)
	{
		const u64 lba = GetLba(lba48);
		const u32 count = GetCount(lba48);
		DVRP_DEVLOG("DVRP: ATA read {:#x} + {}", lba, count);
		m_buffer.resize(static_cast<size_t>(count) * 512);
		if (lba + count > MaxSectors() || !disk.read(disk.opaque, lba, count, m_buffer.data()))
		{
			DVRP_LOG("DVRP: ATA read {:#x} + {} failed", lba, count);
			Abort();
			m_error = ERR_IDNF;
			return;
		}
		m_pos = 0;
		m_transfer = mode;
		if (mode == Transfer::PioIn)
			Complete(STAT_DRQ);
		else
		{
			m_error = 0;
			m_status = STAT_DRDY | STAT_DSC | STAT_DRQ;
		}
	}

	void Ata::StartWrite(bool lba48, Transfer mode)
	{
		m_write_lba = GetLba(lba48);
		const u32 count = GetCount(lba48);
		if (m_write_lba + count > MaxSectors())
		{
			DVRP_LOG("DVRP: ATA write {:#x} + {} past the end", m_write_lba, count);
			Abort();
			m_error = ERR_IDNF;
			return;
		}
		m_buffer.assign(static_cast<size_t>(count) * 512, 0);
		m_pos = 0;
		m_transfer = mode;
		m_error = 0;
		// PIO: DRQ without an interrupt for the first block.
		m_status = STAT_DRDY | STAT_DSC | STAT_DRQ;
	}

	void Ata::FinishWrite()
	{
		const u32 count = static_cast<u32>(m_buffer.size() / 512);
		DVRP_DEVLOG("DVRP: ATA write {:#x} + {}", m_write_lba, count);
		m_transfer = Transfer::None;
		if (!disk.write(disk.opaque, m_write_lba, count, m_buffer.data()))
		{
			DVRP_LOG("DVRP: ATA write {:#x} + {} failed", m_write_lba, count);
			Abort();
			return;
		}
		Complete();
	}

	void Ata::Execute(u8 cmd)
	{
		m_transfer = Transfer::None;
		m_irq = false;
		const u8 feature = m_feature[0];
		DVRP_DEVLOG("DVRP: ATA command {:02x} (feature {:02x})", cmd, feature);
		switch (cmd)
		{
			case 0x20: // READ SECTORS
			case 0x21:
			case 0xC4: // READ MULTIPLE (one block of DRQ for the whole transfer)
				StartRead(false, Transfer::PioIn);
				return;
			case 0x24: // READ SECTORS EXT
			case 0x29: // READ MULTIPLE EXT
				StartRead(true, Transfer::PioIn);
				return;
			case 0xC8: // READ DMA
			case 0xC9:
				StartRead(false, Transfer::DmaIn);
				return;
			case 0x25: // READ DMA EXT
				StartRead(true, Transfer::DmaIn);
				return;
			case 0x30: // WRITE SECTORS
			case 0x31:
			case 0xC5: // WRITE MULTIPLE
				StartWrite(false, Transfer::PioOut);
				return;
			case 0x34: // WRITE SECTORS EXT
			case 0x39: // WRITE MULTIPLE EXT
				StartWrite(true, Transfer::PioOut);
				return;
			case 0xCA: // WRITE DMA
			case 0xCB:
				StartWrite(false, Transfer::DmaOut);
				return;
			case 0x35: // WRITE DMA EXT
				StartWrite(true, Transfer::DmaOut);
				return;
			case 0xEC: // IDENTIFY DEVICE
				StartPioIn(disk.identify(disk.opaque), 512);
				return;
			case 0x8E: // SCE security control
				if (feature == 0xEC && disk.sce_identify)
				{
					StartPioIn(disk.sce_identify(disk.opaque), 512);
					return;
				}
				DVRP_LOG("DVRP: ATA SCE command {:02x} not emulated", feature);
				Abort();
				return;
			case 0x90: // EXECUTE DEVICE DIAGNOSTIC
				Reset();
				m_irq = true;
				return;
			case 0xF8: // READ NATIVE MAX ADDRESS
			case 0x27: // READ NATIVE MAX ADDRESS EXT
				SetLba(MaxSectors() - 1, cmd == 0x27);
				Complete();
				return;
			case 0xE5: // CHECK POWER MODE: active
				m_nsector[0] = 0xFF;
				Complete();
				return;
			case 0xB0: // SMART
				if (feature == 0xDA) // RETURN STATUS: no threshold exceeded
				{
					m_lba_mid[0] = 0x4F;
					m_lba_high[0] = 0xC2;
				}
				else if (feature != 0xD8 && feature != 0xD9 && feature != 0xD2) // enable, disable, autosave
				{
					DVRP_LOG("DVRP: ATA SMART {:02x} not emulated", feature);
					Abort();
					return;
				}
				Complete();
				return;
			case 0x10: // RECALIBRATE
			case 0x40: // READ VERIFY SECTORS
			case 0x41:
			case 0x42:
			case 0x70: // SEEK
			case 0x91: // INITIALIZE DEVICE PARAMETERS
			case 0xC6: // SET MULTIPLE MODE
			case 0xE0: // STANDBY IMMEDIATE
			case 0xE1: // IDLE IMMEDIATE
			case 0xE2: // STANDBY
			case 0xE3: // IDLE
			case 0xE6: // SLEEP
			case 0xE7: // FLUSH CACHE
			case 0xEA: // FLUSH CACHE EXT
			case 0xEF: // SET FEATURES
				Complete();
				return;
			default:
				DVRP_LOG("DVRP: ATA command {:02x} not emulated", cmd);
				Abort();
				return;
		}
	}

	u32 Ata::DmaAvailable() const
	{
		return (m_transfer == Transfer::DmaIn) ? static_cast<u32>(m_buffer.size() - m_pos) : 0;
	}

	void Ata::DmaRead(u8* data, u32 size)
	{
		size = std::min(size, DmaAvailable());
		std::memcpy(data, m_buffer.data() + m_pos, size);
		m_pos += size;
		if (m_transfer == Transfer::DmaIn && m_pos >= m_buffer.size())
		{
			m_transfer = Transfer::None;
			Complete();
		}
	}

	u32 Ata::DmaSpace() const
	{
		return (m_transfer == Transfer::DmaOut) ? static_cast<u32>(m_buffer.size() - m_pos) : 0;
	}

	void Ata::DmaWrite(const u8* data, u32 size)
	{
		size = std::min(size, DmaSpace());
		std::memcpy(m_buffer.data() + m_pos, data, size);
		m_pos += size;
		if (m_transfer == Transfer::DmaOut && m_pos >= m_buffer.size())
			FinishWrite();
	}
} // namespace DVRP
