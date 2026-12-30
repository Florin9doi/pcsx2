// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "FireWire/Devices/HDD.h"

#include "Common.h"
#include "Host.h"

#include "Input/InputManager.h"
#include "common/FileSystem.h"

namespace FireWire::Devices
{
	constexpr bool FW_VERBOSE_LOGS = true;
	constexpr u64 SBP2_MANAGEMENT_AGENT = 0xffff'f003'0000;
	constexpr u64 SBP2_AGENT_STATUS     = 0xffff'f001'0000;
	constexpr u64 SBP2_AGENT_RESET      = 0xffff'f001'0004;
	constexpr u64 SBP2_AGENT_CMD        = 0xffff'f001'0008;
	constexpr u64 SBP2_AGENT_UNSOL_STAT = 0xffff'f001'0014;

	enum : u8
	{
		TEST_UNIT_READY   = 0x00,
		INQUIRY           = 0x12,
		READ_CAPACITY_10  = 0x25,
		READ_10           = 0x28,
		WRITE_10          = 0x2a,
		READ_16           = 0x88,
		WRITE_16          = 0x8a,
		SERVICE_ACTION_IN = 0x9e, // READ_CAPACITY_16 and READ_LONG_16
	};

	constexpr u32 SBP2_HDD_CROM[] = {
		0x040456be,  // bus_info_length 4, crc_length 4, crc 22206
		0x31333934,  // bus_name "1394"
		0x00ff5123,  // irmc 0, cmc 0, isc 0, bmc 0, pmc 0, cyc_clk_acc 255, max_rec 5 (64), max_rom 1, gen 2, spd 3 (S800)
		0x0023a409,  // company_id 0023a4     |
		0xe01157db,  // device_id 09e01157db  | EUI-64 0023a409e01157db

		// root directory
		// -----------------------------------------------------------------
		0x00063c3a,  // directory_length 6, crc 15418
		0x0c0083c0,  // node capabilities per IEEE 1394
		0x030023a4,  // vendor
		0x81000057,  // --> descriptor leaf at 57c
		0x0400f934,  // hardware version
		0x8100005d,  // --> descriptor leaf at 59c
		0xd1000004,  // --> unit directory at 43c
		
		0x00000000,
		0x00000000,
		0x00000000,

		// unit directory at 43c
		// -----------------------------------------------------------------
		0x000d1df4,  // directory_length 13, crc 7668
		0x1200609e,  // specifier id: INCITS
		0x13010483,  // version: SBP-2
		0x3c000113,  // SBP-2 firmware revision 000113
		0x5400c000,  // --> SBP-2 management agent CSR at fffff0030000
		0x3a003c08,  // SBP-2 unit char.: mgt_ORB_timeout 30s, ORB_size 8 quadlets
		0x3800609e,  // SBP-2 command set spec id: INCITS
		0x390104d8,  // SBP-2 command set: SCSI Primary Commands 2 and related standards
		0x3b000000,  // SBP-2 command set revision
		0x3d000003,  // SBP-2 reconnect timeout: max_reconnect_hold 4s
		0x21000001,  // SBP-2 revision 1 = SBP-3
		0x144e0000,  // SBP-2 logical unit number: ordered 1, type RBC, lun 0000
		0x17000000,  // model
		0x81000001,  // --> descriptor leaf at 474

		// descriptor leaf at 474
		// -----------------------------------------------------------------
		0x0003374e,  // leaf_length 3, crc 14158
		0x00000000,  // textual descriptor
		0x00000000,  // minimal ASCII
		0x20000000,  // " "

		// descriptor leaf at 57c
		// -----------------------------------------------------------------
		0x000778f5,  // leaf_length 7, crc 30965
		0x00000000,  // textual descriptor
		0x00000000,  // minimal ASCII
		0x4f574320,  // "OWC "
		0x4d657263,  // "Merc"
		0x75727920,  // "ury "
		0x456c6974,  // "Elit"
		0x65000000,  // "e"

		// descriptor leaf at 59c
		// -----------------------------------------------------------------
		0x0004886d,  // leaf_length 4, crc 34925
		0x00000000,  // textual descriptor
		0x00000000,  // minimal ASCII
		0x39333453,  // "934S"
		0x53410000   // "SA"
	};
	
	// Stored as "HDD_ImagePath" in the shared [FireWire] section, the "HDD_" prefix is added by the settings UI.
	constexpr const char* HDD_IMAGE_PATH_KEY = "HDD_ImagePath";

	u32 ByteSwap32(u32 value)
	{
		return (value >> 24) | ((value >> 8) & 0x0000ff00) | ((value & 0x0000ff00) << 8) | (value << 24);
	}

	bool HDDDevice::Open(FireWire::FireWireDeviceHost& host)
	{
		m_host = &host;

		const std::string path = Host::GetStringSettingValue(FireWire::GetConfigSection(), HDD_IMAGE_PATH_KEY, "");
		if (path.empty())
		{
			Console.Warning("SBP2 HDD: no image path set, the drive will report as empty.");
			return true;
		}

		OpenImage(path);
		if (!m_hdd_file)
			Console.Error("SBP2 HDD: failed to open image '%s'.", path.c_str());
		return true;
	}

	void HDDDevice::Close()
	{
		CloseImage();
	}
	
	bool HDDDevice::Handle_scsi(u32 *cdb)
	{
		const u8 opcode = cdb[5] >> 24;
		const u32 dest = cdb[3];
		const u8 size = cdb[6] >> 24;
		Console.WriteLn(Color_StrongGreen, "SBP2 HDD: SCSI cmd = %x", opcode);

		switch (opcode)
		{
			case TEST_UNIT_READY:
				return true;
			case INQUIRY:
			{
				u8 retdata[] = "\x05\x80\x00\x21\x5b\x00\x00\x00"
								"TEAC    "
								"CD-W516EB       "
								"1.0B";
				for (int q = 0; q < sizeof(retdata) / 4; q++)
				{
					*((u32*)&retdata + q) = ByteSwap32(*((u32*)&retdata + q));
				}
				m_host->WriteIopMemory(dest, &retdata, std::min(size, (u8)sizeof(retdata)));
				return true;
			}
			case READ_CAPACITY_10:
			{
				const s64 fsize = m_hdd_file ? FileSystem::FSize64(m_hdd_file) : 0;
				u32 retdata[2] = {0};
				retdata[0] = fsize / 512;
				retdata[1] = 512;
				m_host->WriteIopMemory(dest, &retdata, sizeof(retdata));
				return true;
			}
			case SERVICE_ACTION_IN:
			{
				const u8 service_action = (cdb[5] >> 16) & 0x1f;
				if (0x10 != service_action) // 0x10 = READ_CAPACITY_16
					return false;
				const s64 fsize = m_hdd_file ? FileSystem::FSize64(m_hdd_file) : 0;
				u32 retdata[8] = {0};
				retdata[0] = (fsize / 512) >> 32;
				retdata[1] = (fsize / 512) & 0xffff'ffff;
				retdata[2] = 512;
				m_host->WriteIopMemory(dest, &retdata, sizeof(retdata));
				return true;
			}
			case READ_10:
			case READ_16:
			{
				u64 lba = 0;
				u32 sectors = 0;
				if (opcode == READ_10)
				{
					lba = ((cdb[5] & 0xffff) << 16) | (cdb[6] >> 16);
					sectors = ((cdb[6] & 0xff) << 8) | (cdb[7] >> 24);
				}
				else if (opcode == READ_16)
				{
					lba = (static_cast<u64>(cdb[5] & 0xffff) << 48) | (static_cast<u64>(cdb[6]) << 16) | (cdb[7] >> 16);
					sectors = ((cdb[7] & 0xffff) << 16) | (cdb[8] >> 16);
				}
				if (!m_hdd_file)
					return false;
				FileSystem::FSeek64(m_hdd_file, lba * 512, SEEK_SET);
				Console.WriteLn(Color_StrongGreen, "SBP2 HDD: Read(%d) lba=0x%x, sect=0x%x", opcode == READ_10 ? 10 : 16, lba, sectors);

				u32 retdata[128];
				u32 ret;
				for (int sect = 0; sect < sectors; sect++)
				{
					ret = std::fread(retdata, 1, 512, m_hdd_file);
					for (int q = 0; q < ret / 4; q++)
					{
						retdata[q] = ByteSwap32(retdata[q]);
					}
					m_host->WriteIopMemory(dest + (sect * 512), retdata, ret);
				}
				return true;
			}
			case WRITE_10:
			case WRITE_16:
			{
				u64 lba = 0;
				u32 sectors = 0;
				if (opcode == WRITE_10)
				{
					lba = ((cdb[5] & 0xffff) << 16) | (cdb[6] >> 16);
					sectors = ((cdb[6] & 0xff) << 8) | (cdb[7] >> 24);
				}
				else if (opcode == WRITE_16)
				{
					lba = (static_cast<u64>(cdb[5] & 0xffff) << 48) | (static_cast<u64>(cdb[6]) << 16) | (cdb[7] >> 16);
					sectors = ((cdb[7] & 0xffff) << 16) | (cdb[8] >> 16);
				}
				if (!m_hdd_file)
					return false;
				FileSystem::FSeek64(m_hdd_file, lba * 512, SEEK_SET);
				Console.WriteLn(Color_StrongGreen, "SBP2 HDD: Write(%d) lba=0x%x, sect=0x%x", opcode == READ_10 ? 10 : 16, lba, sectors);

				u32 indata[128];
				u32 ret;
				for (int sect = 0; sect < sectors; sect++)
				{
					m_host->ReadIopMemory(dest + (sect * 512), indata, 512);
					for (int q = 0; q < 128; q++)
					{
						indata[q] = ByteSwap32(indata[q]);
					}
					ret = std::fwrite(indata, 1, 512, m_hdd_file);
				}
				return true;
			}
			default:
				return false;
		}
	}
	
	void HDDDevice::OpenImage(const std::string& path)
	{
		if (m_hdd_file)
			return;
		m_hdd_file = FileSystem::OpenCFile(path.c_str(), "r+b");
	}

	void HDDDevice::CloseImage()
	{
		if (!m_hdd_file)
			return;
		std::fclose(m_hdd_file);
		m_hdd_file = nullptr;
	}

	bool TryReadConfigRom(u64 offset, u32* value)
	{
		if ((offset & ~0x3ffull) != FireWire::CROM_BASE)
			return false;

		const u32 relative_offset = offset - FireWire::CROM_BASE;
		if ((relative_offset & 3) != 0)
			return false;

		const u32 index = relative_offset >> 2;
		if (index >= sizeof(SBP2_HDD_CROM) / sizeof(SBP2_HDD_CROM[0]))
			return false;

		*value = SBP2_HDD_CROM[index];
		return true;
	}

	bool HDDDevice::ReadQuadlet(u64 offset, u32* value)
	{
		if (TryReadConfigRom(offset, value))
			return true;

		if (offset == SBP2_AGENT_STATUS)
		{
			*value = 0x2;
			return true;
		}

		Console.WriteLn(Color_StrongGreen, "SBP2 HDD: ReadQuadlet: offset=0x%llx, value=0x%x", offset, *value);

		return false;
	}

	bool HDDDevice::Write(u64 offset, const u32* payload, u32 payload_quads)
	{
		Console.WriteLn(Color_StrongGreen, "SBP2 HDD: Write: offset=0x%x, payload_quads=0x%x", offset, payload_quads);

		if (offset == SBP2_MANAGEMENT_AGENT)
		{
			const u64 management_orb_offset = (static_cast<u64>(payload[0] & 0xffff) << 32) | payload[1];
			Console.WriteLn(Color_StrongGreen, "SBP2 HDD: management_orb_offset=0x%llx", management_orb_offset);

			u32 ps2_orb_data[8] = {0};
			m_host->ReadIopMemory(management_orb_offset, &ps2_orb_data, sizeof(ps2_orb_data));
			for (int i = 0; i < sizeof(ps2_orb_data) / sizeof(ps2_orb_data[0]); i++)
			{
				Console.WriteLn(Color_StrongGreen, "SBP2 HDD: ps2_orb_data[%d]=0x%x", i, ps2_orb_data[i]);
			}
			
			// TODO: switch to a struct
			const u32 loginPasswAddr = ps2_orb_data[1]; // 0-1
			const u32 loginRespAddr  = ps2_orb_data[3]; // 2-3
			m_fifoStatusAddr = ps2_orb_data[7]; // 6-7

			// login resp
			u32 loginResp[4] = {0};
			loginResp[0] = (16 << 16);
			loginResp[1] = 0xffff | (0xffc0 << 16);
			loginResp[2] = 0xf001'0000;
			loginResp[3] = 0;
			m_host->WriteIopMemory(loginRespAddr, &loginResp, sizeof(loginResp));
			
			// fifo status
			u32 fifostat = (1 << 30) | (1 << 24);
			m_host->WriteIopMemory(m_fifoStatusAddr, &fifostat, sizeof(fifostat));
			return true;
		}
		else if (offset == SBP2_AGENT_RESET)
		{
			Console.WriteLn(Color_StrongGreen, "SBP2 HDD: agent reset");
			return true;
		}
		else if (offset == SBP2_AGENT_CMD) // commmand block - agent cmd
		{
			const u64 management_orb_offset = (static_cast<u64>(payload[0] & 0xffff) << 32) | payload[1];
			//Console.WriteLn(Color_StrongGreen, "SBP2 HDD: management_orb_offset=0x%llx", management_orb_offset);

			u32 cdb_data[9] = {0}; // 5 quads (sbp2) + 16 bytes (scsi cmd)
			m_host->ReadIopMemory(management_orb_offset, &cdb_data, sizeof(cdb_data));
			for (int i = 0; i < sizeof(cdb_data) / sizeof(cdb_data[0]); i++)
			{
				Console.WriteLn(Color_StrongGreen, "SBP2 HDD: cdb_data[%d]=0x%08x", i, cdb_data[i]);
			}
			
			if (Handle_scsi(cdb_data))
			{
				// fifo status
				u32 fifostat = (1 << 30) | (1 << 24);
				m_host->WriteIopMemory(m_fifoStatusAddr, &fifostat, sizeof(fifostat));
			}

			return true;
		}
		else if (offset == SBP2_AGENT_UNSOL_STAT)
		{
			Console.WriteLn(Color_StrongGreen, "SBP2 HDD: agent unsolicitated status enable");
			return true;
		}

		return false;
	}

	// Proxy

	const char* HDDDeviceProxy::Name() const
	{
		return "SBP2 HDD";
	}

	const char* HDDDeviceProxy::TypeName() const
	{
		return "HDD";
	}

	const char* HDDDeviceProxy::IconName() const
	{
		return "msd-line";
	}

	std::unique_ptr<FireWireDevice> HDDDeviceProxy::CreateDevice() const
	{
		return std::make_unique<HDDDevice>();
	}

	std::span<const SettingInfo> HDDDeviceProxy::Settings() const
	{
		static constexpr const SettingInfo settings[] = {{
			.type = SettingInfo::Type::Path,
			.name = "ImagePath",
			.display_name = TRANSLATE_NOOP("FireWire", "Image Path"),
			.description = TRANSLATE_NOOP("FireWire", "Sets the path to the disk image which will back the SBP2 hard drive."),
		}};
		return settings;
	}

	bool HDDDeviceProxy::Freeze(FireWireDevice* dev, StateWrapper& sw) const
	{
		return true;
	}
} // namespace FireWire::Devices
