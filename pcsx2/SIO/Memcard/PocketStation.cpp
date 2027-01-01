// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "SIO/Memcard/PocketStation.h"
#include "SIO/Memcard/PocketStationDevice.h"
#include "SIO/Memcard/MemoryCardFile.h"
#include "SIO/Memcard/MemoryCardSlots.h"
#include "SIO/SioTypes.h"
#include "CDVD/Mecha/MechaBoard.h"
#include "ps2/BiosTools.h"
#include "Config.h"
#include "Host.h"
#include "StateWrapper.h"

#include "common/Console.h"
#include "common/FileSystem.h"
#include "common/Path.h"
#include "common/StringUtil.h"

#include "IconsFontAwesome.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <ctime>
#include <memory>
#include <mutex>
#include <vector>

// The PS2 games seen so far (Densha de Go! Shinkansen, Tokyo Bus Guide) only use 58h at boot and 5Dh around a download.
// The other commands follow psx-spx and were not tested with a game.
namespace PocketStation
{
	struct State
	{
		u16 dir_index = 0; // 0 = GUI, 1-15 = file
		u32 exec_parameter = 0;
		u32 com_flags = 0;
		u8 value_50 = 0;
		std::array<u8, 8> alarm = {};
		s64 clock_offset = 0; // seconds added to the time of the computer
	};

	static constexpr u32 COMFLAG_REJECT_BROKEN_SECTORS = 1u << 10; // set while a download runs
	static constexpr u32 COMFLAG_START_FILE = 1u << 11;

	// Kernel functions for 5Bh/5Ch, the length of their parameters and data.
	static constexpr u8 FUNC_DATE_TIME = 0x00;
	static constexpr u8 FUNC_MEMORY = 0x01;
	static constexpr u8 FUNC_ALARM = 0x02;

	static std::array<State, 8> s_state;

	static u8 ToBCD(int value)
	{
		return static_cast<u8>(((value / 10) % 10) << 4 | (value % 10));
	}

	static int FromBCD(u8 value)
	{
		return (value >> 4) * 10 + (value & 0x0F);
	}

	// day, month, year, century, second, minute, hour, day of week (1-7), all BCD
	static std::array<u8, 8> GetDateTime(const State& state)
	{
		const std::time_t now = std::time(nullptr) + static_cast<std::time_t>(state.clock_offset);
		std::tm tm = {};
#ifdef _WIN32
		localtime_s(&tm, &now);
#else
		localtime_r(&now, &tm);
#endif
		const int year = tm.tm_year + 1900;
		return {ToBCD(tm.tm_mday), ToBCD(tm.tm_mon + 1), ToBCD(year % 100), ToBCD(year / 100), ToBCD(tm.tm_sec),
			ToBCD(tm.tm_min), ToBCD(tm.tm_hour), static_cast<u8>(tm.tm_wday + 1)};
	}

	static void SetDateTime(State& state, const u8* bcd)
	{
		std::tm tm = {};
		tm.tm_mday = FromBCD(bcd[0]);
		tm.tm_mon = FromBCD(bcd[1]) - 1;
		tm.tm_year = FromBCD(bcd[3]) * 100 + FromBCD(bcd[2]) - 1900;
		tm.tm_sec = FromBCD(bcd[4]);
		tm.tm_min = FromBCD(bcd[5]);
		tm.tm_hour = FromBCD(bcd[6]);
		tm.tm_isdst = -1;
		const std::time_t when = std::mktime(&tm);
		if (when != static_cast<std::time_t>(-1))
			state.clock_offset = static_cast<s64>(when) - static_cast<s64>(std::time(nullptr));
	}

	// 5Bh (data to the console) and 5Ch (data from the console): FUNC, LEN1, parameters, LEN2, data, FFh.
	static void ExecuteFunction(State& state, bool to_host, const std::vector<u8>& in, std::vector<u8>& reply)
	{
		if (in.empty())
			return;

		const u8 func = in[0];
		u8 len1 = 0;
		switch (func)
		{
			case FUNC_MEMORY:
				len1 = 5;
				break;
			case FUNC_DATE_TIME:
			case FUNC_ALARM:
				len1 = 0;
				break;
			default:
				// Function 03h and the functions of the files (80h-FFh) run on the ARM CPU, which isn't emulated.
				Console.Warning("PocketStation: function %02Xh is not supported", func);
				break;
		}

		reply[0] = 0xFF;
		size_t pos = 1;
		if (pos < in.size())
			reply[pos++] = len1;

		const size_t params = pos;
		pos += len1;

		u8 len2 = 0;
		std::array<u8, 0x80> data = {};
		switch (func)
		{
			case FUNC_DATE_TIME:
				len2 = 8;
				if (to_host)
				{
					const std::array<u8, 8> dt = GetDateTime(state);
					std::copy(dt.begin(), dt.end(), data.begin());
				}
				break;
			case FUNC_ALARM:
				len2 = 8;
				if (to_host)
					std::copy(state.alarm.begin(), state.alarm.end(), data.begin());
				break;
			case FUNC_MEMORY:
				// The memory of the PocketStation doesn't exist here, reads give zeros and writes are lost.
				len2 = (params + 4 < in.size()) ? std::min<u8>(in[params + 4], 0x80) : 0;
				break;
			default:
				break;
		}

		if (pos < in.size())
			reply[pos++] = len2;

		const size_t data_start = pos;
		for (u32 i = 0; i < len2 && pos < in.size(); i++, pos++)
			reply[pos] = to_host ? data[i] : 0x00;

		if (pos < in.size())
			reply[pos] = 0xFF;

		if (!to_host && data_start + len2 <= in.size())
		{
			if (func == FUNC_DATE_TIME)
				SetDateTime(state, &in[data_start]);
			else if (func == FUNC_ALARM)
				std::copy(in.begin() + data_start, in.begin() + data_start + 8, state.alarm.begin());
		}
	}
} // namespace PocketStation

namespace PocketStation
{
	static void DestroyUnit(u32 combined_slot);
}

bool PocketStation::IsCommand(u8 command)
{
	return command == MemcardCommand::POCKETSTATION_SET_50 ||
		   (command >= MemcardCommand::PS1_POCKETSTATION && command <= MemcardCommand::POCKETSTATION_COMFLAGS_0);
}

void PocketStation::Reset()
{
	s_state = {};
}

void PocketStation::ResetSlot(u32 port, u32 slot)
{
	s_state[FileMcd_ConvertToSlot(port, slot) % s_state.size()] = {};
	DestroyUnit(FileMcd_ConvertToSlot(port, slot) % NUM_SLOTS);
}

void PocketStation::Command(u32 port, u32 slot, u8 command, std::deque<u8>& in_fifo, std::deque<u8>& out)
{
	State& state = s_state[FileMcd_ConvertToSlot(port, slot) % s_state.size()];
	const std::vector<u8> in(in_fifo.begin(), in_fifo.end());
	in_fifo.clear();
	std::vector<u8> reply(in.size(), 0x00);

	const auto set = [&reply](size_t index, u8 value) {
		if (index < reply.size())
			reply[index] = value;
	};
	const auto get = [&in](size_t index) -> u8 { return (index < in.size()) ? in[index] : 0; };

	switch (command)
	{
		case MemcardCommand::POCKETSTATION_SET_50:
			// The meaning is not known (psx-spx: "related to FUNC 03h").
			state.value_50 = get(0);
			set(0, 0x00);
			break;

		case MemcardCommand::PS1_POCKETSTATION: // get ID
			set(0, 0x02);
			set(1, 0x01);
			set(2, 0x01);
			break;

		case MemcardCommand::POCKETSTATION_PREPARE_EXEC:
		{
			set(0, 0x06);
			set(1, static_cast<u8>(state.dir_index >> 8));
			set(2, static_cast<u8>(state.dir_index));
			const u16 index = static_cast<u16>(get(1) << 8 | get(2));
			if (in.size() >= 7 && index != 0xFFFF)
			{
				// 0010h-FFFDh are ignored, FFFEh (clear the clock, start the GUI) only sets the GUI here.
				if (index <= 0x000F || index == 0xFFFE)
				{
					state.dir_index = (index == 0xFFFE) ? 0 : index;
					state.exec_parameter = get(3) | get(4) << 8 | get(5) << 16 | static_cast<u32>(get(6)) << 24;
					state.com_flags |= COMFLAG_START_FILE;
				}
			}
			break;
		}

		case MemcardCommand::POCKETSTATION_GET_INFO:
		{
			const std::array<u8, 8> dt = GetDateTime(state);
			const u32 serial = 0; // F_SN, its meaning is not known
			const u8 info[18] = {static_cast<u8>(state.dir_index >> 8), static_cast<u8>(state.dir_index),
				static_cast<u8>(state.com_flags & 1), static_cast<u8>((state.com_flags >> 1) & 1),
				static_cast<u8>((state.com_flags >> 3) & 1), static_cast<u8>((state.com_flags >> 2) & 1),
				static_cast<u8>(serial), static_cast<u8>(serial >> 8), static_cast<u8>(serial >> 16),
				static_cast<u8>(serial >> 24), dt[0], dt[1], dt[2], dt[3], dt[4], dt[5], dt[6], dt[7]};
			set(0, 0x12);
			for (size_t i = 0; i < std::size(info); i++)
				set(i + 1, info[i]);
			break;
		}

		case MemcardCommand::POCKETSTATION_FUNC_TO_HOST:
		case MemcardCommand::POCKETSTATION_FUNC_FROM_HOST:
			ExecuteFunction(state, command == MemcardCommand::POCKETSTATION_FUNC_TO_HOST, in, reply);
			break;

		case MemcardCommand::POCKETSTATION_DOWNLOAD:
		{
			// Value bits 16-23, flags (bit 0 = finished), duration. While the flags are 0 the kernel rejects writes to the
			// sectors of the broken sector list.
			set(0, 0x03);
			if (in.size() >= 4)
			{
				if (get(2) == 0)
					state.com_flags |= COMFLAG_REJECT_BROKEN_SECTORS;
				else
					state.com_flags &= ~COMFLAG_REJECT_BROKEN_SECTORS;
				DevCon.WriteLn("PocketStation: download %s", (get(2) & 1) ? "finished" : "started");
			}
			break;
		}

		case MemcardCommand::POCKETSTATION_COMFLAGS_123:
		{
			static constexpr u32 bits[3] = {1, 3, 2};
			set(0, 0x03);
			for (u32 i = 0; i < 3; i++)
			{
				set(i + 1, static_cast<u8>((state.com_flags >> bits[i]) & 1));
				if (i + 1 < in.size())
					state.com_flags = (state.com_flags & ~(1u << bits[i])) | (static_cast<u32>(get(i + 1) & 1) << bits[i]);
			}
			break;
		}

		case MemcardCommand::POCKETSTATION_COMFLAGS_0:
			set(0, 0x01);
			set(1, static_cast<u8>(state.com_flags & 1));
			if (in.size() >= 2)
				state.com_flags = (state.com_flags & ~1u) | (get(1) & 1);
			break;

		default:
			break;
	}

	for (const u8 value : reply)
		out.push_back(value);
}

// Emulated hardware

namespace PocketStation
{
	struct LLESlot
	{
		std::unique_ptr<Unit> unit;
		u32 port = 0;
		u32 slot = 0;
	};

	static std::array<LLESlot, NUM_SLOTS> s_lle;
	static std::vector<u8> s_bios;
	static std::string s_bios_setting; // setting and folder s_bios was loaded for
	static bool s_bios_loaded = false;

	// Written by the input thread, read on the CPU thread.
	static std::array<std::atomic<u8>, NUM_SLOTS> s_buttons = {};
	static std::array<std::atomic<bool>, NUM_SLOTS> s_eject_held = {};
	static std::array<std::atomic<bool>, NUM_SLOTS> s_eject_toggle = {};

	static std::mutex s_screen_mutex;
	static std::vector<ScreenInfo> s_screens;

	static constexpr InputBindingInfo s_bindings[] = {
		{"Up", TRANSLATE_NOOP("PocketStation", "Up"), ICON_FA_ARROW_UP, InputBindingInfo::Type::Button, BIND_UP, GenericInputBinding::Unknown},
		{"Down", TRANSLATE_NOOP("PocketStation", "Down"), ICON_FA_ARROW_DOWN, InputBindingInfo::Type::Button, BIND_DOWN, GenericInputBinding::Unknown},
		{"Left", TRANSLATE_NOOP("PocketStation", "Left"), ICON_FA_ARROW_LEFT, InputBindingInfo::Type::Button, BIND_LEFT, GenericInputBinding::Unknown},
		{"Right", TRANSLATE_NOOP("PocketStation", "Right"), ICON_FA_ARROW_RIGHT, InputBindingInfo::Type::Button, BIND_RIGHT, GenericInputBinding::Unknown},
		{"Action", TRANSLATE_NOOP("PocketStation", "Action"), ICON_FA_CIRCLE, InputBindingInfo::Type::Button, BIND_ACTION, GenericInputBinding::Unknown},
		{"Eject", TRANSLATE_NOOP("PocketStation", "Eject / Insert"), ICON_FA_EJECT, InputBindingInfo::Type::Button, BIND_EJECT, GenericInputBinding::Unknown},
	};

	static void SlotFromCombined(u32 combined, u32* port, u32* slot)
	{
		if (combined < 2)
		{
			*port = combined;
			*slot = 0;
		}
		else
		{
			*port = FileMcd_GetMtapPort(combined);
			*slot = FileMcd_GetMtapSlot(combined);
		}
	}

	static std::string GetBiosPath()
	{
		const std::string& setting = EmuConfig.Security.PocketStationBiosFile;
		if (setting == BIOS_FILE_NONE)
			return {};
		if (setting.empty())
			return FindBios(EmuFolders::Bios);
		return Path::IsAbsolute(setting) ? setting : Path::Combine(EmuFolders::Bios, setting);
	}

	static bool LoadBios()
	{
		const std::string key = EmuConfig.Security.PocketStationBiosFile + '|' + EmuFolders::Bios;
		if (s_bios_loaded && key == s_bios_setting)
			return s_bios.size() == BIOS_SIZE;

		s_bios_loaded = true;
		s_bios_setting = key;
		s_bios.clear();
		const std::string path = GetBiosPath();
		if (path.empty())
			return false;

		std::optional<std::vector<u8>> data = FileSystem::ReadBinaryFile(path.c_str());
		if (!data.has_value() || data->size() != BIOS_SIZE)
		{
			Console.Error("PocketStation: can't use the BIOS %s", path.c_str());
			return false;
		}
		s_bios = std::move(*data);
		Console.WriteLn("PocketStation: BIOS %s", path.c_str());
		return true;
	}

	static void FlushUnit(LLESlot& ls)
	{
		u32 sector;
		while (ls.unit->TakeDirtySector(&sector))
		{
			FileMcd_Save(ls.port, ls.slot, ls.unit->GetFlash() + sector * Unit::SECTOR_SIZE, sector * Unit::SECTOR_SIZE,
				Unit::SECTOR_SIZE);
		}
	}

	static void DestroyUnit(u32 combined_slot)
	{
		LLESlot& ls = s_lle[combined_slot];
		if (!ls.unit)
			return;
		FlushUnit(ls);
		ls.unit.reset();
		std::unique_lock lock(s_screen_mutex);
		s_screens.erase(std::remove_if(s_screens.begin(), s_screens.end(),
							[combined_slot](const ScreenInfo& si) { return si.combined_slot == combined_slot; }),
			s_screens.end());
	}

	static Unit* GetUnit(u32 port, u32 slot)
	{
		const u32 combined = FileMcd_ConvertToSlot(port, slot) % NUM_SLOTS;
		LLESlot& ls = s_lle[combined];
		if (McdSlots::GetCardDevice(port, slot) != McdSlots::Device::PocketStation || !LoadBios())
		{
			DestroyUnit(combined);
			return nullptr;
		}

		if (!ls.unit)
		{
			std::vector<u8> flash(Unit::FLASH_SIZE, 0xFF);
			FileMcd_Read(port, slot, flash.data(), 0, Unit::FLASH_SIZE);
			ls.unit = std::make_unique<Unit>(s_bios.data(), flash.data());
			ls.port = port;
			ls.slot = slot;
			ls.unit->SetDocked(true);
			s_eject_toggle[combined] = false;
			Console.WriteLn("PocketStation: started in slot %u", combined + 1);
		}
		return ls.unit.get();
	}
} // namespace PocketStation

void PocketStation::Shutdown()
{
	for (u32 i = 0; i < NUM_SLOTS; i++)
		DestroyUnit(i);
	s_bios_loaded = false;
	s_bios.clear();
	std::unique_lock lock(s_screen_mutex);
	s_screens.clear();
}

bool PocketStation::IsLLE(u32 port, u32 slot)
{
	return GetUnit(port, slot) != nullptr;
}

bool PocketStation::Transfer(u32 port, u32 slot, std::deque<u8>& in, std::deque<u8>& out)
{
	std::vector<u8> bytes;
	bytes.reserve(in.size() + 1);
	bytes.push_back(0x81);
	bytes.insert(bytes.end(), in.begin(), in.end());
	in.clear();
	std::vector<u8> reply(bytes.size(), 0xFF);

	Unit* unit = GetUnit(port, slot);
	u32 acked = 0;
	if (unit)
	{
		acked = unit->Transfer(bytes.data(), reply.data(), static_cast<u32>(bytes.size()));
		FlushUnit(s_lle[FileMcd_ConvertToSlot(port, slot) % NUM_SLOTS]);
	}

	out.insert(out.end(), reply.begin(), reply.end());

	// The commands of the PocketStation itself (50h, 58h-5Fh), not the reads and writes.
	if (bytes.size() >= 2 && IsCommand(bytes[1]) && bytes[1] != MemcardCommand::PS1_POCKETSTATION)
	{
		std::string line;
		for (size_t i = 1; i < bytes.size() && i < 16; i++)
			line += fmt::format(" {:02X}/{:02X}", bytes[i], reply[i]);
		DevCon.WriteLn("PocketStation: slot %u, %u of %zu bytes acknowledged:%s", FileMcd_ConvertToSlot(port, slot) + 1, acked,
			bytes.size(), line.c_str());
	}

	// The last byte never gets an /ACK.
	return acked + 1 >= bytes.size();
}

void PocketStation::Vsync(double seconds)
{
	std::vector<ScreenInfo> screens;
	for (u32 combined = 0; combined < NUM_SLOTS; combined++)
	{
		u32 port, slot;
		SlotFromCombined(combined, &port, &slot);
		Unit* unit = GetUnit(port, slot);
		if (!unit)
			continue;

		if (s_eject_toggle[combined].exchange(false))
		{
			unit->SetDocked(!unit->IsDocked());
			Host::AddIconOSDMessage(fmt::format("PocketStationEject{}", combined), ICON_FA_EJECT,
				fmt::format(unit->IsDocked() ? TRANSLATE_FS("PocketStation", "PocketStation {} inserted into its slot.") :
											   TRANSLATE_FS("PocketStation", "PocketStation {} taken out of its slot."),
					GetConfigSection(combined).substr(13)),
				Host::OSD_QUICK_DURATION);
		}

		unit->SetButtons(s_buttons[combined].load(std::memory_order_relaxed));
		unit->RunSeconds(seconds);
		FlushUnit(s_lle[combined]);

		if (screens.size() < MAX_SCREENS)
		{
			Unit::Screen scr;
			unit->GetScreen(&scr);
			screens.push_back({combined, scr.rows, scr.on, scr.led, scr.docked});
		}
	}

	std::unique_lock lock(s_screen_mutex);
	s_screens = std::move(screens);
}

std::vector<PocketStation::ScreenInfo> PocketStation::GetScreens()
{
	std::unique_lock lock(s_screen_mutex);
	return s_screens;
}

bool PocketStation::DoState(StateWrapper& sw)
{
	if (!sw.DoMarker("PocketStation"))
		return false;

	for (u32 combined = 0; combined < NUM_SLOTS; combined++)
	{
		std::vector<u8> blob;
		LLESlot& ls = s_lle[combined];
		if (sw.IsWriting() && ls.unit)
		{
			FlushUnit(ls);
			Mecha::StateStream stream(&blob);
			ls.unit->DoState(stream);
		}

		u32 size = static_cast<u32>(blob.size());
		sw.Do(&size);
		if (sw.IsReading())
			blob.resize(size);
		if (size > 0)
			sw.DoBytes(blob.data(), size);
		if (!sw.IsGood())
			return false;

		if (sw.IsReading())
		{
			u32 port, slot;
			SlotFromCombined(combined, &port, &slot);
			Unit* unit = GetUnit(port, slot);
			if (unit && size > 0)
			{
				// The flash stays the card file, like for the other memory cards.
				Mecha::StateStream stream(blob.data(), blob.size());
				unit->DoState(stream);
				if (stream.HasError())
				{
					Console.Warning("PocketStation: the state of slot %u doesn't fit, starting it again", combined + 1);
					unit->PowerOn();
					unit->SetDocked(true);
				}
			}
		}
	}

	return true;
}

bool PocketStation::IsBiosFile(const std::string& path, std::string* version)
{
	if (FileSystem::GetPathFileSize(path.c_str()) != BIOS_SIZE)
		return false;
	std::optional<std::vector<u8>> data = FileSystem::ReadBinaryFile(path.c_str());
	if (!data.has_value() || data->size() != BIOS_SIZE)
		return false;

	// Kernel version ("C061", "C110") at the end of the kernel, GUI version ("J061", "J110") at the end.
	const u8* k = data->data() + 0x1DFC;
	if (k[0] != 'C' || !std::isdigit(k[1]) || !std::isdigit(k[2]) || !std::isdigit(k[3]))
		return false;
	if (version)
		*version = std::string(reinterpret_cast<const char*>(data->data() + 0x3FFC), 4);
	return true;
}

std::string PocketStation::FindBios(const std::string& dir)
{
	FileSystem::FindResultsArray files;
	FileSystem::FindFiles(dir.c_str(), "*", FILESYSTEM_FIND_FILES | FILESYSTEM_FIND_HIDDEN_FILES, &files);
	std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.FileName < b.FileName; });

	std::string best;
	std::string best_version;
	for (const FILESYSTEM_FIND_DATA& fd : files)
	{
		std::string version;
		if (fd.Size != BIOS_SIZE || !IsBiosFile(fd.FileName, &version))
			continue;
		// The newest GUI version: J110 (retail) before J061 (prototype, some programs don't work).
		if (best.empty() || version > best_version)
		{
			best = fd.FileName;
			best_version = version;
		}
	}
	return best;
}

std::span<const InputBindingInfo> PocketStation::GetBindings()
{
	return s_bindings;
}

std::string PocketStation::GetConfigSection(u32 combined_slot)
{
	if (combined_slot < 2)
		return fmt::format("PocketStation{}", combined_slot + 1);
	return fmt::format("PocketStation{}{}", FileMcd_GetMtapPort(combined_slot) + 1,
		static_cast<char>('A' + FileMcd_GetMtapSlot(combined_slot)));
}

void PocketStation::SetBindValue(u32 combined_slot, u32 bind, float value)
{
	if (combined_slot >= NUM_SLOTS || bind >= BIND_COUNT)
		return;

	const bool pressed = value >= 0.5f;
	if (bind == BIND_EJECT)
	{
		if (pressed && !s_eject_held[combined_slot].exchange(true))
			s_eject_toggle[combined_slot] = true;
		else if (!pressed)
			s_eject_held[combined_slot] = false;
		return;
	}

	static constexpr u8 bits[] = {Unit::BUTTON_UP, Unit::BUTTON_DOWN, Unit::BUTTON_LEFT, Unit::BUTTON_RIGHT, Unit::BUTTON_ACTION};
	if (pressed)
		s_buttons[combined_slot].fetch_or(bits[bind], std::memory_order_relaxed);
	else
		s_buttons[combined_slot].fetch_and(static_cast<u8>(~bits[bind]), std::memory_order_relaxed);
}

void PocketStation::ResetBindState()
{
	for (u32 i = 0; i < NUM_SLOTS; i++)
	{
		s_buttons[i] = 0;
		s_eject_held[i] = false;
	}
}
