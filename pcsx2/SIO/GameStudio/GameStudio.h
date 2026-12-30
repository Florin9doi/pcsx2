// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Defs.h"

#include <deque>

// Datel Game Studio: an adapter for the memory card slot which takes a GB cartridge.
namespace GameStudio
{
	bool IsEnabled();

	// Handles one SIO2 transfer. Returns false if it was not meant for the adapter.
	bool Transfer(u8 port, const std::deque<u8>& in, std::deque<u8>& out);

	// Forgets a block that is being transferred, the registers of the cartridge keep their values.
	void AbortTransfer();

	// Writes the battery RAM to its file and removes the cartridge. The next access plugs it in again.
	void Reset();
} // namespace GameStudio
