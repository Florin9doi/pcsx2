// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Defs.h"

#include <array>
#include <deque>
#include <span>
#include <string>
#include <vector>

class StateWrapper;
struct InputBindingInfo;

// The PocketStation in a memory card slot (Device = PocketStation on a PS1 card file, SIO2 only).
// With its BIOS (auto-detected in the BIOS folder, [Security] PocketStationBiosFile) the hardware is emulated
// (PocketStationDevice.h): the card file is its flash, its screen is shown on the OSD, it has buttons and can be taken
// out of the slot and used in the hand. Without a BIOS only the commands 50h, 58h-5Fh get answers from a small state per
// slot, and reads and writes go to the card file like for a PS1 card. Reference: psx-spx, "Pocketstation".
namespace PocketStation
{
	static constexpr u32 NUM_SLOTS = 8; // combined slots, see FileMcd_ConvertToSlot
	static constexpr u32 MAX_SCREENS = 4; // shown on the OSD

	// High level emulation of the commands (no BIOS).
	bool IsCommand(u8 command);
	// in: the bytes after the command byte, out: one answer for each of them.
	void Command(u32 port, u32 slot, u8 command, std::deque<u8>& in, std::deque<u8>& out);

	void Reset();
	void ResetSlot(u32 port, u32 slot);
	void Shutdown();

	// Emulated hardware, when the slot has a PocketStation and the BIOS was found.
	bool IsLLE(u32 port, u32 slot);
	// One SIO2 transfer to the card. in: the bytes after the address byte 81h, out: an answer for 81h and each of them.
	// Returns false when the PocketStation didn't acknowledge (out of the slot), the console then sees no card.
	bool Transfer(u32 port, u32 slot, std::deque<u8>& in, std::deque<u8>& out);
	// Once per frame on the CPU thread: runs the PocketStations, also those out of the slot.
	void Vsync(double seconds);
	bool DoState(StateWrapper& sw);

	// BIOS: 16 KB with the kernel version "C061"/"C110" at 1DFCh. Automatic prefers J110 (retail) over J061 (prototype).
	static constexpr u32 BIOS_SIZE = 0x4000;
	bool IsBiosFile(const std::string& path, std::string* version = nullptr);
	// The file automatic picks from a folder, empty if there is none.
	std::string FindBios(const std::string& dir);

	// Bindings, in the config section GetConfigSection(slot).
	enum Bind : u32
	{
		BIND_UP,
		BIND_DOWN,
		BIND_LEFT,
		BIND_RIGHT,
		BIND_ACTION,
		BIND_EJECT, // takes it out of the slot, or puts it back
		BIND_COUNT
	};
	std::span<const InputBindingInfo> GetBindings();
	std::string GetConfigSection(u32 combined_slot);
	void SetBindValue(u32 combined_slot, u32 bind, float value);
	void ResetBindState();

	// For the OSD (any thread): the screens of the running PocketStations, at most MAX_SCREENS.
	struct ScreenInfo
	{
		u32 combined_slot;
		std::array<u32, 32> rows; // bit 0 = left pixel, 1 = black
		bool on;
		bool led;
		bool docked;
	};
	std::vector<ScreenInfo> GetScreens();
} // namespace PocketStation
