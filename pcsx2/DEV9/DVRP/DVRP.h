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

	// DEV9 DMA channel 8: true if the transfer goes to the DVRP (SPEED DMA_CTRL bit 4 or 5, or a DVRP DMA started).
	bool OwnsDma(u16 dma_ctrl);
	void DmaWrite(const u8* data, u32 size);
	// Returns false if the read waits for the firmware: Async completes it later and raises the DMA interrupt.
	bool DmaRead(u8* data, u32 size);

	// Runs the board up to the current IOP cycle.
	void Async();
} // namespace DVRP
