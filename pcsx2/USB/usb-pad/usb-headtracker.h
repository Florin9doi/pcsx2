// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "USB/deviceproxy.h"
#include "USB/qemu-usb/desc.h"

namespace usb_pad
{
	enum HeadTrackerControlID
	{
		CID_HT_YAW_LEFT,
		CID_HT_YAW_RIGHT,
		CID_HT_PITCH_UP,
		CID_HT_PITCH_DOWN,
		CID_HT_ROLL_LEFT,
		CID_HT_ROLL_RIGHT,
		CID_HT_COUNT,
	};

	struct HeadTrackerState
	{
		USBDevice dev{};
		USBDesc desc{};
		USBDescDevice desc_dev{};

		float axis[CID_HT_COUNT] = {}; // 0..1 for each direction

#pragma pack(push, 1)
		struct
		{
			// -32768..32767 is -180..180 degrees
			s16 yaw; // left is positive
			s16 pitch; // up is positive
			s16 roll; // left is positive, needs proper testing
		} data = {};
#pragma pack(pop)

		static_assert(sizeof(data) == 6);
	};

	class HeadTrackerDevice final : public DeviceProxy
	{
	public:
		const char* Name() const override;
		const char* TypeName() const override;
		const char* IconName() const override;
		float GetBindingValue(const USBDevice* dev, u32 bind_index) const override;
		void SetBindingValue(USBDevice* dev, u32 bind_index, float value) const override;
		bool Freeze(USBDevice* dev, StateWrapper& sw) const override;
		std::span<const InputBindingInfo> Bindings(u32 subtype) const override;
		USBDevice* CreateDevice(SettingsInterface& si, u32 port, u32 subtype) const override;
	};
} // namespace usb_pad
