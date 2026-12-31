// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "SIO/GameStudio/GameStudio.h"
#include "SIO/GameStudio/GBCart.h"
#include "SIO/Memcard/MemoryCardSlots.h"

#include "Config.h"

#include "common/Console.h"
#include "common/FileSystem.h"
#include "common/Path.h"

#include <algorithm>
#include <cstring>
#include <optional>
#include <vector>

// The disc (v1.03a) sends all bytes with their bits reversed, the values here are the ones before that. A command is one
// transfer: 41h, command, parameters. Blocks follow in transfers of 100h bytes. The code of the disc
// also has 03h and 04h (3 bytes, one byte as answer), but it never calls them and their meaning is not known.
namespace GameStudio
{
	static constexpr u8 DEVICE_CARTRIDGE = 0x41;
	static constexpr u8 DEVICE_DATEL = 0x75; // answered by all Datel devices for the memory card slot

	enum Command : u8
	{
		CMD_SET_ADDRESS = 0x00, // address (16 bit, low byte first)
		CMD_READ_BYTE = 0x01, // address, the answer is in the last byte
		CMD_WRITE_BYTE = 0x02, // address, value
		CMD_READ_100 = 0x05,
		CMD_READ_2000 = 0x06,
		CMD_READ_4000 = 0x07,
		CMD_WRITE_100 = 0x0A,
		CMD_GET_VERSION = 0x0F,
		CMD_FLASH_GET_ID = 0x11,
		CMD_FLASH_ERASE = 0x12,
		CMD_FLASH_SET_BANK = 0x13, // bank
		CMD_FLASH_PROGRAM_4000 = 0x14,
	};

	enum class Phase : u8
	{
		Command,
		Read,
		Write,
		Program,
	};

	struct State
	{
		GBCart cart;
		std::string rom_path;
		std::string mode;
		std::string save_path;
		bool inserted = false;
		bool writable = false; // false if the file of a flash cartridge exists, but isn't one

		Phase phase = Phase::Command;
		u8 port = 0;
		u16 address = 0;
		u32 remaining = 0;
		u8 flash_bank = 0;
		std::vector<u8> flash_data;
	};

	static State s_state;

	static constexpr u8 ReverseBits(u8 value)
	{
		value = static_cast<u8>((value >> 4) | (value << 4));
		value = static_cast<u8>(((value & 0xCC) >> 2) | ((value & 0x33) << 2));
		return static_cast<u8>(((value & 0xAA) >> 1) | ((value & 0x55) << 1));
	}

	static bool IsFlashMode();
	static void InsertCart();
	static void WriteSave();
	static void WriteFlash();
	static void StartBlock(Phase phase, u8 port, u32 size);
	static void HandleBlock(const std::vector<u8>& data, std::vector<u8>& reply);
	static void HandleDatelCommand(const std::vector<u8>& data, std::vector<u8>& reply);
	static void HandleCartCommand(u8 port, const std::vector<u8>& data, std::vector<u8>& reply);
} // namespace GameStudio

bool GameStudio::IsFlashMode()
{
	return McdSlots::GetGameStudioMode() == "games-to-go";
}

bool GameStudio::IsEnabled()
{
	return IsFlashMode() || McdSlots::GetGameStudioMode() == "normal";
}

void GameStudio::InsertCart()
{
	const std::string& path = EmuConfig.Mcd[0].gameStudioFile;
	const std::string mode(McdSlots::GetGameStudioMode());
	if (s_state.inserted && s_state.rom_path == path && s_state.mode == mode)
		return;

	WriteSave();
	s_state = State();
	s_state.inserted = true;
	s_state.rom_path = path;
	s_state.mode = mode;

	// The largest GB ROM has 8 MB.
	const s64 max_size = IsFlashMode() ? GBCart::FLASH_SIZE : 8 * _1mb;
	std::optional<std::vector<u8>> rom;
	if (!path.empty() && FileSystem::GetPathFileSize(path.c_str()) <= max_size)
		rom = FileSystem::ReadBinaryFile(path.c_str());

	std::optional<std::vector<u8>> save;
	if (!rom.has_value())
	{
		// A new flash cartridge is empty, its file is created when something gets written.
		s_state.writable = IsFlashMode() && !path.empty() && !FileSystem::FileExists(path.c_str());
		if (s_state.writable)
			Console.WriteLn("Game Studio: '%s' doesn't exist, using an empty flash cartridge", path.c_str());
		else
			Console.Error("Game Studio: Failed to read the cartridge file '%s'", path.c_str());
		rom.emplace();
	}
	else if (IsFlashMode())
	{
		s_state.writable = true;
	}
	else
	{
		// Kept with the memory cards. An existing save of another emulator next to the ROM is only read.
		const std::string save_name = std::string(Path::GetFileTitle(path)) + ".sav";
		s_state.save_path = Path::Combine(EmuFolders::MemoryCards, save_name);
		const std::string other_save_path = Path::Combine(Path::GetDirectory(path), save_name);
		if (FileSystem::FileExists(s_state.save_path.c_str()))
			save = FileSystem::ReadBinaryFile(s_state.save_path.c_str());
		else if (FileSystem::FileExists(other_save_path.c_str()))
			save = FileSystem::ReadBinaryFile(other_save_path.c_str());
	}

	s_state.cart.Insert(std::move(rom.value()), save.has_value() ? std::span<const u8>(save.value()) : std::span<const u8>(), IsFlashMode());
	Console.WriteLn("Game Studio: %s %s", IsFlashMode() ? "Games-to-Go cartridge" : "Cartridge", s_state.cart.GetDescription().c_str());
}

void GameStudio::WriteSave()
{
	if (!s_state.cart.IsSaveDirty() || s_state.save_path.empty())
		return;

	const std::vector<u8> save = s_state.cart.GetSave();
	if (FileSystem::WriteBinaryFile(s_state.save_path.c_str(), save.data(), save.size()))
		Console.WriteLn("Game Studio: Wrote the cartridge RAM to '%s'", s_state.save_path.c_str());
	else
		Console.Error("Game Studio: Failed to write the cartridge RAM to '%s'", s_state.save_path.c_str());
	s_state.cart.ClearSaveDirty();
}

void GameStudio::WriteFlash()
{
	if (!s_state.writable)
		return;

	const std::vector<u8> image = s_state.cart.GetFlashImage();
	if (!FileSystem::WriteBinaryFile(s_state.rom_path.c_str(), image.data(), image.size()))
		Console.Error("Game Studio: Failed to write the flash cartridge to '%s'", s_state.rom_path.c_str());
}

void GameStudio::AbortTransfer()
{
	s_state.phase = Phase::Command;
	s_state.remaining = 0;
	s_state.flash_data.clear();
}

void GameStudio::Reset()
{
	WriteSave();
	s_state = State();
}

void GameStudio::StartBlock(Phase phase, u8 port, u32 size)
{
	s_state.phase = phase;
	s_state.port = port;
	s_state.remaining = size;
	s_state.flash_data.clear();
}

void GameStudio::HandleBlock(const std::vector<u8>& data, std::vector<u8>& reply)
{
	const size_t size = std::min<size_t>(data.size(), s_state.remaining);
	s_state.remaining -= static_cast<u32>(size);

	switch (s_state.phase)
	{
		case Phase::Read:
			for (size_t i = 0; i < size; i++)
				reply[i] = s_state.cart.Read(s_state.address++);
			break;

		case Phase::Write:
			for (size_t i = 0; i < size; i++)
				s_state.cart.Write(s_state.address++, data[i]);
			break;

		case Phase::Program:
			s_state.flash_data.insert(s_state.flash_data.end(), data.begin(), data.begin() + size);
			if (s_state.remaining == 0)
			{
				s_state.cart.ProgramFlash(s_state.flash_bank, s_state.address, s_state.flash_data);
				WriteFlash();
			}
			break;

		default:
			break;
	}

	if (s_state.remaining == 0)
		AbortTransfer();
}

void GameStudio::HandleDatelCommand(const std::vector<u8>& data, std::vector<u8>& reply)
{
	const u8 type = (data.size() > 3) ? ReverseBits(data[3]) : 0;
	switch (type)
	{
		case 0x01: // Which device is it? The length and the name, padded to 80h bytes, then their sum.
		{
			static constexpr char name[] = "d3Dongle";
			static constexpr size_t name_pos = 6;
			static constexpr size_t sum_pos = name_pos + 0x80;
			if (reply.size() <= sum_pos)
				break;

			std::fill(reply.begin(), reply.end(), static_cast<u8>(0));
			reply[name_pos] = static_cast<u8>(std::strlen(name));
			std::memcpy(&reply[name_pos + 1], name, std::strlen(name));
			for (size_t i = name_pos; i < sum_pos; i++)
				reply[sum_pos] += reply[i];
			break;
		}

		case 0x04: // Sent by Max Memory discs. Needs proper testing, the expected answer is not known.
			std::fill(reply.begin(), reply.end(), static_cast<u8>(0x32));
			break;

		default:
			Console.Warning("Game Studio: Unknown Datel command %02X", type);
			break;
	}
}

void GameStudio::HandleCartCommand(u8 port, const std::vector<u8>& data, std::vector<u8>& reply)
{
	// Missing parameters read as FFh.
	const auto param = [&data](size_t index) -> u8 { return (index < data.size()) ? data[index] : 0xFF; };
	const auto answer = [&reply](size_t index, u8 value) {
		if (index < reply.size())
			reply[index] = value;
	};
	const u16 address = static_cast<u16>(param(2) | (param(3) << 8));
	GBCart& cart = s_state.cart;

	switch (param(1))
	{
		case CMD_SET_ADDRESS:
			s_state.address = address;
			break;

		case CMD_READ_BYTE:
			answer(4, cart.Read(address));
			break;

		case CMD_WRITE_BYTE:
		{
			DevCon.WriteLn("Game Studio: Write %04X = %02X", address, param(4));
			const bool ram_was_enabled = cart.IsRamEnabled();
			cart.Write(address, param(4));
			if (ram_was_enabled && !cart.IsRamEnabled())
				WriteSave();
			break;
		}

		case CMD_READ_100:
			StartBlock(Phase::Read, port, 0x100);
			break;

		case CMD_READ_2000:
			StartBlock(Phase::Read, port, 0x2000);
			break;

		case CMD_READ_4000:
			StartBlock(Phase::Read, port, 0x4000);
			break;

		case CMD_WRITE_100:
			StartBlock(Phase::Write, port, 0x100);
			break;

		case CMD_GET_VERSION: // The disc only checks for the text. The version number after it is made up.
			answer(2, 'G');
			answer(3, 'B');
			answer(4, 'R');
			answer(5, 0);
			answer(6, 0);
			break;

		case CMD_FLASH_GET_ID:
			answer(2, cart.IsFlashCart() ? (GBCart::FLASH_ID >> 8) : 0);
			answer(3, cart.IsFlashCart() ? (GBCart::FLASH_ID & 0xFF) : 0);
			break;

		case CMD_FLASH_ERASE:
			if (cart.IsFlashCart())
			{
				Console.WriteLn("Game Studio: Erasing the flash cartridge");
				cart.EraseFlash();
				WriteFlash();
			}
			break;

		case CMD_FLASH_SET_BANK:
			s_state.flash_bank = param(2);
			break;

		case CMD_FLASH_PROGRAM_4000:
			DevCon.WriteLn("Game Studio: Program flash bank %u", s_state.flash_bank);
			StartBlock(Phase::Program, port, 0x4000);
			break;

		default:
			Console.Warning("Game Studio: Unknown command %02X with %zu bytes", param(1), data.size());
			break;
	}
}

bool GameStudio::Transfer(u8 port, const std::deque<u8>& in, std::deque<u8>& out)
{
	// With the cartridge set as the device of a slot, the other slot only has its memory card.
	if (!IsEnabled() || in.empty() || !McdSlots::IsGameStudioPort(port & 1))
		return false;

	const u8 device = ReverseBits(in.front());
	const bool is_command = (device == DEVICE_CARTRIDGE || device == DEVICE_DATEL);

	// While a block is written its first byte can have any value. While one is read the disc sends FFh.
	bool is_block = (s_state.phase != Phase::Command && s_state.port == port);
	if (is_block && s_state.phase == Phase::Read && device != 0xFF)
	{
		Console.Warning("Game Studio: A block was not read to its end");
		AbortTransfer();
		is_block = false;
	}
	if (!is_block && !is_command)
		return false;

	std::vector<u8> data(in.begin(), in.end());
	std::transform(data.begin(), data.end(), data.begin(), ReverseBits);
	std::vector<u8> reply(data.size(), 0xFF);

	if (is_block)
	{
		HandleBlock(data, reply);
	}
	else if (device == DEVICE_DATEL)
	{
		HandleDatelCommand(data, reply);
	}
	else
	{
		InsertCart();
		HandleCartCommand(port, data, reply);
	}

	for (const u8 value : reply)
		out.push_back(ReverseBits(value));
	return true;
}
