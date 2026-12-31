// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Defs.h"

#include <span>
#include <string_view>

// What is plugged into the memory card slots: cards, a multitap with four more slots, or the Datel Game Studio.
// Config per slot ([MemoryCards]): SlotN_Device and SlotN_Multitap for the slots of the console, MultitapN_SlotM_Device
// for the slots B-D of a multitap. Slot A of a multitap uses SlotN_Device/Filename/Enable, like the card of the console
// slot. An empty value keeps the behaviour from before these keys (see GetMultitap and GetCardDevice).
namespace McdSlots
{
	enum DeviceFlags : u32
	{
		DEV_PS1 = 1u << 0, // PS1 accessory
		DEV_PS2 = 1u << 1, // PS2 accessory
		DEV_MULTITAP = 1u << 2,
		DEV_GAMESTUDIO = 1u << 3,
		DEV_KIND_MASK = DEV_PS1 | DEV_PS2 | DEV_MULTITAP | DEV_GAMESTUDIO,

		DEV_CARD = 1u << 8, // uses a memory card file
		DEV_CARD_PS1_FILE = 1u << 9, // the file has to be a PS1 card (else a PS2 card or folder)
		DEV_SINGLE = 1u << 10, // only one at a time (one Game Studio cartridge)
	};

	// The slots of the console accept everything.
	static constexpr u32 CONSOLE_SLOT_ACCEPTS = DEV_PS1 | DEV_PS2 | DEV_MULTITAP | DEV_GAMESTUDIO;

	enum class Device : u8
	{
		None,
		PS2Card,
		PS1Card,
		PocketStation,
		MultitapPS2,
		MultitapPS1,
		GamesToGo,
		GBCartridge,
		Count
	};

	struct DeviceInfo
	{
		Device device;
		const char* config_name; // value of SlotN_Device / SlotN_Multitap
		const char* display_name; // translated in the "MemoryCardSlots" context
		const char* icon_name;
		u32 flags;
		u32 child_accepts; // multitaps: what their slots accept
	};

	std::span<const DeviceInfo> GetDevices();
	const DeviceInfo& GetDeviceInfo(Device device);
	Device ParseDevice(std::string_view config_name, Device default_device);

	// A device fits into a slot when the slot accepts all of its kinds.
	bool IsAllowed(Device device, u32 accepts);
	bool IsAllowed(const DeviceInfo& info, u32 accepts);

	// Values of the config, without the fallbacks. Multitap is None, MultitapPS2 or MultitapPS1.
	Device GetConfiguredMultitap(u32 port);
	Device GetConfiguredCard(u32 port, u32 slot);

	// What the emulation uses.
	Device GetMultitap(u32 port); // empty config: the pad multitap setting, as before
	Device GetCardDevice(u32 port, u32 slot); // empty config: PS1/PS2 card from the file, None if disabled

	// Whether the card of a slot (combined index 0-7, see FileMcd_ConvertToSlot) can be reached at all.
	bool IsCardSlotUsed(uint combined_slot);
	bool IsMultitapPS2(u32 port);
	/// A PS2 multitap is one device for the pad and the memory card of a port: it answers the multitap commands of both
	/// when either setting has one. Which of its slots are used still comes from each setting.
	bool IsMultitapPresent(u32 port);
	bool IsPocketStation(u32 port, u32 slot);

	// Game Studio: "normal", "games-to-go" or empty. With a cartridge set as the device of a slot only that slot
	// answers, else the old global setting answers on both.
	std::string_view GetGameStudioMode();
	bool IsGameStudioPort(u32 port);
} // namespace McdSlots
