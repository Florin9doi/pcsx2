// SPDX-FileCopyrightText: 2002-2025 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "USB/deviceproxy.h"
#include "USB/qemu-usb/qusb.h"
#include "USB/qemu-usb/desc.h"

#include <optional>

namespace usb_pad
{
	enum FlightStickDeviceTypes
	{
		FLIGHTSTICK_FS1, // HP2-13  (FlightStick)
		FLIGHTSTICK_FS2, // HP2-217 (FlightStick 2)
		FLIGHTSTICK_LOGITECH, // Logitech Flight Force (WingMan Force 3D)
		FLIGHTSTICK_AQUA, // Aqua Compact Flight Controller
		FLIGHTSTICK_COUNT,
	};

	class FlightStickDevice final : public DeviceProxy
	{
	public:
		USBDevice* CreateDevice(SettingsInterface& si, u32 port, u32 subtype) const override;
		const char* Name() const override;
		const char* TypeName() const override;
		const char* IconName() const override;
		std::span<const char*> SubTypes() const override;
		void UpdateSettings(USBDevice* dev, SettingsInterface& si) const override;
		std::span<const SettingInfo> Settings(u32 subtype) const override;
		float GetBindingValue(const USBDevice* dev, u32 bind_index) const override;
		void SetBindingValue(USBDevice* dev, u32 bind_index, float value) const override;
		std::span<const InputBindingInfo> Bindings(u32 subtype) const override;
		bool Freeze(USBDevice* dev, StateWrapper& sw) const override;
	};

#pragma pack(push, 1)
	struct FlightStickConData // interrupt input data
	{ /* FlightStick 1						| FlightStick 2				*/
		u8 stick_x; /* stick (left=0x00, right=0xff)		| identical					*/
		u8 stick_y; /* stick (top=0x00, bottom=0xff)		| identical					*/
		u8 rudder; /* rudder (left=0x00, right=0xff)		| identical					*/
		u8 throttle; /* throttle (top=0xff, bottom=0x00)		| (top=0x00, bottom=0xff)	*/
		u8 hat_x; /* hat (left=0x00, right=0xff)			| identical					*/
		u8 hat_y; /* hat (top=0x00, bottom=0xff)			| identical					*/
		u8 button_a; /* triangle	(press=0x00, release=0xff)	| button A					*/
		u8 button_b; /* square (press=0x00, release=0xff)	| button B					*/
	};
	static_assert(sizeof(FlightStickConData) == 8);

	struct FlightStickConData_VR00 // input data for vendor request 00
	{ /* FlightStick 1	| FlightStick 2		*/
		bool fire_c : 1; /* button select	| button fire-c		*/
		bool button_d : 1; /* 0x1				| button D			*/
		bool hat_btn : 1; /* hat press		| hat press			*/
		bool button_st : 1; /* button start		| button ST			*/
		bool hat1_u : 1; /* d-pad top		| d-pad 1 top		*/
		bool hat1_r : 1; /* d-pad right		| d-pad 1 right		*/
		bool hat1_d : 1; /* d-pad bottom		| d-pad 1 bottom	*/
		bool hat1_l : 1; /* d-pad left		| d-pad 1 left		*/

		u8 reserved1 : 4; /* 0xf				| 0xf				*/
		bool reserved2 : 1; /* 0x1				| 0x1				*/
		bool launch : 1; /* button launch	| button launch		*/
		bool trigger : 1; /* trigger			| trigger			*/
		bool reserved3 : 1; /* 0x1				| 0x1				*/
	};
	static_assert(sizeof(FlightStickConData_VR00) == 2);

	struct FlightStickConData_VR01 // input data for vendor request 01
	{ /* FlightStick 1	| FlightStick 2						*/
		u8 reserved4 : 4; /* 0xf				| 0xf								*/
		bool hat3_r : 1; /* 0x1				| d-pad 3 right						*/
		bool hat3_m : 1; /* 0x1				| d-pad 3 middle					*/
		bool hat3_l : 1; /* 0x1				| d-pad 3 left						*/
		bool reserved5 : 1; /* 0x1				| 0x0								*/

		u8 mode_select : 2; /* 0x3				| mode select (M1=2, M2=1, M3=3)	*/
		bool reserved6 : 1; /* 0x1				| 0x1								*/
		bool button_sw1 : 1; /* 0x1				| button sw-1						*/
		bool hat2_u : 1; /* 0x1				| d-pad 2 top						*/
		bool hat2_r : 1; /* 0x1				| d-pad 2 right						*/
		bool hat2_d : 1; /* 0x1				| d-pad 2 bottom					*/
		bool hat2_l : 1; /* 0x1				| d-pad 2 left						*/
	};
	static_assert(sizeof(FlightStickConData_VR01) == 2);

	struct LogitechFlightForceData // interrupt input data
	{
		u8 stick_x;
		u8 stick_y;
		u8 reserved1 : 4;
		u8 dpad : 4; // clockwise from top = 0, 0xf if released
		u8 twist;
		u8 buttons; // bits 0-6 = buttons 1-7
		u8 throttle;
		u8 reserved2[2];
	};
	static_assert(sizeof(LogitechFlightForceData) == 8);

	struct AquaFlightControllerData // interrupt input data
	{
		u8 left_x;
		u8 left_y;
		u8 right_x;
		u8 dpad; // top = 1, right = 3, bottom = 5, left = 7, 0 if released
		u8 start : 1;
		u8 triangle : 1;
		u8 circle : 1;
		u8 cross : 1;
		u8 reserved : 4;
		u8 right_y;
	};
	static_assert(sizeof(AquaFlightControllerData) == 6);

#pragma pack(pop)

	struct FlightStickDeviceState
	{
		FlightStickDeviceState(u32 port_, FlightStickDeviceTypes type_);
		~FlightStickDeviceState();

		void Reset();
		void UpdateStick() noexcept;
		void UpdateRudder() noexcept;
		void UpdateThrottle() noexcept;
		void UpdateStickHat() noexcept;
		std::optional<u8> GetDPadDirection() const noexcept;

		USBDevice dev{};
		USBDesc desc{};
		USBDescDevice desc_dev{};

		u32 port = 0;
		FlightStickDeviceTypes type = FLIGHTSTICK_FS1;
		u8 mode = 3;

		const u8 analog_center = 0x80;
		const u8 analog_range = 0xFF >> 1;

		struct
		{
			// intermediate state, resolved at query time
			u8 stick_left;
			u8 stick_right;
			u8 stick_up;
			u8 stick_down;
			u8 rudder_left;
			u8 rudder_right;
			u8 throttle_up;
			u8 throttle_down;
			u8 stick_hat_left;
			u8 stick_hat_right;
			u8 stick_hat_up;
			u8 stick_hat_down;

			u8 stick_x;
			u8 stick_y;
			u8 rudder;
			u8 throttle;
			u8 hatstick_x;
			u8 hatstick_y;

			u8 button_a;
			u8 button_b;

			u32 buttons; // dpads and buttons
		} data = {};
	};

#define DEFINE_DCTFS_DEV_DESCRIPTOR(prefix, bcdUSB, bcdDevice) \
	static const uint8_t prefix##_dev_descriptor[] = { \
		/* bLength             */ USB_DEVICE_DESC_SIZE, \
		/* bDescriptorType     */ USB_DEVICE_DESCRIPTOR_TYPE, \
		/* bcdUSB              */ WBVAL(bcdUSB), /* FS1=0x0100, FS2=0x0110 */ \
		/* bDeviceClass        */ 0xFF, \
		/* bDeviceSubClass     */ 0x01, \
		/* bDeviceProtocol     */ 0xFF, \
		/* bMaxPacketSize0     */ 0x08, \
		/* idVendor            */ WBVAL(0x06D3), \
		/* idProduct           */ WBVAL(0x0F10), \
		/* bcdDevice           */ WBVAL(bcdDevice), /* FS1=0x0001, FS2=0x0002 */ \
		/* iManufacturer       */ 0x00, \
		/* iProduct            */ 0x00, \
		/* iSerialNumber       */ 0x00, \
		/* bNumConfigurations  */ 0x01, \
	}

	// common for both models
	static const uint8_t flightstick_config_descriptor[] = {
		USB_CONFIGURATION_DESC_SIZE, // bLength
		USB_CONFIGURATION_DESCRIPTOR_TYPE, // bDescriptorType
		WBVAL(34), // wTotalLength
		0x01, // bNumInterfaces
		0x01, // bConfigurationValue
		0x00, // iConfiguration (String Index)
		0xA0, // bmAttributes
		0x32, // bMaxPower 100mA

		USB_INTERFACE_DESC_SIZE, // bLength
		USB_INTERFACE_DESCRIPTOR_TYPE, // bDescriptorType
		0x00, // bInterfaceNumber
		0x00, // bAlternateSetting
		0x01, // bNumEndpoints
		0xFF, // bInterfaceClass
		0x01, // bInterfaceSubClass
		0x02, // bInterfaceProtocol
		0x00, // iInterface (String Index)

		// Unknown (looks to be HID. descriptor data is missing)
		0x09, // bLength
		0x21, // bDescriptorType (HID)
		0x00, 0x01, // bcdHID 1.00
		0x00, // bCountryCode
		0x01, // bNumDescriptors
		0x22, // bDescriptorType[0] (HID)
		0x40, 0x00, // wDescriptorLength[0] 64

		USB_ENDPOINT_DESC_SIZE, // bLength
		USB_ENDPOINT_DESCRIPTOR_TYPE, // bDescriptorType
		USB_ENDPOINT_IN(1), // bEndpointAddress (IN/D2H)
		USB_ENDPOINT_TYPE_INTERRUPT, // bmAttributes (Interrupt)
		WBVAL(8), // wMaxPacketSize
		0x0A, // bInterval 10 (unit depends on device speed)
	};

	// ---- FlightStick "Type 1" ----

	static const USBDescStrings fst01_desc_strings = {""};

	// fst01_dev_descriptor
	DEFINE_DCTFS_DEV_DESCRIPTOR(fst01, 0x0100, 0x0001);

	// ---- FlightStick "Type 2" ----

	static const USBDescStrings fst02_desc_strings = {""};

	// fst02_dev_descriptor
	DEFINE_DCTFS_DEV_DESCRIPTOR(fst02, 0x0110, 0x0002);

	// ---- Logitech Flight Force ----

	static const USBDescStrings logitech_flight_force_desc_strings = {
		"",
		"Logitech Inc.",
		"WingMan Force 3D",
	};

	static const uint8_t logitech_flight_force_dev_descriptor[] = {
		0x12,        // bLength
		0x01,        // bDescriptorType (Device)
		0x00, 0x01,  // bcdUSB 1.00
		0x00,        // bDeviceClass (Use class information in the Interface Descriptors)
		0x00,        // bDeviceSubClass
		0x00,        // bDeviceProtocol
		0x08,        // bMaxPacketSize0 8
		0x6D, 0x04,  // idVendor 0x046d
		0x83, 0xC2,  // idProduct 0xC283
		0x06, 0x01,  // bcdDevice 1.06
		0x01,        // iManufacturer (String Index)
		0x02,        // iProduct (String Index)
		0x00,        // iSerialNumber (String Index)
		0x01,        // bNumConfigurations 1
	};

	static const uint8_t logitech_flight_force_config_descriptor[] = {
		0x09,        // bLength
		0x02,        // bDescriptorType (Configuration)
		0x29, 0x00,  // wTotalLength 41
		0x01,        // bNumInterfaces 1
		0x01,        // bConfigurationValue
		0x00,        // iConfiguration (String Index)
		0x80,        // bmAttributes
		0x28,        // bMaxPower 80mA

		0x09,        // bLength
		0x04,        // bDescriptorType (Interface)
		0x00,        // bInterfaceNumber 0
		0x00,        // bAlternateSetting
		0x02,        // bNumEndpoints 2
		0x03,        // bInterfaceClass
		0x00,        // bInterfaceSubClass
		0x00,        // bInterfaceProtocol
		0x00,        // iInterface (String Index)

		0x09,        // bLength
		0x21,        // bDescriptorType (HID)
		0x00, 0x01,  // bcdHID 1.00
		0x21,        // bCountryCode
		0x01,        // bNumDescriptors
		0x22,        // bDescriptorType[0] (HID)
		0x82, 0x00,  // wDescriptorLength[0] 130

		0x07,        // bLength
		0x05,        // bDescriptorType (Endpoint)
		0x81,        // bEndpointAddress (IN/D2H)
		0x03,        // bmAttributes (Interrupt)
		0x08, 0x00,  // wMaxPacketSize 8
		0x0A,        // bInterval 10 (unit depends on device speed)

		0x07,        // bLength
		0x05,        // bDescriptorType (Endpoint)
		0x01,        // bEndpointAddress (OUT/H2D)
		0x03,        // bmAttributes (Interrupt)
		0x08, 0x00,  // wMaxPacketSize 8
		0x0A,        // bInterval 10 (unit depends on device speed)
	};

	static const uint8_t logitech_flight_force_hid_descriptor[] = {
		0x05, 0x01,        // Usage Page (Generic Desktop Ctrls)
		0x09, 0x04,        // Usage (Joystick)
		0xA1, 0x01,        // Collection (Application)
		0xA1, 0x02,        //   Collection (Logical)
		0x09, 0x01,        //     Usage (Pointer)
		0xA1, 0x00,        //     Collection (Physical)
		0x75, 0x08,        //       Report Size (8)
		0x95, 0x02,        //       Report Count (2)
		0x15, 0x00,        //       Logical Minimum (0)
		0x26, 0xFF, 0x00,  //       Logical Maximum (255)
		0x35, 0x00,        //       Physical Minimum (0)
		0x46, 0xFF, 0x00,  //       Physical Maximum (255)
		0x09, 0x30,        //       Usage (X)
		0x09, 0x31,        //       Usage (Y)
		0x81, 0x02,        //       Input (Data,Var,Abs,No Wrap,Linear,Preferred State,No Null Position)
		0x06, 0x00, 0xFF,  //       Usage Page (Vendor Defined 0xFF00)
		0x09, 0x01,        //       Usage (0x01)
		0x75, 0x04,        //       Report Size (4)
		0x95, 0x01,        //       Report Count (1)
		0x25, 0x0F,        //       Logical Maximum (15)
		0x81, 0x02,        //       Input (Data,Var,Abs,No Wrap,Linear,Preferred State,No Null Position)
		0x05, 0x01,        //       Usage Page (Generic Desktop Ctrls)
		0x25, 0x07,        //       Logical Maximum (7)
		0x46, 0x3B, 0x01,  //       Physical Maximum (315)
		0x65, 0x14,        //       Unit (System: English Rotation, Length: Centimeter)
		0x09, 0x39,        //       Usage (Hat switch)
		0x81, 0x42,        //       Input (Data,Var,Abs,No Wrap,Linear,Preferred State,Null State)
		0x75, 0x08,        //       Report Size (8)
		0x26, 0xFF, 0x00,  //       Logical Maximum (255)
		0x46, 0xFF, 0x00,  //       Physical Maximum (255)
		0x09, 0x35,        //       Usage (Rz)
		0x81, 0x02,        //       Input (Data,Var,Abs,No Wrap,Linear,Preferred State,No Null Position)
		0xC0,              //     End Collection
		0x65, 0x00,        //     Unit (None)
		0x75, 0x01,        //     Report Size (1)
		0x95, 0x07,        //     Report Count (7)
		0x25, 0x01,        //     Logical Maximum (1)
		0x45, 0x01,        //     Physical Maximum (1)
		0x05, 0x09,        //     Usage Page (Button)
		0x19, 0x01,        //     Usage Minimum (0x01)
		0x29, 0x07,        //     Usage Maximum (0x07)
		0x81, 0x02,        //     Input (Data,Var,Abs,No Wrap,Linear,Preferred State,No Null Position)
		0x95, 0x01,        //     Report Count (1)
		0x81, 0x01,        //     Input (Const,Array,Abs,No Wrap,Linear,Preferred State,No Null Position)
		0x05, 0x01,        //     Usage Page (Generic Desktop Ctrls)
		0x75, 0x08,        //     Report Size (8)
		0x26, 0xFF, 0x00,  //     Logical Maximum (255)
		0x46, 0xFF, 0x00,  //     Physical Maximum (255)
		0x09, 0x36,        //     Usage (Slider)
		0x81, 0x02,        //     Input (Data,Var,Abs,No Wrap,Linear,Preferred State,No Null Position)
		0x06, 0x00, 0xFF,  //     Usage Page (Vendor Defined 0xFF00)
		0x09, 0x01,        //     Usage (0x01)
		0x95, 0x01,        //     Report Count (1)
		0x81, 0x02,        //     Input (Data,Var,Abs,No Wrap,Linear,Preferred State,No Null Position)
		0xC0,              //   End Collection
		0xA1, 0x02,        //   Collection (Logical)
		0x06, 0x00, 0xFF,  //     Usage Page (Vendor Defined 0xFF00)
		0x09, 0x02,        //     Usage (0x02)
		0x95, 0x08,        //     Report Count (8)
		0x91, 0x02,        //     Output (Data,Var,Abs,No Wrap,Linear,Preferred State,No Null Position,Non-volatile)
		0xC0,              //   End Collection
		0xC0,              // End Collection
	};

	// ---- Aqua Compact Flight Controller ----

	// The ids, the interface count and the endpoint are what the game checks. There is no dump of a real one,
	// so the rest of the descriptors is made up.
	static const USBDescStrings aqua_flight_controller_desc_strings = {
		"",
		"Aqua",
	};

	static const uint8_t aqua_flight_controller_dev_descriptor[] = {
		0x12,        // bLength
		0x01,        // bDescriptorType (Device)
		0x00, 0x01,  // bcdUSB 1.00
		0x00,        // bDeviceClass (OK)
		0x00,        // bDeviceSubClass
		0x00,        // bDeviceProtocol
		0x08,        // bMaxPacketSize0 8
		0xed, 0x0e,  // idVendor 0x0eed (OK)
		0x01, 0x01,  // idProduct 0x0101 (OK)
		0x06, 0x01,  // bcdDevice 1.06
		0x01,        // iManufacturer
		0x00,        // iProduct
		0x00,        // iSerialNumber
		0x01,        // bNumConfigurations 1 (OK)
	};

	static const uint8_t aqua_flight_controller_config_descriptor[] = {
		0x09,        // bLength
		0x02,        // bDescriptorType (Configuration)
		0x19, 0x00,  // wTotalLength 25
		0x01,        // bNumInterfaces 1 (OK)
		0x01,        // bConfigurationValue
		0x00,        // iConfiguration (String Index)
		0x80,        // bmAttributes
		0xC8,        // bMaxPower 400mA

		0x09,        // bLength
		0x04,        // bDescriptorType (Interface)
		0x00,        // bInterfaceNumber 0
		0x00,        // bAlternateSetting
		0x01,        // bNumEndpoints 1
		0xFF,        // bInterfaceClass
		0x00,        // bInterfaceSubClass
		0x00,        // bInterfaceProtocol
		0x00,        // iInterface (String Index)

		0x07,        // bLength
		0x05,        // bDescriptorType (Endpoint)
		0x81,        // bEndpointAddress (IN/D2H) (OK)
		0x03,        // bmAttributes (Interrupt) (OK)
		0x06, 0x00,  // wMaxPacketSize 6
		0x0A,        // bInterval 10 (unit depends on device speed)
	};

} // namespace usb_pad
