// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Types.h"

#include <string>

namespace DVRP
{
	// Disassembles one FR instruction. fetch(opaque, addr) returns the big endian halfword at addr.
	// Returns the text and stores the length of the instruction in bytes (2, 4 or 6) in *length.
	std::string FRDisassemble(u16 (*fetch)(void* opaque, u32 addr), void* opaque, u32 pc, u32* length);
} // namespace DVRP
