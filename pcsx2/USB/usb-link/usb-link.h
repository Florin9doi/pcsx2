// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "USB/deviceproxy.h"

namespace usb_link
{
	/// USB link cable (Prolific PL-2301), which came with Datel's X-Port and SharkPort to copy saves between a PC and the PS2.
	/// The PC's end of the cable is a TCP port, see tools/xport.py.
	class LinkCableDevice final : public DeviceProxy
	{
	public:
		USBDevice* CreateDevice(SettingsInterface& si, u32 port, u32 subtype) const override;
		const char* Name() const override;
		const char* TypeName() const override;
		const char* IconName() const override;

		bool Freeze(USBDevice* dev, StateWrapper& sw) const override;
		std::span<const SettingInfo> Settings(u32 subtype) const override;
		void UpdateSettings(USBDevice* dev, SettingsInterface& si) const override;
	};
} // namespace usb_link
