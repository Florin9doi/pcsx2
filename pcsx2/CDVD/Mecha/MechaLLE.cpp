// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "CDVD/Mecha/MechaLLE.h"
#include "CDVD/Mecha/CXP.h"
#include "CDVD/Mecha/Dragon.h"
#include "CDVD/Mecha/RTCEEPROM.h"

#include "CDVD/CDVD.h"
#include "StateWrapper.h"
#include "Common.h"
#include "Config.h"
#include "R3000A.h"
#include "ps2/BiosTools.h"
#include "ps2/ConsoleModels.h"

#include "common/Console.h"
#include "common/FileSystem.h"
#include "common/Path.h"

#include "des.h"

#include <cstring>
#include <memory>
#include <random>

namespace
{
	std::unique_ptr<Mecha::Board> s_board;
	u32 s_version = 0;
	bool s_test_mode = false; // -mechatest
	u32 s_last_iop_cycle = 0;
	u8* s_nvram = nullptr;
	u64 s_firmware_hash = 0; // FNV-1a of the firmware, a state only loads on the same one

	u64 HashFirmware(const std::vector<u8>& data)
	{
		u64 h = 0xCBF29CE484222325ull;
		for (u8 b : data)
			h = (h ^ b) * 0x100000001B3ull;
		return h;
	}

	// Time the MechaCon may run for one S-command before it counts as hung (1/10 s).
	u32 SCommandTimeout() { return s_board->GetClock() / 10; }
	// At most this much of the time between two S-commands is caught up (1/20 s, the firmware only idles meanwhile).
	u32 MaxCatchUp() { return s_board->GetClock() / 20; }

	// Region code in the EEPROM (firmware 5.14 at 0x353c): two blocks of 10 bytes at 0x1C6 (seed) and 0x1D0
	// (encrypted flags), each 8 data bytes, a tag and the complement of the sum of the data bytes.
	// key = DES_encrypt(key store entry 508, seed), DES_decrypt(key, block 2) = u32 flags, u16 x, u16 sum.
	constexpr u32 REGION_SEED = 0x1C6;
	constexpr u32 REGION_CODE = 0x1D0;

	bool RegionBlockValid(const u8* block)
	{
		u8 sum = 0;
		for (int i = 0; i < 8; i++)
			sum += block[i];
		return block[9] == static_cast<u8>(~sum);
	}

	void RegionKey(const u16* eks, const u8* seed, u8* key)
	{
		u8 key508[8];
		std::memcpy(key508, &eks[508], 8);
		DesContext dc;
		desInit(&dc, key508, 8);
		desEncryptBlock(&dc, seed, key);
	}

	bool ReadRegionFlags(const u8* nvram, const u16* eks, u32* flags)
	{
		if (!RegionBlockValid(&nvram[REGION_SEED]) || !RegionBlockValid(&nvram[REGION_CODE]))
			return false;
		u8 key[8], plain[8];
		RegionKey(eks, &nvram[REGION_SEED], key);
		DesContext dc;
		desInit(&dc, key, 8);
		desDecryptBlock(&dc, &nvram[REGION_CODE], plain);
		u16 h[4];
		std::memcpy(h, plain, 8);
		if (static_cast<u16>(h[0] + h[1] + h[2]) != h[3])
			return false;
		std::memcpy(flags, plain, 4);
		return true;
	}

	// Writes a region code like the factory does, the firmware reports no version without one.
	void WriteRegionFlags(u8* nvram, const u16* eks, u32 flags)
	{
		std::random_device rd;
		u8* seed = &nvram[REGION_SEED];
		for (int i = 0; i < 8; i++)
			seed[i] = static_cast<u8>(rd());

		u16 h[4] = {static_cast<u16>(flags), static_cast<u16>(flags >> 16), 0, 0};
		h[3] = static_cast<u16>(h[0] + h[1] + h[2]);
		u8 key[8], plain[8];
		std::memcpy(plain, h, 8);
		RegionKey(eks, seed, key);
		DesContext dc;
		desInit(&dc, key, 8);
		desEncryptBlock(&dc, plain, &nvram[REGION_CODE]);

		for (u32 block : {REGION_SEED, REGION_CODE})
		{
			u8 sum = 0;
			for (int i = 0; i < 8; i++)
				sum += nvram[block + i];
			nvram[block + 8] = 0x32; // as in the dumps of real consoles
			nvram[block + 9] = static_cast<u8>(~sum);
		}
	}

	int WeekDay(int year, int month, int day)
	{
		// Sakamoto's method, 0 = Sunday.
		static constexpr int t[12] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
		if (month < 1 || month > 12)
			return 0;
		if (month < 3)
			year--;
		return (year + year / 4 - year / 100 + year / 400 + t[(month - 1) % 12] + day) % 7;
	}

	// Lets the MechaCon run for the time that passed on the IOP since the last call.
	void CatchUp()
	{
		const u32 now = psxRegs.cycle;
		const u64 elapsed = static_cast<u32>(now - s_last_iop_cycle);
		s_last_iop_cycle = now;
		const u64 cycles = std::min<u64>(elapsed * s_board->GetClock() / PSXCLK, MaxCatchUp());
		if (cycles)
			s_board->Run(static_cast<u32>(cycles));
	}
} // namespace

void MechaLLE::SetTestMode(bool test)
{
	s_test_mode = test;
}

bool MechaLLE::WriteUART(const u8* data, size_t size)
{
	if (!s_board)
		return false;
	CatchUp();
	s_board->UARTReceive(data, size);
	// The board otherwise only runs when an S-command comes, give it time to answer now. Like the capped catch
	// up, this doesn't keep the MechaCon's time exactly in step with the IOP.
	s_board->Run(s_board->GetClock() / 20);
	return true;
}

bool MechaLLE::Open(u8* nvram, const u16* eks, bool psx, u32 bios_region)
{
	Close();

	std::string path = EmuConfig.Security.MechaconFirmwareFile;
	if (path.empty())
		return false;
	if (path == MECHA_FIRMWARE_AUTO)
	{
		bool guessed = false;
		const ConsoleModels::Model* model = ConsoleModels::FindModel(BiosRomver, &guessed);
		path = model ? ConsoleModels::FindAutoMechaFirmware(*model, EmuFolders::Bios, bios_region) : std::string();
		if (path.empty())
		{
			Console.WriteLn("MechaCon: no firmware for this BIOS (%s) in the BIOS folder, using the high level emulation.",
				model ? model->mecha_firmware : "unknown model");
			return false;
		}
		Console.WriteLn("MechaCon: using %s%s.", Path::GetFileName(path).data(), guessed ? " (model guessed from the BIOS version)" : "");
	}
	else
	{
		path = GetBiosFolderFilePath(path);
	}

	std::optional<std::vector<u8>> data = FileSystem::ReadBinaryFile(path.c_str());
	if (!data.has_value())
	{
		Console.Error("MechaCon: can't read the firmware %s.", path.c_str());
		return false;
	}
	std::unique_ptr<Mecha::Board> board;
	auto cxp = std::make_unique<Mecha::CXP>();
	if (cxp->LoadFirmware(*data))
	{
		// SPC970 (1.xx-3.xx): its keys are in the ROM, each build has its region, no region code in the EEPROM.
		cxp->SetEEPROM(nvram);
		cxp->log_unknown = false;
		board = std::move(cxp);
	}
	else
	{
		if (!eks)
		{
			Console.Error("MechaCon: the firmware needs the encrypted key store (MagicGate Encrypted Key Store File).");
			return false;
		}

		auto dragon = std::make_unique<Mecha::Dragon>();
		if (!dragon->LoadFirmware(*data))
		{
			Console.Error("MechaCon: %s is not a MechaCon firmware (SPC970 1.xx-3.xx or Dragon 5.xx/6.xx).",
				Path::GetFileName(path).data());
			return false;
		}

		u32 flags;
		if (!ReadRegionFlags(nvram, eks, &flags))
		{
			flags = (bios_region < 8) ? (1u << bios_region) : 0x10001u; // others: Japan + development
			Console.Warning("MechaCon: the NVM has no region code, writing one with flags %08X.", flags);
			WriteRegionFlags(nvram, eks, flags);
		}

		dragon->SetEEPROM(nvram);
		dragon->SetKeyStore(eks);
		dragon->SetPSX(psx);
		dragon->log_unknown = false;
		board = std::move(dragon);
	}

	board->GetRTCEEPROM().rtc_read = [](u8* regs) {
		regs[0] = itob(cdvd.RTC.second);
		regs[1] = itob(cdvd.RTC.minute);
		regs[2] = itob(cdvd.RTC.hour);
		regs[3] = static_cast<u8>(WeekDay(2000 + cdvd.RTC.year, cdvd.RTC.month, cdvd.RTC.day));
		regs[4] = itob(cdvd.RTC.day);
		regs[5] = itob(cdvd.RTC.month);
		regs[6] = itob(cdvd.RTC.year);
	};
	board->GetRTCEEPROM().rtc_write = [](int reg, u8 value) {
		switch (reg)
		{
			case 0: cdvd.RTC.second = btoi(value & 0x7F) % 60; break;
			case 1: cdvd.RTC.minute = btoi(value & 0x7F) % 60; break;
			case 2: cdvd.RTC.hour = btoi(value & 0x3F) % 24; break;
			case 4: cdvd.RTC.day = btoi(value & 0x3F); break;
			case 5: cdvd.RTC.month = btoi(value & 0x1F); break;
			case 6: cdvd.RTC.year = btoi(value); break;
			default: break;
		}
	};

	if (s_test_mode)
		Console.WriteLn("MechaCon: factory test mode.");
	board->SetTestMode(s_test_mode);
	board->Start();
	if (board->HasCrashed())
		return false;

	s_board = std::move(board);
	s_last_iop_cycle = psxRegs.cycle;
	s_nvram = nvram;
	s_firmware_hash = HashFirmware(*data);

	u8 result[16];
	const u8 sub = 0;
	if (SCommand(0x03, &sub, 1, result) < 4)
	{
		Console.Error("MechaCon: the firmware doesn't answer, using the high level emulation.");
		Close();
		return false;
	}
	std::memcpy(&s_version, result, 4);
	Console.WriteLn(Color_StrongGreen, "MechaCon: firmware %u.%02u running (region %u%s).", result[1], result[2],
		result[0], (result[3] & 1) ? ", PSX" : "");
	return true;
}

void MechaLLE::Close()
{
	s_board.reset();
	s_version = 0;
	s_nvram = nullptr;
	s_firmware_hash = 0;
}

bool MechaLLE::ReadRegionCode(const u8* nvram, const u16* eks, u32* flags)
{
	return ReadRegionFlags(nvram, eks, flags);
}

void MechaLLE::WriteRegionCode(u8* nvram, const u16* eks, u32 flags)
{
	WriteRegionFlags(nvram, eks, flags);
}

bool MechaLLE::IsActive()
{
	return static_cast<bool>(s_board);
}

u32 MechaLLE::GetVersion()
{
	return s_version;
}

bool MechaLLE::HandlesSCommand(u8 cmd, u8 param0)
{
	if (!s_board)
		return false;
	switch (cmd)
	{
		case 0x02: // sub-Q channel of the disc
		case 0x05: // tray state
		case 0x06: // tray control
		case 0x0F: // power off: the VM shuts down
		case 0x14: // digital audio output (DSP)
		case 0x16: // auto adjust (servo)
		case 0x1E: // remote control: input comes from the pad emulation
		case 0x1F:
		case 0x20:
		case 0x2A:
		case 0x2B:
		case 0x27: // PS1 boot parameters, read from the disc
			return false;
		case 0x03: // only the version, the other subcommands are about the drive
			return param0 == 0x00;
		default:
			return true;
	}
}

int MechaLLE::SCommand(u8 cmd, const u8* params, int param_count, u8* result)
{
	if (!s_board)
		return -1;

	CatchUp();
	s_board->HostResetSResult();
	for (int i = 0; i < param_count; i++)
		s_board->HostWriteSParam(params[i]);
	s_board->HostWriteSCommand(cmd);
	if (!s_board->RunUntilSCommandDone(SCommandTimeout()))
	{
		Console.Error("MechaCon: S-command %02X timed out%s.", cmd, s_board->HasCrashed() ? " (the firmware crashed)" : "");
		return -1;
	}

	int count = 0;
	while (!(s_board->HostReadSStatus() & 0x80) && count < 16)
		result[count++] = s_board->HostReadSResult();

	if (Log::GetMaxLevel() >= LOGLEVEL_DEV)
	{
		std::string line = fmt::format("MechaCon: S {:02X}", cmd);
		for (int i = 0; i < param_count; i++)
			line += fmt::format("{}{:02X}", i ? " " : ":", params[i]);
		line += " ->";
		for (int i = 0; i < count; i++)
			line += fmt::format(" {:02X}", result[i]);
		DevCon.WriteLn(line);
	}
	return count;
}

bool MechaLLE::SyncEEPROM(u8* nvram)
{
	if (!s_board || !s_board->IsEEPROMDirty())
		return false;
	s_board->GetEEPROM(nvram);
	s_board->ClearEEPROMDirty();
	return true;
}

bool MechaLLE::DoState(StateWrapper& sw)
{
	// Layout: marker, firmware hash (0: high level emulation), version, IOP cycle of the last catch up, board data.
	if (sw.IsReading())
	{
		if (!sw.DoMarker("MechaCon"))
		{
			// A state without it (older, or made without the file): the MechaCon keeps running.
			if (s_board)
				Console.Warning("MechaCon: the state has no MechaCon data, it keeps running as it is.");
			return true;
		}
		u64 hash = 0;
		u32 version = 0, last_cycle = 0;
		std::vector<u8> data;
		sw.Do(&hash);
		sw.Do(&version);
		sw.Do(&last_cycle);
		sw.Do(&data);
		if (sw.HasError())
			return false;

		if (hash == 0 && !s_board)
			return true;
		if (hash != s_firmware_hash || !s_board)
		{
			Console.Warning("MechaCon: the state was made with %s, the MechaCon keeps running as it is.",
				hash ? "another MechaCon firmware" : "the high level emulation of the MechaCon");
			if (s_board)
				s_last_iop_cycle = psxRegs.cycle;
			return true;
		}

		Mecha::StateStream s(data.data(), data.size());
		s_board->DoState(s);
		if (s.HasError())
		{
			Console.Error("MechaCon: the MechaCon data in the state is invalid, restarting the firmware.");
			s_board->Start();
			s_last_iop_cycle = psxRegs.cycle;
		}
		else
		{
			s_version = version;
			s_last_iop_cycle = last_cycle;
		}
		if (s_nvram)
			s_board->SetEEPROM(s_nvram);
		return true;
	}

	if (!sw.DoMarker("MechaCon"))
		return false;
	u64 hash = s_board ? s_firmware_hash : 0;
	u32 version = s_version, last_cycle = s_last_iop_cycle;
	std::vector<u8> data;
	if (s_board)
	{
		// The firmware's EEPROM writes are already in the NVM file, the state doesn't need them.
		if (s_nvram)
			SyncEEPROM(s_nvram);
		Mecha::StateStream s(&data);
		s_board->DoState(s);
	}
	sw.Do(&hash);
	sw.Do(&version);
	sw.Do(&last_cycle);
	sw.Do(&data);
	return !sw.HasError();
}
