// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "USB/deviceproxy.h"

#include <string>
#include <vector>

namespace usb_passthrough
{
	/// A USB device of the computer, as the device list shows it.
	struct HostDevice
	{
		std::string id; // what the setting stores, "vvvv:pppp:bus-port.port"
		std::string name; // manufacturer and product, if they could be read
		std::string location; // "bus-port.port", as in /sys/bus/usb/devices on Linux
		u16 vendor_id = 0;
		u16 product_id = 0;
		const char* speed = ""; // "12 Mbit/s", empty if unknown
		bool accessible = false; // could be opened
	};

	/// Lists the devices of the computer, without hubs. Safe to call from any thread.
	std::vector<HostDevice> GetHostDevices();

	/// Splits a setting value into its parts. The location is empty when only the ids are given.
	bool ParseDeviceId(const std::string_view id, u16* vendor_id, u16* product_id, std::string* location);

	/// Hands a device of the computer over to the PS2. It is plugged in when the device is there, and out when it goes.
	class PassthroughDevice final : public DeviceProxy
	{
	public:
		static constexpr const char* TYPE_NAME = "passthrough";
		static constexpr const char* DEVICE_KEY = "device";

		USBDevice* CreateDevice(SettingsInterface& si, u32 port, u32 subtype) const override;
		const char* Name() const override;
		const char* TypeName() const override;
		const char* IconName() const override;

		bool Freeze(USBDevice* dev, StateWrapper& sw) const override;
		std::span<const SettingInfo> Settings(u32 subtype) const override;
		void UpdateSettings(USBDevice* dev, SettingsInterface& si) const override;

		bool IsHotplug() const override;
		void Poll(USBDevice* dev, USBPort* port) const override;
	};
} // namespace usb_passthrough
