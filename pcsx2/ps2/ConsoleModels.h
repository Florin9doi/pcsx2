// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Types.h"

#include <string>
#include <string_view>
#include <vector>

// Which console a BIOS comes from: model numbers, chassis, the MechaCon chip and the firmware versions it shipped with.
// The table is keyed by the ROMVER of the BIOS. Add new columns to Model when more per-model details are needed.
namespace ConsoleModels
{
	enum class Kind : u8
	{
		Fat,
		Slim,
		PSX, // DESR
		TV, // Bravia KDL-22PX300
		Arcade, // COH-H (Namco System 246/256, Konami Python)
		Unknown, // not in the table
		Count
	};

	// What a model has besides the basics. Code asks for these instead of checking kinds or versions.
	enum ModelFlags : u32
	{
		MODEL_DESR = 1u << 0, // PSX hardware: XFROM, DVRP, extended memory
		MODEL_REGION_PARAMS = 1u << 1, // region parameters in the EEPROM (0x180)
		MODEL_MAC = 1u << 2, // MAC address in the EEPROM (0x198)
		MODEL_DEVKIT = 1u << 3, // DTL-H/DTL-T

		MODEL_SLIM = MODEL_REGION_PARAMS | MODEL_MAC,
	};

	constexpr u32 KindBit(Kind kind) { return 1u << static_cast<u32>(kind); }

	// The EEPROM layout follows the MechaCon.
	enum class EepromLayout : u8
	{
		SPC970,
		Dragon,
	};

	enum class MechaCpu : u8
	{
		SPC970, // CXP10xxxx, firmware 1.xx-3.xx, one build per region, runs in MechaLLE (CXP).
		Dragon, // CXR7xxxxx, firmware 5.xx/6.xx, runs in MechaLLE.
	};

	struct Model
	{
		// ROMVER of the BIOS (14 characters), '?' matches any character.
		const char* romver;
		Kind kind;
		u32 flags; // ModelFlags
		const char* models;
		const char* chassis;
		MechaCpu mecha_cpu;
		const char* mecha_chip;
		// Firmware versions found in these consoles, separated by spaces. SPC970 versions carry the region of the
		// build after an underscore (as in psdevwiki's list), "5.06mx" is the Mexican 5.06.
		const char* mecha_firmware;
		// What isn't certain about this entry, or nullptr.
		const char* notes;
	};

	struct MechaFirmware
	{
		const char* md5; // of the whole file
		const char* version; // like Model::mecha_firmware, without a region when one build is used for several
		const char* chip;
	};

	// The model for a ROMVER: an exact entry, else one with wildcards, else the first one with the same version,
	// region and type (`guessed` is set then). nullptr if nothing fits.
	const Model* FindModel(std::string_view romver, bool* guessed = nullptr);
	const std::vector<Model>& GetModels();

	const char* GetKindName(Kind kind);
	// Kind::Unknown for nullptr.
	Kind GetKind(const Model* model);
	u32 GetFlags(const Model* model);
	// Without a model: from the BIOS version, like cdvd's getNvmLayout (Dragon from 1.70 on).
	EepromLayout GetEepromLayout(const Model* model, u32 bios_version);
	const char* GetMechaCpuName(MechaCpu cpu);
	bool IsMechaCpuEmulated(MechaCpu cpu);
	MechaCpu GetMechaCpu(const MechaFirmware& fw);

	// Identifies a firmware dump by its MD5. Returns nullptr for an unknown file; `cpu` is then guessed from the size
	// (and false is returned if the size fits no MechaCon at all).
	const MechaFirmware* IdentifyMechaFirmware(const std::string& path, MechaCpu* cpu = nullptr, bool* plausible = nullptr);
	bool IsMechaFirmwareCompatible(const Model& model, const MechaFirmware& fw);

	struct MechaFirmwareFile
	{
		std::string path;
		const MechaFirmware* info; // nullptr if unknown
		MechaCpu cpu;
	};
	// All files in `directory` (not its subfolders) which look like MechaCon firmware dumps.
	std::vector<MechaFirmwareFile> FindMechaFirmwares(const std::string& directory);
	// The newest firmware in `files` which belongs to `model` and can be emulated. Of equal versions the build for
	// `region` (numbered like BiosRegion and the region byte of S 03:00) wins. nullptr if there is none.
	const MechaFirmwareFile* PickAutoMechaFirmware(const Model& model, const std::vector<MechaFirmwareFile>& files, u32 region);
	// The same for the files in `directory`. Empty if there is none.
	std::string FindAutoMechaFirmware(const Model& model, const std::string& directory, u32 region);

	// Major and minor version of a firmware version string, for sorting.
	u32 GetMechaVersionNumber(std::string_view version);
} // namespace ConsoleModels
