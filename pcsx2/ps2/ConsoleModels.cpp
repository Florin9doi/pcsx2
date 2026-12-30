// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "ps2/ConsoleModels.h"

#include "common/FileSystem.h"
#include "common/MD5Digest.h"
#include "common/StringUtil.h"

#include <algorithm>
#include <iterator>
#include <cstdio>

namespace ConsoleModels
{
	using enum Kind;
	using enum MechaCpu;

	// Sources: psdevwiki (MechaCon, firmware revisions and chip labels) and the ROMVERs of BIOS dumps of known consoles.
	// Several versions per BIOS where the consoles were made with more than one MechaCon. Needs proper checking against
	// more consoles, the entries with notes are guesses.
	static const std::vector<Model> s_models = {
		// clang-format off
		{"0100JC20000117", Fat, 0, "SCPH-10000", "A", SPC970, "CXP101064, CXP102064", "1.02_0 1.08_0", nullptr},
		{"0100JD20000117", Fat, MODEL_DEVKIT, "DTL-H10000, DTL-T10000", "A", SPC970, "CXP101064, CXP102064", "1.03_0 1.07_0", nullptr},
		{"0101JC20000217", Fat, 0, "SCPH-10000, SCPH-15000", "A", SPC970, "CXP102064", "1.08_0 2.00_0 2.02_0", nullptr},
		{"0101JD20000217", Fat, MODEL_DEVKIT, "DTL-H10000, DTL-T10000H, DTL-T15000", "A", SPC970, "CXP102064", "1.07_0 1.07_128 1.09_0", nullptr},
		{"0110AC20000727", Fat, 0, "SCPH-30001", "B", SPC970, "CXP102064", "2.04_1", nullptr},
		{"0110AD20000727", Fat, MODEL_DEVKIT, "DTL-H30001", "B", SPC970, "CXP102064", "2.05_1 2.07_1 2.07_129", nullptr},
		{"0120AC20000902", Fat, 0, "SCPH-30001", "C", SPC970, "CXP102064", "2.04_1 2.06_1", nullptr},
		{"0120EC20000902", Fat, 0, "SCPH-30002, SCPH-30003, SCPH-30004", "C", SPC970, "CXP102064", "2.04_2 2.04_3 2.06_2 2.06_3", nullptr},
		{"0120ED20000902", Fat, MODEL_DEVKIT, "DTL-H30002, DTL-H30102", "B", SPC970, "CXP102064", "2.05_1 2.07_1 2.07_129", nullptr},
		{"0120JC20001027", Fat, 0, "SCPH-18000", "A+, AB", SPC970, "CXP102064", "2.02_0", nullptr},
		{"0150AC20001228", Fat, 0, "SCPH-30001, SCPH-35001", "C, D", SPC970, "CXP102064", "2.06_1 2.12_1 2.14_1 2.16_1", nullptr},
		{"0150AD20001228", Fat, MODEL_DEVKIT, "DTL-H30101", "B, D", SPC970, "CXP102064", "2.07_129 2.13_129", nullptr},
		{"0150EC20001228", Fat, 0, "SCPH-30002/3/4, SCPH-35002/3/4", "C, D", SPC970, "CXP102064", "2.06_2 2.06_3 2.12_2 2.12_3 2.14_2 2.14_3", nullptr},
		{"0150ED20001228", Fat, MODEL_DEVKIT, "DTL-H30102", "B, D", SPC970, "CXP102064", "2.07_129 2.13_129", nullptr},
		{"0150JC20010118", Fat, 0, "SCPH-30000, SCPH-35000", "D", SPC970, "CXP102064", "2.12_0 2.14_0", nullptr},
		{"0150JD20010118", Fat, MODEL_DEVKIT, "DTL-H30000", "D", SPC970, "CXP102064", "2.13_0", nullptr},
		{"0160AC20010427", Fat, 0, "SCPH-30001 R", "F", SPC970, "CXP103049", "3.00_1", nullptr},
		{"0160AC20010704", Fat, 0, "SCPH-30001 R", "F", SPC970, "CXP103049", "3.00_1 3.02_1", nullptr},
		{"0160AC20011004", Fat, 0, "SCPH-30001 R", "F", SPC970, "CXP103049", "3.02_1", nullptr},
		{"0160AC20020207", Fat, 0, "SCPH-39001", "G", SPC970, "CXP103049", "3.06_1", nullptr},
		{"0160AC20020319", Fat, 0, "SCPH-39001, SCPH-39010", "G", SPC970, "CXP103049", "3.06_1", nullptr},
		{"0160EC20010704", Fat, 0, "SCPH-30002/3/4 R", "F", SPC970, "CXP103049", "3.00_2 3.00_3 3.02_2 3.02_3", nullptr},
		{"0160EC20011004", Fat, 0, "SCPH-30002/3/4 R", "F", SPC970, "CXP103049", "3.02_2 3.02_3", nullptr},
		{"0160EC20020319", Fat, 0, "SCPH-39002/3/4", "G", SPC970, "CXP103049", "3.06_2 3.06_3", nullptr},
		{"0160EC20020426", Fat, 0, "SCPH-39002/3/4, SCPH-39008", "G", SPC970, "CXP103049", "3.06_2 3.06_3 3.06_5", nullptr},
		{"0160HC20010730", Fat, 0, "SCPH-30005/6/7 R", "F", SPC970, "CXP103049", "3.04_4", nullptr},
		{"0160HC20020426", Fat, 0, "SCPH-39005/6/7", "G", SPC970, "CXP103049", "3.06_4 3.08_4", nullptr},
		{"0160JC20010427", Fat, 0, "SCPH-30000", "D, F", SPC970, "CXP102064, CXP103049", "2.14_0 3.02_0", nullptr},
		{"0160JC20020426", Fat, 0, "SCPH-37000, SCPH-39000", "G", SPC970, "CXP103049", "3.06_0 3.08_0", nullptr},
		{"0170AC20030325", Fat, 0, "SCPH-50001", "H", Dragon, "CXR706080", "5.00 5.02 5.04", nullptr},
		{"0170AD20030325", Fat, MODEL_DEVKIT, "DTL-H50001", "H", Dragon, "CXR706080", "5.01 5.05", nullptr},
		{"0170EC20030227", Fat, 0, "SCPH-50002/3/4", "H", Dragon, "CXR706080", "5.00 5.02 5.04", nullptr},
		{"0170ED20030227", Fat, MODEL_DEVKIT, "DTL-H50002", "H", Dragon, "CXR706080", "5.01 5.05", nullptr},
		{"0170JC20030206", Fat, 0, "SCPH-50000, SCPH-55000", "H", Dragon, "CXR706080", "5.00 5.02 5.04", nullptr},
		{"0180CD20030224", Fat, MODEL_DEVKIT, "DTL-H50009", "H", Dragon, "CXR706080", "5.01 5.05", "Version 1.80 but not a PSX BIOS. The firmware is assumed."},
		{"0180JC20031028", PSX, MODEL_DESR, "DESR-5000, DESR-5100, DESR-7000, DESR-7100", "XPD-001", Dragon, "CXR706080-702GG", "5.10", nullptr},
		{"0190AC20030623", Fat, 0, "SCPH-50001", "H, I", Dragon, "CXR706080", "5.04 5.06", nullptr},
		{"0190AC20040329", Fat, 0, "SCPH-50001, SCPH-50010", "J", Dragon, "CXR706080", "5.06mx 5.12", "5.06mx only in Mexican consoles."},
		{"0190CC20030623", Fat, 0, "SCPH-50009", "H, I, J", Dragon, "CXR706080", "5.04 5.06 5.12", nullptr},
		{"0190EC20030623", Fat, 0, "SCPH-50002/3/4", "H, I", Dragon, "CXR706080", "5.04 5.06", nullptr},
		{"0190EC20030822", Fat, 0, "SCPH-50002/3/4", "I, J", Dragon, "CXR706080", "5.06 5.12", nullptr},
		{"0190HC20030623", Fat, 0, "SCPH-50005/6/7", "H, I, J", Dragon, "CXR706080", "5.04 5.06 5.12", nullptr},
		{"0190JC20030623", Fat, 0, "SCPH-55000", "H, I", Dragon, "CXR706080", "5.04 5.06", nullptr},
		{"0190JC20030822", Fat, 0, "SCPH-50000", "I, J", Dragon, "CXR706080", "5.06 5.12", nullptr},
		{"0190RC20030623", Fat, 0, "SCPH-50008", "H, I, J", Dragon, "CXR706080", "5.04 5.06 5.12", nullptr},
		{"0200AC20040614", Slim, MODEL_SLIM, "SCPH-70001, SCPH-70011, SCPH-70012", "K", Dragon, "CXR716080", "6.00 6.02 6.04", nullptr},
		{"0200EC20040614", Slim, MODEL_SLIM, "SCPH-70002/3/4/8", "K", Dragon, "CXR716080", "6.00 6.02 6.04", nullptr},
		{"0200EC20041105", Fat, 0, "SCPH-50004", "J", Dragon, "CXR706080", "5.12", "Late fat units, the firmware is assumed."},
		{"0200HC20040614", Slim, MODEL_SLIM, "SCPH-70005/6/7", "K", Dragon, "CXR716080", "6.00 6.02 6.04", nullptr},
		{"0200JC20040614", Slim, MODEL_SLIM, "SCPH-70000", "K", Dragon, "CXR716080", "6.00 6.02 6.04", nullptr},
		{"0210JC20040917", PSX, MODEL_DESR, "DESR-5500, DESR-5700, DESR-7500, DESR-7700", "XPD-005", Dragon, "CXR706080-703GG", "5.14", nullptr},
		{"0220?C20050620", Slim, MODEL_SLIM, "SCPH-75000 to SCPH-75008", "L", Dragon, "CXR716080", "6.06", nullptr},
		{"0220?D20050620", Slim, MODEL_SLIM | MODEL_DEVKIT, "DTL-H75000", "L", Dragon, "CXR716080", "6.06", nullptr},
		{"0220?C20060210", Slim, MODEL_SLIM, "SCPH-77000 to SCPH-77008", "M", Dragon, "CXR716080", "6.10", nullptr},
		{"0220?C20060905", Slim, MODEL_SLIM, "SCPH-79000 to SCPH-79008, SCPH-90000 to SCPH-90008", "N, P", Dragon, "CXR726080", "6.12", nullptr},
		{"0220?D20060905", Slim, MODEL_SLIM | MODEL_DEVKIT, "DTL-H90000", "N", Dragon, "CXR726080", "6.12", nullptr},
		{"0230?C20080220", Slim, MODEL_SLIM, "SCPH-90000 to SCPH-90008", "P, R", Dragon, "CXR726080", "6.12", nullptr},
		{"0250?C20100415", TV, MODEL_SLIM, "KDL-22PX300", "-", Dragon, "CXR726080", "6.12", nullptr},
		// Namco System 246/256 and Konami Python 1 all use the same arcade MechaCon.
		{"????TZ????????", Arcade, 0, "COH-H", "-", SPC970, "CXP102064-651R", "2.04_10", nullptr},
		// clang-format on
	};

	// MD5 of the dumps, versions and chip labels from psdevwiki.
	static constexpr MechaFirmware s_firmwares[] = {
		// clang-format off
		{"de2460c124508e4bf3c88d4f0ec5227c", "1.02_0", "CXP101064-605R"},
		{"484bfc310a583db74ee91d0437175dee", "1.03_0", "CXP101064-602R"},
		{"5b1770360139c2607137701408a745fe", "1.08_0", "CXP102064-002R"},
		{"9f32a7e7eb57bbbe594e8e951666cbaf", "1.09_0", "CXP102064-751R"},
		{"b81c1ec87f2f9841c0c13bb45a818471", "2.00_0", "CXP102064-004R"},
		{"68d725ba0988abf804d8ff5589b3d30c", "2.02_0", "CXP102064-005R"},
		{"8cb8d51fbd7219614213ff03edf90dcf", "2.04_1", "CXP102064-101R"},
		{"95b9d305de825681404e413855ac13a3", "2.04_2", "CXP102064-201R"},
		{"dc6afc62cf67831097b9ff9a401af724", "2.04_3", "CXP102064-301R"},
		{"1a2297cfb50742aabc10ac4c97de1a6c", "2.04_10", "CXP102064-651R"},
		{"c6b665d76878ee81a0754eba2c176ff9", "2.06_1", "CXP102064-102R"},
		{"a2f28f84cce2567fe1fea3ae88c7a616", "2.06_2", "CXP102064-202R"},
		{"7705dffadc905f4104d1f1a1490275b1", "2.12_0", "CXP102064-007R"},
		{"d33c36a66d46842844f5bbfa428c9b28", "2.12_1", "CXP102064-103R"},
		{"7d493a81109b5b60710c28bf5191e98a", "2.12_2", "CXP102064-203R"},
		{"2358bccb68c31a6ae5f87e80747f11c0", "2.13_129", "CXP102064-705R"},
		{"052de655fe1dfec935ecbdfe00fdeaa1", "2.14_0", "CXP102064-008R"},
		{"5cbe03515bddef594cea69339842c645", "2.14_1", "CXP102064-104R"},
		{"72166da44d3d46d725c2733a43847eb7", "3.00_1", "CXP103049-101GG"},
		{"241288cbcfc98ae2535d163cefcc973f", "3.00_2", "CXP103049-201GG"},
		{"1d00ce7a7cb33bca3a2328a9926bdb14", "3.00_3", "CXP103049-301GG"},
		{"fc8f3ac91689a5265a839c8a513ac4d4", "3.02_0", "CXP103049-001GG"},
		{"440dd9e6cc179ccc5fdae31b8df79541", "3.02_1", "CXP103049-102GG"},
		{"90027eb550609cbae43b68b2db0e7657", "3.02_2", "CXP103049-202GG"},
		{"b007212aaf85cd14c6a2bb50bfacf1f5", "3.04_4", "CXP103049-401GG"},
		{"40f6ff03a905f73152d83793b941fc60", "3.06_0", "CXP103049-002GG"},
		{"b19cac445fe789f3aeb2035259fe7ecb", "3.06_1", "CXP103049-103GG"},
		{"07bc44c5af2bd4ce84ddc21493da6bfe", "3.06_2", "CXP103049-203GG"},
		{"f6f733aa90718ad419f7988c96054044", "3.06_3", "CXP103049-303GG"},
		{"34ab767ae8e9cfc4c88113f61bf66c69", "3.06_5", "CXP103049-501GG"},
		{"88d166499b275e6ff301244043a6c835", "3.08", "CXP103049-003GG, CXP103049-403GG"}, // the same for Japan and Asia
		{"bf49d6eb0d14cd7f4abdbe594cafcc13", "5.00", "CXR706080-101GG"},
		{"2955a5c506658be45844865b45558ada", "5.02", "CXR706080-102GG"},
		{"9d97917f3ba788ba96e094f57fbead71", "5.04", "CXR706080-103GG"},
		{"bef2017a8a009a79f3eff4c24471ea0a", "5.06", "CXR706080-104GG"},
		{"eeedc18b86220156adea76a7eb972fd9", "5.06mx", "CXR706080-106GG"},
		{"c6f43101a1bdd22ade542253d027d660", "5.10", "CXR706080-702GG"},
		{"bdbe5447fc993b8b8bd38dc5bd198c51", "5.12", "CXR706080-105GG"},
		{"c30be2477be6b9a960bb0d9e32214ea4", "5.14", "CXR706080-703GG"},
		{"ce59c77d0d312e243c67288c3ddcad19", "6.00", "CXR716080-101GG"},
		{"9cbc8b6b4149b9f37481a607a4086c26", "6.02", "CXR716080-102GG"},
		{"0cf618336ed3ed9bb6e8269e40d6e0b4", "6.04", "CXR716080-103GG"},
		{"d20dbc9fdc774974002c626a948a479b", "6.06", "CXR716080-104GG"},
		{"e44d0183e2d4addd2284e54de252b254", "6.10", "CXR716080-106GG"},
		{"52f6b4848d1afabed8f9fab427127944", "6.12", "CXR726080-301GB"},
		// clang-format on
	};

	static constexpr u32 DRAGON_ROM_SIZE = 0x44000;
	static constexpr u32 SPC970_ROM_SIZE = 0x40000; // CXP103049 dumps are often cut to 0x30000

	static bool RomverMatches(std::string_view pattern, std::string_view romver)
	{
		if (pattern.size() != romver.size())
			return false;
		for (size_t i = 0; i < pattern.size(); i++)
		{
			if (pattern[i] != '?' && pattern[i] != romver[i])
				return false;
		}
		return true;
	}

	const Model* FindModel(std::string_view romver, bool* guessed)
	{
		if (guessed)
			*guessed = false;
		if (romver.size() < 14)
			return nullptr;
		romver = romver.substr(0, 14);

		for (const Model& m : s_models)
		{
			if (romver == m.romver)
				return &m;
		}
		for (const Model& m : s_models)
		{
			if (std::string_view(m.romver).find('?') != std::string_view::npos && RomverMatches(m.romver, romver))
				return &m;
		}
		// Same version, region and console type, another date.
		for (const Model& m : s_models)
		{
			if (RomverMatches(std::string_view(m.romver).substr(0, 6), romver.substr(0, 6)))
			{
				if (guessed)
					*guessed = true;
				return &m;
			}
		}
		return nullptr;
	}

	const std::vector<Model>& GetModels()
	{
		return s_models;
	}

	static constexpr const char* s_kind_names[] = {"Fat", "Slim", "PSX", "TV", "Arcade", "Unknown"};
	static_assert(std::size(s_kind_names) == static_cast<size_t>(Kind::Count));

	const char* GetKindName(Kind kind)
	{
		return (kind < Kind::Count) ? s_kind_names[static_cast<size_t>(kind)] : "";
	}

	Kind GetKind(const Model* model)
	{
		return model ? model->kind : Unknown;
	}

	u32 GetFlags(const Model* model)
	{
		return model ? model->flags : 0;
	}

	EepromLayout GetEepromLayout(const Model* model, u32 bios_version)
	{
		if (model)
			return (model->mecha_cpu == Dragon) ? EepromLayout::Dragon : EepromLayout::SPC970;
		return (bios_version >= 0x146) ? EepromLayout::Dragon : EepromLayout::SPC970;
	}

	const char* GetMechaCpuName(MechaCpu cpu)
	{
		return (cpu == Dragon) ? "Dragon" : "SPC970";
	}

	bool IsMechaCpuEmulated(MechaCpu cpu)
	{
		return cpu == Dragon || cpu == SPC970;
	}

	MechaCpu GetMechaCpu(const MechaFirmware& fw)
	{
		return (fw.version[0] >= '5') ? Dragon : SPC970;
	}

	u32 GetMechaVersionNumber(std::string_view version)
	{
		// "5.06mx" -> 0x0506, "2.04_10" -> 0x0204
		const std::string_view::size_type dot = version.find('.');
		if (dot == std::string_view::npos || version.size() < dot + 3)
			return 0;
		const u32 major = StringUtil::FromChars<u32>(version.substr(0, dot)).value_or(0);
		const u32 minor = StringUtil::FromChars<u32>(version.substr(dot + 1, 2)).value_or(0);
		return (major << 8) | minor;
	}

	const MechaFirmware* IdentifyMechaFirmware(const std::string& path, MechaCpu* cpu, bool* plausible)
	{
		if (plausible)
			*plausible = false;
		auto fp = FileSystem::OpenManagedCFile(path.c_str(), "rb");
		if (!fp)
			return nullptr;
		const s64 size = FileSystem::FSize64(fp.get());
		if (size <= 0 || size > DRAGON_ROM_SIZE)
			return nullptr;

		std::vector<u8> data(static_cast<size_t>(size));
		if (std::fread(data.data(), data.size(), 1, fp.get()) != 1)
			return nullptr;

		MD5Digest md5;
		md5.Update(data.data(), static_cast<u32>(data.size()));
		u8 digest[16];
		md5.Final(digest);
		char hex[33];
		for (int i = 0; i < 16; i++)
			std::snprintf(&hex[i * 2], 3, "%02x", digest[i]);

		for (const MechaFirmware& fw : s_firmwares)
		{
			if (std::string_view(fw.md5) == hex)
			{
				if (cpu)
					*cpu = GetMechaCpu(fw);
				if (plausible)
					*plausible = true;
				return &fw;
			}
		}

		// Unknown dump: only the exact sizes of a whole ROM count.
		if (size == DRAGON_ROM_SIZE || size == SPC970_ROM_SIZE || size == 0x30000)
		{
			if (cpu)
				*cpu = (size == DRAGON_ROM_SIZE) ? Dragon : SPC970;
			if (plausible)
				*plausible = true;
		}
		return nullptr;
	}

	bool IsMechaFirmwareCompatible(const Model& model, const MechaFirmware& fw)
	{
		const std::string_view fw_version(fw.version);
		const bool fw_has_region = (fw_version.find('_') != std::string_view::npos);
		for (const std::string_view& v : StringUtil::SplitString(model.mecha_firmware, ' '))
		{
			if (v == fw_version)
				return true;
			// A build used for several regions matches each of them.
			if (!fw_has_region && v.substr(0, v.find('_')) == fw_version)
				return true;
		}
		return false;
	}

	std::vector<MechaFirmwareFile> FindMechaFirmwares(const std::string& directory)
	{
		std::vector<MechaFirmwareFile> ret;
		FileSystem::FindResultsArray files;
		if (directory.empty() || !FileSystem::FindFiles(directory.c_str(), "*", FILESYSTEM_FIND_FILES | FILESYSTEM_FIND_HIDDEN_FILES, &files))
			return ret;

		for (const FILESYSTEM_FIND_DATA& fd : files)
		{
			// Cheap check first, BIOS images and other big files are skipped without reading them.
			if (fd.Size <= 0 || fd.Size > DRAGON_ROM_SIZE)
				continue;
			MechaCpu cpu = SPC970;
			bool plausible = false;
			const MechaFirmware* fw = IdentifyMechaFirmware(fd.FileName, &cpu, &plausible);
			if (plausible)
				ret.push_back({fd.FileName, fw, cpu});
		}
		std::sort(ret.begin(), ret.end(), [](const MechaFirmwareFile& a, const MechaFirmwareFile& b) { return a.path < b.path; });
		return ret;
	}

	const MechaFirmwareFile* PickAutoMechaFirmware(const Model& model, const std::vector<MechaFirmwareFile>& files, u32 region)
	{
		// "3.06_2" -> 2, builds without a region suffix count as a match.
		const auto region_matches = [region](std::string_view version) {
			const std::string_view::size_type pos = version.find('_');
			return pos == std::string_view::npos || StringUtil::FromChars<u32>(version.substr(pos + 1)) == region;
		};
		const MechaFirmwareFile* best = nullptr;
		u32 best_version = 0;
		bool best_region = false;
		for (const MechaFirmwareFile& f : files)
		{
			if (!f.info || !IsMechaCpuEmulated(f.cpu) || !IsMechaFirmwareCompatible(model, *f.info))
				continue;
			const u32 version = GetMechaVersionNumber(f.info->version);
			const bool same_region = region_matches(f.info->version);
			if (!best || version > best_version || (version == best_version && same_region && !best_region))
			{
				best = &f;
				best_version = version;
				best_region = same_region;
			}
		}
		return best;
	}

	std::string FindAutoMechaFirmware(const Model& model, const std::string& directory, u32 region)
	{
		const std::vector<MechaFirmwareFile> files = FindMechaFirmwares(directory);
		const MechaFirmwareFile* best = PickAutoMechaFirmware(model, files, region);
		return best ? best->path : std::string();
	}
} // namespace ConsoleModels
