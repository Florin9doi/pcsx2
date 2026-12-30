// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "USB/deviceproxy.h"
#include "USB/qemu-usb/desc.h"

namespace usb_radio
{
	struct RadioState
	{
		USBDevice dev{};
		USBDesc desc{};
		USBDescDevice desc_dev{};

		u32 port = 0;
		u32 frequency = 0; // in 10 kHz, 0 = off

#pragma pack(push, 1)
		struct
		{
			u8 : 8;

			u8 : 4;
			u8 station : 1; // turns the red light in the game on
			u8 : 3;

			u16 : 16;
			u32 : 32;
		} data = {};
#pragma pack(pop)

		static_assert(sizeof(data) == 8);
	};

	class RadioDevice final : public DeviceProxy
	{
	public:
		const char* Name() const override;
		const char* TypeName() const override;
		const char* IconName() const override;
		bool Freeze(USBDevice* dev, StateWrapper& sw) const override;
		USBDevice* CreateDevice(SettingsInterface& si, u32 port, u32 subtype) const override;
	};
} // namespace usb_radio
