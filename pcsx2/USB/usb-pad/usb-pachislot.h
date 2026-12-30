// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "USB/deviceproxy.h"
#include "USB/qemu-usb/desc.h"

namespace usb_pad
{
	enum PachiSlotControlID
	{
		CID_SLOT_BET1,
		CID_SLOT_BET2,
		CID_SLOT_BET3,
		CID_SLOT_CREDIT,
		CID_SLOT_LEVER,
		CID_SLOT_STOP_LEFT,
		CID_SLOT_STOP_MIDDLE,
		CID_SLOT_STOP_RIGHT,
		CID_SLOT_START,
		CID_SLOT_COUNT,
	};

	struct PachiSlotState
	{
		USBDevice dev{};
		USBDesc desc{};
		USBDescDevice desc_dev{};

#pragma pack(push, 1)
		struct
		{
			u8 : 8;

			u8 : 5;
			u8 button_start : 1;
			u8 : 2;

			u8 button_bet1 : 1;
			u8 button_bet2 : 1;
			u8 button_bet3 : 1;
			u8 button_credit : 1;
			u8 stop_left : 1;
			u8 stop_middle : 1;
			u8 stop_right : 1;
			u8 lever : 1;

			u8 : 8;
			u32 : 32;
		} data = {};

		// The LEDs are in the setup packet of a vendor request
		union LEDs
		{
			struct
			{
				u8 request;
				u16 value;
				u16 index;
			} setup;
			struct
			{
				// Rows of 12 LEDs at the sides, in the order of the LED test of Sammy's Collection 2.
				// It isn't known which row is on the left and where they start.
				u32 side1 : 12;
				u32 side2 : 12;
				// 0 off, 1 red, 2 blue
				u32 stop_left : 2;
				u32 stop_middle : 2;
				u32 stop_right : 2;
				u32 : 2;
				u8 : 8;
			};
		};
		LEDs leds = {};
#pragma pack(pop)

		static_assert(sizeof(data) == 8);
		static_assert(sizeof(LEDs) == 5);
	};

	class PachiSlotDevice final : public DeviceProxy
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
