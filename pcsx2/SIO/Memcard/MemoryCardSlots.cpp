// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "SIO/Memcard/MemoryCardSlots.h"
#include "SIO/Memcard/MemoryCardFile.h"

#include "Config.h"
#include "Host.h"

#include <algorithm>
#include <array>
#include <cctype>

namespace McdSlots
{
	static constexpr std::array<DeviceInfo, static_cast<size_t>(Device::Count)> s_devices = {{
		{Device::None, "None", TRANSLATE_NOOP("MemoryCardSlots", "Not Connected"), "memcard-line", 0, 0},
		{Device::PS2Card, "PS2", TRANSLATE_NOOP("MemoryCardSlots", "Memory Card (PS2)"), "memcard-line",
			DEV_PS2 | DEV_CARD, 0},
		{Device::PS1Card, "PS1", TRANSLATE_NOOP("MemoryCardSlots", "Memory Card (PS1)"), "memcard-line",
			DEV_PS1 | DEV_CARD | DEV_CARD_PS1_FILE, 0},
		{Device::PocketStation, "PocketStation", TRANSLATE_NOOP("MemoryCardSlots", "PocketStation"), "pocketstation-line",
			DEV_PS1 | DEV_CARD | DEV_CARD_PS1_FILE, 0},
		{Device::MultitapPS2, "MultitapPS2", TRANSLATE_NOOP("MemoryCardSlots", "Multitap (PS2)"), "multitap-line",
			DEV_MULTITAP, DEV_PS1 | DEV_PS2},
		{Device::MultitapPS1, "MultitapPS1", TRANSLATE_NOOP("MemoryCardSlots", "Multitap (PS1)"), "multitap-line",
			DEV_MULTITAP, DEV_PS1},
		{Device::GamesToGo, "GamesToGo", TRANSLATE_NOOP("MemoryCardSlots", "Game Studio (Games-to-Go)"),
			"gbcart-line", DEV_GAMESTUDIO | DEV_SINGLE, 0},
		{Device::GBCartridge, "GBCartridge", TRANSLATE_NOOP("MemoryCardSlots", "Game Studio (GB Cartridge)"),
			"gbcart-line", DEV_GAMESTUDIO | DEV_SINGLE, 0},
	}};

	static bool IsGameStudio(Device device)
	{
		return (GetDeviceInfo(device).flags & DEV_GAMESTUDIO) != 0;
	}

	static const Pcsx2Config::McdOptions& GetOptions(u32 port, u32 slot)
	{
		return EmuConfig.Mcd[FileMcd_ConvertToSlot(port, slot)];
	}
} // namespace McdSlots

std::span<const McdSlots::DeviceInfo> McdSlots::GetDevices()
{
	return s_devices;
}

const McdSlots::DeviceInfo& McdSlots::GetDeviceInfo(Device device)
{
	const size_t index = static_cast<size_t>(device);
	return s_devices[index < s_devices.size() ? index : 0];
}

McdSlots::Device McdSlots::ParseDevice(std::string_view config_name, Device default_device)
{
	for (const DeviceInfo& info : s_devices)
	{
		if (config_name.size() == std::string_view(info.config_name).size() &&
			std::equal(config_name.begin(), config_name.end(), info.config_name,
				[](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); }))
		{
			return info.device;
		}
	}

	return default_device;
}

bool McdSlots::IsAllowed(const DeviceInfo& info, u32 accepts)
{
	const u32 kinds = info.flags & DEV_KIND_MASK;
	return (kinds & accepts) == kinds;
}

bool McdSlots::IsAllowed(Device device, u32 accepts)
{
	return IsAllowed(GetDeviceInfo(device), accepts);
}

McdSlots::Device McdSlots::GetConfiguredMultitap(u32 port)
{
	const Device device = ParseDevice(EmuConfig.Mcd[port & 1].Multitap, Device::None);
	return (GetDeviceInfo(device).flags & DEV_MULTITAP) ? device : Device::None;
}

McdSlots::Device McdSlots::GetConfiguredCard(u32 port, u32 slot)
{
	const Device device = ParseDevice(GetOptions(port, slot).Device, Device::None);
	return (GetDeviceInfo(device).flags & DEV_MULTITAP) ? Device::None : device;
}

McdSlots::Device McdSlots::GetMultitap(u32 port)
{
	port &= 1;
	if (EmuConfig.Mcd[port].Multitap.empty())
		return EmuConfig.Pad.IsMultitapPortEnabled(port) ? Device::MultitapPS2 : Device::None;

	return GetConfiguredMultitap(port);
}

bool McdSlots::IsMultitapPS2(u32 port)
{
	return GetMultitap(port) == Device::MultitapPS2;
}

bool McdSlots::IsMultitapPresent(u32 port)
{
	port &= 1;
	return EmuConfig.Pad.IsMultitapPortEnabled(port) || IsMultitapPS2(port);
}

bool McdSlots::IsCardSlotUsed(uint combined_slot)
{
	if (combined_slot < 2)
	{
		// A Game Studio cartridge takes the place of the card.
		return !IsGameStudio(GetConfiguredCard(combined_slot, 0));
	}

	return GetMultitap(FileMcd_GetMtapPort(combined_slot)) != Device::None;
}

McdSlots::Device McdSlots::GetCardDevice(u32 port, u32 slot)
{
	const Device configured = GetConfiguredCard(port, slot);
	if (IsGameStudio(configured))
		return (slot == 0) ? configured : Device::None;

	if (!IsCardSlotUsed(FileMcd_ConvertToSlot(port, slot)) || !GetOptions(port, slot).Enabled ||
		!FileMcd_IsPresent(port, slot))
	{
		return Device::None;
	}

	// The file decides between PS1 and PS2, the setting only adds the PocketStation to a PS1 card.
	if (!FileMcd_IsPSX(port, slot))
		return Device::PS2Card;
	return (configured == Device::PocketStation) ? Device::PocketStation : Device::PS1Card;
}

bool McdSlots::IsPocketStation(u32 port, u32 slot)
{
	return GetConfiguredCard(port, slot) == Device::PocketStation && FileMcd_IsPSX(port, slot);
}

std::string_view McdSlots::GetGameStudioMode()
{
	for (u32 port = 0; port < 2; port++)
	{
		switch (GetConfiguredCard(port, 0))
		{
			case Device::GamesToGo:
				return "games-to-go";
			case Device::GBCartridge:
				return "normal";
			default:
				break;
		}
	}

	return EmuConfig.Mcd[0].gameStudioMode;
}

bool McdSlots::IsGameStudioPort(u32 port)
{
	const bool any_set = IsGameStudio(GetConfiguredCard(0, 0)) || IsGameStudio(GetConfiguredCard(1, 0));
	return !any_set || IsGameStudio(GetConfiguredCard(port & 1, 0));
}
