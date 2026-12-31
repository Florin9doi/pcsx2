// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "SIO/Memcard/PocketStation.h"
#include "SIO/Memcard/MemoryCardFile.h"
#include "SIO/SioTypes.h"

#include "common/Console.h"

#include <algorithm>
#include <array>
#include <ctime>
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
