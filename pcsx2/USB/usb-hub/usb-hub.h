// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "USB/deviceproxy.h"

namespace usb_hub
{
	class HubDevice final : public DeviceProxy
	{
	public:
		USBDevice* CreateDevice(SettingsInterface& si, u32 port, u32 subtype) const override;
		const char* Name() const override;
		const char* TypeName() const override;
		const char* IconName() const override;
		bool Freeze(USBDevice* dev, StateWrapper& sw) const override;
	};

	/// Returns a downstream port (0 to USB::NUM_HUB_PORTS - 1) of a hub created by HubDevice.
	USBPort* GetPort(USBDevice* hub, u32 index);

	/// Marks a downstream port as empty. For a loaded state with a device in a port, which has none now.
	void DisconnectPort(USBDevice* hub, u32 index);
} // namespace usb_hub
