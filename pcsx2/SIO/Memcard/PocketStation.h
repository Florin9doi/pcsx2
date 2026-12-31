// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Defs.h"

#include <deque>

// The memory card commands of the PocketStation (50h, 58h-5Fh), without emulating its CPU: the answers come from a small
// state per slot (ComFlags, file to start, clock). Reads and writes (52h, 57h) go to the card file like for a PS1 card.
// Reference: psx-spx, "Pocketstation" (BU commands).
namespace PocketStation
{
	bool IsCommand(u8 command);

	// in: the bytes after the command byte, out: one answer for each of them.
	void Command(u32 port, u32 slot, u8 command, std::deque<u8>& in, std::deque<u8>& out);

	void Reset();
	void ResetSlot(u32 port, u32 slot);
} // namespace PocketStation
