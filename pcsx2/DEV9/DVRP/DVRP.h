// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Types.h"

// The DVRP board of the PSX (DESR), seen from the IOP at 0x10004000. Runs the board's firmware on an emulated
// MB91301 (DVRPBoard). Only active with a PSX BIOS and its firmware (<bios>.dvrp).
namespace DVRP
{
	static constexpr u32 HOST_REGBASE = 0x10004000;
	static constexpr u32 HOST_REGSIZE = 0x400;

	void Open();
	void Close();
	bool IsActive();

	inline bool IsHostAddress(u32 addr) { return addr - HOST_REGBASE < HOST_REGSIZE; }
	u32 Read(u32 addr, int width);
	void Write(u32 addr, u32 value, int width);

	// Runs the board up to the current IOP cycle.
	void Async();
} // namespace DVRP
