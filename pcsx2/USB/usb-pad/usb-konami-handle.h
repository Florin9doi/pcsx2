// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "USB/qemu-usb/qusb.h"
#include "USB/qemu-usb/desc.h"
#include "usb-pad-ff.h"

#include <span>

class StateWrapper;

// KONAMI USB Handle Controller, a force feedback wheel made by Alps Electric. "Handle" is Japanese for steering wheel.
//
// No real wheel was available, everything here comes from its driver (USBHANDL.IRX) and from Enthusia - Professional Racing.
//
// The game sends commands of 6 bytes, or 64 bytes with parameters. Every input report repeats the sequence number of the last
// command, which is how the driver knows that it was received. The driver polls every 8 ms and starts the wheel like this:
//   RESET, PEDAL_NORMAL, CALIBRATE, GET_STATUS until the calibration is done, RANGE_WIDE

namespace usb_pad
{
	enum KonamiHandleCommand : u16
	{
		KH_SET_FORCE = 0x01, // with KonamiHandleForce
		KH_CALIBRATE = 0x02,
		KH_FORCE_ON = 0x04,
		KH_FORCE_OFF = 0x05,
		KH_RANGE_WIDE = 0x06,
		KH_RANGE_NARROW = 0x07,
		KH_GET_STATUS = 0x0b,
		KH_PEDAL_NORMAL = 0x12,
		KH_PEDAL_ALTERNATE = 0x18, // depends on the position of the brake, not seen in the game
		KH_RESET = 0x15,
		// The driver also knows 08, 13, 14 and, with parameters, 16 and 17. The game doesn't use them.
	};

#pragma pack(push, 1)
	struct KonamiHandleHeader
	{
		u8 report_id; // 1
		u8 length; // of the whole packet, 6 or 64
		u16 sequence;
		u16 command; // in input reports: 0 = done, 1 = busy
	};

	struct KonamiHandleInput
	{
		KonamiHandleHeader header;

		s16 steering; // -768=Left, 768=Right, +-200 in the narrow range
		u16 brake; // 0=Released, 120=Pressed
		u16 throttle; // 0=Released, 120=Pressed

		// The names come from the pad buttons which Enthusia uses in its menus. The paddles act as L2 and R2 there.
		u16 paddle_left : 1;
		u16 paddle_right : 1;
		u16 start : 1;
		u16 select : 1;
		u16 r2 : 1;
		u16 r1 : 1;
		u16 triangle : 1;
		u16 circle : 1;
		u16 cross : 1;
		u16 square : 1;
		u16 right : 1;
		u16 down : 1;
		u16 left : 1;
		u16 up : 1;
		u16 l1 : 1;
		u16 l2 : 1;

		u16 calibration_failed : 1;
		u16 : 2;
		u16 not_ready : 1; // the driver waits until it is 0 before it sends the first command
		u16 : 2;
		u16 pedal_ready : 1; // only checked after command 13
		u16 : 2;
		u16 range_rejected : 1; // the driver sends the range again
		u16 : 6;

		u8 unknown[48];
	};
	static_assert(sizeof(KonamiHandleInput) == 64);

	struct KonamiHandleVibration
	{
		u16 strength; // 0..255
		u16 period; // probably in 0.5 ms, the Driving Force gets half of the number in ms
		u16 type; // probably the waveform, 5 for the road and 1 for the ABS
	};

	// Enthusia fills it from the same values as the spring, damper and periodic effects of the Driving Force.
	struct KonamiHandleForce
	{
		KonamiHandleHeader header;

		u16 flags; // always e0ff, probably switches the effects on
		s16 spring_center; // mirrored: 768=Left, -768=Right
		u16 unknown1;
		u16 spring_strength; // 0..255
		u16 unknown2[4]; // 0, 0, 15, 0
		s16 damper_strength; // -255..255, negative values make the wheel lighter
		KonamiHandleVibration road; // also crashes
		u16 unknown3[8]; // 0, 0, 0, 3, 500, 4, 6, 6
		KonamiHandleVibration abs; // 6, 12, 1 while braking hard
		u16 unknown4[6]; // 0505, 1000, 1, 250, -10, 50
	};
	static_assert(sizeof(KonamiHandleForce) == 64);
#pragma pack(pop)

	class KonamiHandle
	{
	public:
		static constexpr s16 RANGE_WIDE = 768;
		static constexpr s16 RANGE_NARROW = 200;

		void Reset(FFDevice* dev);
		// Sends the current forces to a new host device
		void Refresh(FFDevice* dev);
		void ProcessOutput(FFDevice* dev, std::span<const u8> packet);
		// Fills the header and the state, scales the steering from the wide range
		void PrepareInput(KonamiHandleInput* report) const;
		// Plays the vibrations, called for each input report
		void Update(FFDevice* dev);
		bool DoState(StateWrapper& sw);

	private:
		struct
		{
			u16 sequence;
			bool force_on;
			bool narrow_range;
			KonamiHandleForce force;
		} m_state = {};

		int m_last_level = 0;
	};

	static const uint8_t konami_handle_dev_descriptor[] = {
		0x12, // bLength
		0x01, // bDescriptorType (Device)
		WBVAL(0x0110), // bcdUSB 1.10
		0x00, // bDeviceClass
		0x00, // bDeviceSubClass
		0x00, // bDeviceProtocol
		0x08, // bMaxPacketSize0 8
		WBVAL(0x044e), // idVendor Alps Electric
		WBVAL(0x1402), // idProduct
		WBVAL(0x0100), // bcdDevice, unknown
		0x01, // iManufacturer
		0x02, // iProduct
		0x00, // iSerialNumber
		0x01, // bNumConfigurations
	};

	// The class is unknown. The driver takes the first endpoint for the commands and the second one for the input.
	static const uint8_t konami_handle_config_descriptor[] = {
		0x09, // bLength
		0x02, // bDescriptorType (Configuration)
		WBVAL(32), // wTotalLength
		0x01, // bNumInterfaces
		0x01, // bConfigurationValue
		0x00, // iConfiguration
		0x80, // bmAttributes
		0x32, // bMaxPower 100mA

		0x09, // bLength
		0x04, // bDescriptorType (Interface)
		0x00, // bInterfaceNumber
		0x00, // bAlternateSetting
		0x02, // bNumEndpoints
		0xff, // bInterfaceClass (Vendor specific)
		0x00, // bInterfaceSubClass
		0x00, // bInterfaceProtocol
		0x00, // iInterface

		0x07, // bLength
		0x05, // bDescriptorType (Endpoint)
		0x02, // bEndpointAddress (OUT)
		0x03, // bmAttributes (Interrupt)
		WBVAL(64), // wMaxPacketSize
		0x08, // bInterval

		0x07, // bLength
		0x05, // bDescriptorType (Endpoint)
		0x81, // bEndpointAddress (IN)
		0x03, // bmAttributes (Interrupt)
		WBVAL(64), // wMaxPacketSize
		0x08, // bInterval
	};
} // namespace usb_pad
