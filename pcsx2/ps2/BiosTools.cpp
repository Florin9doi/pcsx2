// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include <cstdio>
#include <cstring>

#include "common/FileSystem.h"
#include "common/Path.h"
#include "common/StringUtil.h"
#include "CDVD/CDVD.h"

#include "Common.h"
#include "BiosTools.h"
#include "Config.h"
#include "ps2/ConsoleModels.h"

static constexpr u32 MIN_BIOS_SIZE = 4 * _1mb;
static constexpr u32 MAX_BIOS_SIZE = 8 * _1mb;
static constexpr u32 DIRENTRY_SIZE = 16;

// --------------------------------------------------------------------------------------
// romdir structure (packing required!)
// --------------------------------------------------------------------------------------
//
#pragma pack(push, 1)

struct romdir
{
	char fileName[10];
	u16 extInfoSize;
	u32 fileSize;
};

#pragma pack(pop)

static_assert(sizeof(romdir) == DIRENTRY_SIZE, "romdir struct not packed to 16 bytes");

u32 BiosVersion;
u32 BiosChecksum;
u32 BiosRegion;
bool BiosIsPSX;

HardwareProfile GetHardwareProfile()
{
	return BiosIsPSX ? HardwareProfile::PSX : HardwareProfile::Retail;
}

const char* GetHardwareProfileName(HardwareProfile profile)
{
	switch (profile)
	{
		case HardwareProfile::PSX:
			return "PSX";
		case HardwareProfile::Retail:
		default:
			return "Retail";
	}
}

bool HardwareProfileNeedsExtraMemory()
{
	// The PSX has 64 MB of EE RAM; the extended mode gives 128 MB, enough for its kernel. Needs proper testing.
	return GetHardwareProfile() == HardwareProfile::PSX;
}
ConfigParam configParams1;
Config2Param configParams2;
bool ParamsRead;
bool NoOSD;
bool AllowParams1;
bool AllowParams2;
std::string BiosDescription;
std::string BiosZone;
std::string BiosSerial;
std::string BiosPath;
std::string BiosRomver;
BiosDebugInformation CurrentBiosInformation;
std::vector<u8> BiosRom;

void ReadOSDConfigParames()
{
	if (ParamsRead)
		return;

	ParamsRead = true;

	u8 params[16];
	cdvdReadLanguageParams(params);

	configParams1.UC[0] = params[1] & 0x1F; // SPDIF, Screen mode, RGB/Comp, Jap/Eng Switch (Early bios).
	configParams1.ps1drvConfig = params[0]; // PS1 Mode Settings.
	configParams1.version = (params[2] & 0xE0) >> 5; // OSD Ver (Not sure but best guess).
	configParams1.language = params[2] & 0x1F; // Language.
	configParams1.timezoneOffset = params[4] | ((u32)(params[3] & 0x7) << 8);  // Timezone offset in minutes.
	configParams1.timeZoneID = params[6]; // ID for time zone selection
	
	// Region settings for time/date and extended language
	configParams2.UC[1] = ((u32)params[3] & 0x78) << 1; // Daylight Savings, 24hr clock, Date format
	configParams2.daylightSavings = configParams2.UC[1] & 0x10 ? 1 : 0;
	configParams2.timeFormat = configParams2.UC[1] & 0x20 ? 1 : 0;
	configParams2.dateFormat = configParams2.UC[1] & 0x80 ? 2 : (configParams2.UC[1] & 0x40 ? 1 : 0);
	// FIXME: format, version and language are set manually by the bios. Not sure if any game needs them, but it seems to set version to 2 and duplicate the language value.
	configParams2.version = 2;
	configParams2.language = configParams1.language;
}

bool BiosRomverIsPSX(std::string_view romver)
{
	// The table knows the debug BIOS 1.80 of the DTL-H50009, which isn't a PSX.
	if (const ConsoleModels::Model* model = ConsoleModels::FindModel(romver))
		return (model->flags & ConsoleModels::MODEL_DESR) != 0;
	// The PSX (DESR) BIOS versions are 1.80 and 2.10.
	return romver.starts_with("0180") || romver.starts_with("0210");
}

static bool LoadBiosVersion(std::FILE* fp, u32& version, std::string& description, u32& region, std::string& zone, std::string& serial,
	std::string* romver_out = nullptr)
{
	romdir rd;
	for (u32 i = 0; i < 512 * 1024; i++)
	{
		if (std::fread(&rd, sizeof(rd), 1, fp) != 1)
			return false;

		if (std::strncmp(rd.fileName, "RESET", sizeof(rd.fileName)) == 0)
			break; /* found romdir */
	}

	s64 fileOffset = 0;
	s64 fileSize = FileSystem::FSize64(fp);
	bool foundRomVer = false;
	char romver[14 + 1] = {}; // ascii version loaded from disk.
	char extinfo[15 + 1] = {}; // ascii version loaded from disk.

	// ensure it's a null-terminated and not zero-length string
	while (rd.fileName[0] != '\0' && strnlen(rd.fileName, sizeof(rd.fileName)) != sizeof(rd.fileName))
	{
		if (std::strncmp(rd.fileName, "EXTINFO", sizeof(rd.fileName)) == 0)
		{
			s64 pos = FileSystem::FTell64(fp);
			if (FileSystem::FSeek64(fp, fileOffset + 0x10, SEEK_SET) != 0 ||
				std::fread(extinfo, 15, 1, fp) != 1 || FileSystem::FSeek64(fp, pos, SEEK_SET) != 0)
			{
				break;
			}
			serial = extinfo;
		}

		if (std::strncmp(rd.fileName, "ROMVER", sizeof(rd.fileName)) == 0)
		{

			s64 pos = FileSystem::FTell64(fp);
			if (FileSystem::FSeek64(fp, fileOffset, SEEK_SET) != 0 ||
				std::fread(romver, 14, 1, fp) != 1 || FileSystem::FSeek64(fp, pos, SEEK_SET) != 0)
			{
				break;
			}

			foundRomVer = true;
		}

		if ((rd.fileSize % 0x10) == 0)
			fileOffset += rd.fileSize;
		else
			fileOffset += (rd.fileSize + 0x10) & 0xfffffff0;

		if (std::fread(&rd, sizeof(rd), 1, fp) != 1)
			break;
	}

	fileOffset -= ((rd.fileSize + 0x10) & 0xfffffff0) - rd.fileSize;

	if (foundRomVer)
	{
		if (romver_out)
			*romver_out = romver;
		switch (romver[4])
		{
			// clang-format off
			case 'J': zone = "Japan";  region = 0;  break;
			case 'A': zone = "USA";    region = 1;  break;
			case 'E': zone = "Europe"; region = 2;  break;
			// case 'E': zone = "Oceania";region = 3;  break; // Not implemented
			case 'H': zone = "Asia";   region = 4;  break;
			// case 'E': zone = "Russia"; region = 3;  break; // Not implemented
			case 'C': zone = "China";  region = 6;  break;
			// case 'A': zone = "Mexico"; region = 7;  break; // Not implemented
			case 'T': zone = (romver[5]=='Z') ? "COH-H" : "T10K";   region = 8;  break;
			case 'X': zone = "Test";   region = 9;  break;
			case 'P': zone = "Free";   region = 10; break;
			// clang-format on
			default:
				zone.clear();
				zone += romver[4];
				region = 0;
				break;
		}
		// TODO: some regions can be detected only from rom1
		/* switch (rom1:DVDID[4])
		{
			// clang-format off
			case 'O': zone = "Oceania";region = 3;  break;
			case 'R': zone = "Russia"; region = 5;  break;
			case 'M': zone = "Mexico"; region = 7;  break;
			// clang-format on
		} */

		char vermaj[3] = {romver[0], romver[1], 0};
		char vermin[3] = {romver[2], romver[3], 0};
		const bool psx = BiosRomverIsPSX(romver);
		description = StringUtil::StdStringFromFormat("%-7s v%s.%s(%c%c/%c%c/%c%c%c%c)  %-7s %s",
			zone.c_str(),
			vermaj, vermin,
			romver[12], romver[13], // day
			romver[10], romver[11], // month
			romver[6], romver[7], romver[8], romver[9], // year!
			psx                ? "PSX" :
			(romver[5] == 'C') ? "Console" :
			(romver[5] == 'D') ? "Devel" :
			                     "",
			serial.c_str());

		version = static_cast<u32>(strtol(vermaj, (char**)NULL, 0) << 8);
		version |= strtol(vermin, (char**)NULL, 0);

		Console.WriteLn("BIOS Found: %s", description.c_str());
	}
	else
		return false;

	if (fileSize < (int)fileOffset)
	{
		description += StringUtil::StdStringFromFormat(" %d%%", (((int)fileSize * 100) / (int)fileOffset));
		// we force users to have correct bioses,
		// not that lame scph10000 of 513KB ;-)
	}

	return true;
}

static void ChecksumIt(u32& result, u32 offset, u32 size)
{
	const u8* srcdata = &BiosRom[offset];
	pxAssume((size & 3) == 0);
	for (size_t i = 0; i < size / 4; ++i)
		result ^= reinterpret_cast<const u32*>(srcdata)[i];
}

// Attempts to load a BIOS rom sub-component, by trying multiple combinations of base
// filename and extension.  The bios specified in the user's configuration is used as
// the base.
//
// Parameters:
//   ext - extension of the sub-component to load. Valid options are rom1 and rom2.
//
FileSystem::ManagedCFilePtr OpenBiosCompanionFile(const char* ext, std::string* path)
{
	// Try first a basic extension concatenation (normally results in something like name.bin.rom1),
	// then the name properly extensioned (name.rom1). The case of the extension may differ (PSX dumps use .ROM1).
	if (BiosPath.empty())
		return {};
	for (const std::string& name : {StringUtil::StdStringFromFormat("%s.%s", BiosPath.c_str(), ext), Path::ReplaceExtension(BiosPath, ext)})
	{
		FileSystem::ManagedCFilePtr fp = FileSystem::OpenManagedCFileTryIgnoreCase(name.c_str(), "rb");
		if (fp)
		{
			if (path)
				*path = name;
			return fp;
		}
	}
	return {};
}

std::string GetBiosFolderFilePath(const std::string& name)
{
	if (name.empty() || Path::IsAbsolute(name))
		return name;
	return Path::Combine(EmuFolders::Bios, name);
}

FileSystem::ManagedCFilePtr OpenBiosFileSetting(const std::string& setting, const char* ext, std::string* path)
{
	if (setting.empty())
		return OpenBiosCompanionFile(ext, path);
	if (setting == BIOS_FILE_NONE)
		return {};

	std::string name = GetBiosFolderFilePath(setting);
	FileSystem::ManagedCFilePtr fp = FileSystem::OpenManagedCFileTryIgnoreCase(name.c_str(), "rb");
	if (!fp)
		Console.Error("BIOS: can't open '%s' (%s).", name.c_str(), ext);
	else if (path)
		*path = std::move(name);
	return fp;
}

static void LoadExtraRom(const char* ext, u32 offset, u32 size, const std::string& setting = {})
{
	FileSystem::ManagedCFilePtr fp = OpenBiosFileSetting(setting, ext);

	const s64 filesize = fp ? FileSystem::FSize64(fp.get()) : 0;
	if (filesize <= 0)
	{
		Console.WriteLn(Color_Gray, "BIOS %s module not found, skipping...", ext);
		return;
	}

	BiosRom.resize(offset + size);

	if (std::fread(&BiosRom[offset], static_cast<size_t>(std::min<s64>(size, filesize)), 1, fp.get()) != 1)
	{
		Console.Warning("BIOS Warning: %s could not be read (permission denied?)", ext);
		return;
	}
	// Checksum for ROM1, ROM2?  Rama says no, Gigaherz says yes.  I'm not sure either way.  --air
	//ChecksumIt( BiosChecksum, dest );
}

static void LoadIrx(const std::string& filename, u8* dest, size_t maxSize)
{
	auto fp = FileSystem::OpenManagedCFile(filename.c_str(), "rb");
	if (fp)
	{
		const s64 filesize = FileSystem::FSize64(fp.get());
		const s64 readSize = std::min(filesize, static_cast<s64>(maxSize));
		if (std::fread(dest, readSize, 1, fp.get()) == 1)
			return;
	}

	Console.Warning("IRX Warning: %s could not be read", filename.c_str());
	return;
}

static std::string FindBiosImage()
{
	Console.WriteLn("Searching for a BIOS image in '%s'...", EmuFolders::Bios.c_str());

	FileSystem::FindResultsArray results;
	if (!FileSystem::FindFiles(EmuFolders::Bios.c_str(), "*", FILESYSTEM_FIND_FILES, &results))
		return std::string();

	u32 version, region;
	std::string description, zone;
	for (const FILESYSTEM_FIND_DATA& fd : results)
	{
		if (fd.Size < MIN_BIOS_SIZE || fd.Size > MAX_BIOS_SIZE)
			continue;

		if (IsBIOS(fd.FileName.c_str(), version, description, region, zone))
		{
			Console.WriteLn("Using BIOS '%s' (%s %s)", fd.FileName.c_str(), description.c_str(), zone.c_str());
			return std::move(fd.FileName);
		}
	}

	Console.Error("Unable to auto locate a BIOS image");
	return std::string();
}

bool IsBIOS(const char* filename, u32& version, std::string& description, u32& region, std::string& zone, std::string* romver)
{
	std::string serial;
	const auto fp = FileSystem::OpenManagedCFile(filename, "rb");
	if (!fp)
		return false;

	// FPS2BIOS is smaller and of variable size
	//if (inway.Length() < 512*1024) return false;
	return LoadBiosVersion(fp.get(), version, description, region, zone, serial, romver);
}

std::string ReadBiosRomFile(const char* bios_path, const char* name)
{
	const std::optional<std::vector<u8>> data = FileSystem::ReadBinaryFile(bios_path);
	if (!data.has_value())
		return {};

	// The ROM directory starts with the entry of RESET, the first file. Files are aligned to 16 bytes.
	const u8* const begin = data->data();
	const size_t size = data->size();
	static constexpr char reset[10] = "RESET";
	size_t dir = 0;
	while (dir + sizeof(romdir) <= size && std::memcmp(begin + dir, reset, sizeof(reset)) != 0)
		dir += 16;
	size_t offset = 0;
	for (; dir + sizeof(romdir) <= size && begin[dir] != 0; dir += sizeof(romdir))
	{
		romdir rd;
		std::memcpy(&rd, begin + dir, sizeof(rd));
		if (std::strncmp(rd.fileName, name, sizeof(rd.fileName)) == 0)
		{
			if (offset + rd.fileSize > size)
				break;
			return std::string(reinterpret_cast<const char*>(begin + offset), rd.fileSize);
		}
		offset += (rd.fileSize + 15) & ~15u;
	}
	return {};
}

bool IsBIOSAvailable(const std::string& full_path)
{
	// We can't use EmuConfig here since it may not be loaded yet.
	if (!full_path.empty() && FileSystem::FileExists(full_path.c_str()))
		return true;

	// No bios configured or the configured name is missing, check for one in the BIOS directory.
	const std::string auto_path(FindBiosImage());
	return !auto_path.empty() && FileSystem::FileExists(auto_path.c_str());
}

// Loads the configured bios rom file into PS2 memory.  PS2 memory must be allocated prior to
// this method being called.
//
// Remarks:
//   This function does not fail if rom1 or rom2 files are missing, since none are
//   explicitly required for most emulation tasks.
//
// Exceptions:
//   BadStream - Thrown if the primary bios file (usually .bin) is not found, corrupted, etc.
//
bool LoadBIOS(bool prefer_arcade_bios, const std::string& override_path)
{
	pxAssertMsg(eeMem->ROM, "PS2 system memory has not been initialized yet.");

	BiosIsPSX = false;
	std::string path;
	if (!override_path.empty())
	{
		if (!FileSystem::FileExists(override_path.c_str()))
		{
			Console.Error("BIOS '%s' given on the command line does not exist.", override_path.c_str());
			return false;
		}
		path = override_path;
	}
	else if (prefer_arcade_bios)
	{
		path = EmuConfig.FullpathToArcadeBios();
		u32 bios_version, bios_region;
		std::string bios_description, bios_zone;
		if (path.empty() || !FileSystem::FileExists(path.c_str()) || !IsBIOS(path.c_str(), bios_version, bios_description, bios_region, bios_zone))
		{
			if (path.empty())
				Console.Warning("No Arcade BIOS configured, falling back to retail BIOS selection.");
			else
			{
				Console.Warning("Configured Arcade BIOS '%s' is missing or invalid, falling back to retail BIOS selection.",
					EmuConfig.BaseFilenames.ArcadeBios.c_str());
			}

			path.clear();
		}
	}

	if (path.empty())
		path = EmuConfig.FullpathToBios();
	if (path.empty() || !FileSystem::FileExists(path.c_str()))
	{
		if (!path.empty())
		{
			Console.Warning("Configured BIOS '%s' does not exist, trying to find an alternative.",
				EmuConfig.BaseFilenames.Bios.c_str());
		}

		path = FindBiosImage();
		if (path.empty())
			return false;
	}

	auto fp = FileSystem::OpenManagedCFile(path.c_str(), "rb");
	if (!fp)
		return false;

	const s64 filesize = FileSystem::FSize64(fp.get());
	if (filesize <= 0)
		return false;

	BiosRomver.clear();
	LoadBiosVersion(fp.get(), BiosVersion, BiosDescription, BiosRegion, BiosZone, BiosSerial, &BiosRomver);
	BiosIsPSX = BiosRomverIsPSX(BiosRomver);
	if (const ConsoleModels::Model* model = ConsoleModels::FindModel(BiosRomver))
	{
		Console.WriteLn("BIOS: %s console %s (MechaCon %s, firmware %s).", ConsoleModels::GetKindName(model->kind), model->models,
			model->mecha_chip, model->mecha_firmware);
	}
	if (GetHardwareProfile() != HardwareProfile::Retail)
		Console.WriteLn("BIOS: hardware profile %s.", GetHardwareProfileName(GetHardwareProfile()));

	BiosRom.resize(Ps2MemSize::Rom);

	if (FileSystem::FSeek64(fp.get(), 0, SEEK_SET) ||
		std::fread(BiosRom.data(), static_cast<size_t>(std::min<s64>(Ps2MemSize::Rom, filesize)), 1, fp.get()) != 1)
	{
		return false;
	}

	// If file is less than 2mb it doesn't have an OSD (Devel consoles)
	// So skip HLEing OSDSys Param stuff
	if (filesize < 2465792)
		NoOSD = true;
	else
		NoOSD = false;

	BiosChecksum = 0;
	ChecksumIt(BiosChecksum, 0, Ps2MemSize::Rom);
	BiosPath = std::move(path);

	//injectIRX("host.irx");	//not fully tested; still buggy

	LoadExtraRom("rom1", Ps2MemSize::Rom, Ps2MemSize::Rom1, EmuConfig.Security.DvdRomFile);
	LoadExtraRom("rom2", Ps2MemSize::Rom + Ps2MemSize::Rom1, Ps2MemSize::Rom2);
	return true;
}

void CopyBIOSToMemory()
{
	if (BiosRom.size() >= Ps2MemSize::Rom)
	{
		std::memcpy(eeMem->ROM, BiosRom.data(), sizeof(eeMem->ROM));
		if (BiosRom.size() >= (Ps2MemSize::Rom + Ps2MemSize::Rom1))
		{
			std::memcpy(eeMem->ROM1, BiosRom.data() + Ps2MemSize::Rom, sizeof(eeMem->ROM1));
			if (BiosRom.size() >= (Ps2MemSize::Rom + Ps2MemSize::Rom1 + Ps2MemSize::Rom2))
				std::memcpy(eeMem->ROM2, BiosRom.data() + Ps2MemSize::Rom + Ps2MemSize::Rom1, sizeof(eeMem->ROM2));
		}
	}

	if (EmuConfig.CurrentIRX.length() > 3)
		LoadIrx(EmuConfig.CurrentIRX, &eeMem->ROM[0x3C0000], sizeof(eeMem->ROM) - 0x3C0000);

	CurrentBiosInformation.eeThreadListAddr = 0;
}
