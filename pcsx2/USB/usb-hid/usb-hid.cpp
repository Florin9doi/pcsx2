/*
 * QEMU USB HID devices
 *
 * Copyright (c) 2005 Fabrice Bellard
 * Copyright (c) 2007 OpenMoko, Inc.  (andrew@openedhand.com)
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */

#include "Host.h"
#include "Input/InputManager.h"
#include "StateWrapper.h"
#include "USB/USB.h"
#include "USB/deviceproxy.h"
#include "USB/qemu-usb/USBinternal.h"
#include "USB/qemu-usb/desc.h"
#include "USB/usb-hid/usb-hid.h"

#include "IconsPromptFont.h"
#include "common/Console.h"

#include <algorithm>

namespace usb_hid
{
	struct UsbHIDState
	{
		explicit UsbHIDState(u32 port_);

		USBDevice dev{};
		USBDesc desc{};
		USBDescDevice desc_dev{};

		USBEndpoint* intr = nullptr;
		HIDState hid{};

		u32 port = 0;
		float trackball_accum_x = 0.0f;
		float trackball_accum_y = 0.0f;

		std::map<u32, u8> keycode_mapping; // host key code -> HID usage

		void SetKeycodeMapping();

		void QueueMouseAxisState(InputPointerAxis axis, float delta);
		void QueueTrackballAxisState(InputPointerAxis axis, float delta);
		void QueueMouseButtonState(InputButton button, bool pressed);
	};

	enum
	{
		STR_MANUFACTURER = 1,
		STR_PRODUCT_MOUSE,
		STR_PRODUCT_TABLET,
		STR_PRODUCT_KEYBOARD,
		STR_SERIALNUMBER,
		STR_CONFIG_MOUSE,
		STR_CONFIG_TABLET,
		STR_CONFIG_KEYBOARD,
	};

	static const USBDescStrings desc_strings = {
		"QEMU",
		"QEMU USB Mouse",
		"QEMU USB Tablet",
		"QEMU USB Keyboard",
		"42", /* == remote wakeup works */
		"HID Mouse",
		"HID Tablet",
		"HID Keyboard",
	};


	static const USBDescStrings beatmania_dadada_desc_strings = {
		"",
		"KONAMI CPJ1",
		"USB JIS Mini Keyboard",
	};

	/* mostly the same values as the Bochs USB Mouse device */
	static const uint8_t qemu_mouse_dev_descriptor[] = {
		0x12, /*  u8 bLength; */
		0x01, /*  u8 bDescriptorType; Device */
		0x10, 0x00, /*  u16 bcdUSB; v1.0 */

		0x00, /*  u8  bDeviceClass; */
		0x00, /*  u8  bDeviceSubClass; */
		0x00, /*  u8  bDeviceProtocol; [ low/full speeds only ] */
		0x08, /*  u8  bMaxPacketSize0; 8 Bytes */

		0x27, 0x06, /*  u16 idVendor; */
		0x01, 0x00, /*  u16 idProduct; */
		0x00, 0x00, /*  u16 bcdDevice */

		STR_MANUFACTURER, /*  u8  iManufacturer; */
		STR_PRODUCT_MOUSE, /*  u8  iProduct; */
		STR_SERIALNUMBER, /*  u8  iSerialNumber; */
		0x01 /*  u8  bNumConfigurations; */
	};

	static const uint8_t qemu_mouse_config_descriptor[] = {
		/* one configuration */
		0x09, /*  u8  bLength; */
		0x02, /*  u8  bDescriptorType; Configuration */
		0x22, 0x00, /*  u16 wTotalLength; */
		0x01, /*  u8  bNumInterfaces; (1) */
		0x01, /*  u8  bConfigurationValue; */
		0x04, /*  u8  iConfiguration; */
		0xa0, /*  u8  bmAttributes;
                 Bit 7: must be set,
                     6: Self-powered,
                     5: Remote wakeup,
                     4..0: resvd */
		50, /*  u8  MaxPower; */

		/* USB 1.1:
     * USB 2.0, single TT organization (mandatory):
     *  one interface, protocol 0
     *
     * USB 2.0, multiple TT organization (optional):
     *  two interfaces, protocols 1 (like single TT)
     *  and 2 (multiple TT mode) ... config is
     *  sometimes settable
     *  NOT IMPLEMENTED
     */

		/* one interface */
		0x09, /*  u8  if_bLength; */
		0x04, /*  u8  if_bDescriptorType; Interface */
		0x00, /*  u8  if_bInterfaceNumber; */
		0x00, /*  u8  if_bAlternateSetting; */
		0x01, /*  u8  if_bNumEndpoints; */
		0x03, /*  u8  if_bInterfaceClass; */
		0x01, /*  u8  if_bInterfaceSubClass; */
		0x02, /*  u8  if_bInterfaceProtocol; [usb1.1 or single tt] */
		0x05, /*  u8  if_iInterface; */

		/* HID descriptor */
		0x09, /*  u8  bLength; */
		0x21, /*  u8 bDescriptorType; */
		0x01, 0x00, /*  u16 HID_class */
		0x00, /*  u8 country_code */
		0x01, /*  u8 num_descriptors */
		0x22, /*  u8 type; Report */
		52, 0, /*  u16 len */

		/* one endpoint (status change endpoint) */
		0x07, /*  u8  ep_bLength; */
		0x05, /*  u8  ep_bDescriptorType; Endpoint */
		0x81, /*  u8  ep_bEndpointAddress; IN Endpoint 1 */
		0x03, /*  u8  ep_bmAttributes; Interrupt */
		0x04, 0x00, /*  u16 ep_wMaxPacketSize; */
		0x0a, /*  u8  ep_bInterval; (255ms -- usb 2.0 spec) */
	};

	[[maybe_unused]] static const uint8_t qemu_tablet_config_descriptor[] = {
		/* one configuration */
		0x09, /*  u8  bLength; */
		0x02, /*  u8  bDescriptorType; Configuration */
		0x22, 0x00, /*  u16 wTotalLength; */
		0x01, /*  u8  bNumInterfaces; (1) */
		0x01, /*  u8  bConfigurationValue; */
		0x04, /*  u8  iConfiguration; */
		0xa0, /*  u8  bmAttributes;
                 Bit 7: must be set,
                     6: Self-powered,
                     5: Remote wakeup,
                     4..0: resvd */
		50, /*  u8  MaxPower; */

		/* USB 1.1:
     * USB 2.0, single TT organization (mandatory):
     *  one interface, protocol 0
     *
     * USB 2.0, multiple TT organization (optional):
     *  two interfaces, protocols 1 (like single TT)
     *  and 2 (multiple TT mode) ... config is
     *  sometimes settable
     *  NOT IMPLEMENTED
     */

		/* one interface */
		0x09, /*  u8  if_bLength; */
		0x04, /*  u8  if_bDescriptorType; Interface */
		0x00, /*  u8  if_bInterfaceNumber; */
		0x00, /*  u8  if_bAlternateSetting; */
		0x01, /*  u8  if_bNumEndpoints; */
		0x03, /*  u8  if_bInterfaceClass; */
		0x01, /*  u8  if_bInterfaceSubClass; */
		0x02, /*  u8  if_bInterfaceProtocol; [usb1.1 or single tt] */
		0x05, /*  u8  if_iInterface; */

		/* HID descriptor */
		0x09, /*  u8  bLength; */
		0x21, /*  u8 bDescriptorType; */
		0x01, 0x00, /*  u16 HID_class */
		0x00, /*  u8 country_code */
		0x01, /*  u8 num_descriptors */
		0x22, /*  u8 type; Report */
		74, 0, /*  u16 len */

		/* one endpoint (status change endpoint) */
		0x07, /*  u8  ep_bLength; */
		0x05, /*  u8  ep_bDescriptorType; Endpoint */
		0x81, /*  u8  ep_bEndpointAddress; IN Endpoint 1 */
		0x03, /*  u8  ep_bmAttributes; Interrupt */
		0x08, 0x00, /*  u16 ep_wMaxPacketSize; */
		0x0a, /*  u8  ep_bInterval; (255ms -- usb 2.0 spec) */
	};

	static const uint8_t qemu_mouse_hid_report_descriptor[] = {
		0x05, 0x01, /* Usage Page (Generic Desktop) */
		0x09, 0x02, /* Usage (Mouse) */
		0xa1, 0x01, /* Collection (Application) */
		0x09, 0x01, /*   Usage (Pointer) */
		0xa1, 0x00, /*   Collection (Physical) */
		0x05, 0x09, /*     Usage Page (Button) */
		0x19, 0x01, /*     Usage Minimum (1) */
		0x29, 0x03, /*     Usage Maximum (3) */
		0x15, 0x00, /*     Logical Minimum (0) */
		0x25, 0x01, /*     Logical Maximum (1) */
		0x95, 0x03, /*     Report Count (3) */
		0x75, 0x01, /*     Report Size (1) */
		0x81, 0x02, /*     Input (Data, Variable, Absolute) */
		0x95, 0x01, /*     Report Count (1) */
		0x75, 0x05, /*     Report Size (5) */
		0x81, 0x01, /*     Input (Constant) */
		0x05, 0x01, /*     Usage Page (Generic Desktop) */
		0x09, 0x30, /*     Usage (X) */
		0x09, 0x31, /*     Usage (Y) */
		0x09, 0x38, /*     Usage (Wheel) */
		0x15, 0x81, /*     Logical Minimum (-0x7f) */
		0x25, 0x7f, /*     Logical Maximum (0x7f) */
		0x75, 0x08, /*     Report Size (8) */
		0x95, 0x03, /*     Report Count (3) */
		0x81, 0x06, /*     Input (Data, Variable, Relative) */
		0xc0, /*   End Collection */
		0xc0, /* End Collection */
	};

	static const uint8_t qemu_tablet_hid_report_descriptor[] = {
		0x05, 0x01, /* Usage Page (Generic Desktop) */
		0x09, 0x02, /* Usage (Mouse) */
		0xa1, 0x01, /* Collection (Application) */
		0x09, 0x01, /*   Usage (Pointer) */
		0xa1, 0x00, /*   Collection (Physical) */
		0x05, 0x09, /*     Usage Page (Button) */
		0x19, 0x01, /*     Usage Minimum (1) */
		0x29, 0x03, /*     Usage Maximum (3) */
		0x15, 0x00, /*     Logical Minimum (0) */
		0x25, 0x01, /*     Logical Maximum (1) */
		0x95, 0x03, /*     Report Count (3) */
		0x75, 0x01, /*     Report Size (1) */
		0x81, 0x02, /*     Input (Data, Variable, Absolute) */
		0x95, 0x01, /*     Report Count (1) */
		0x75, 0x05, /*     Report Size (5) */
		0x81, 0x01, /*     Input (Constant) */
		0x05, 0x01, /*     Usage Page (Generic Desktop) */
		0x09, 0x30, /*     Usage (X) */
		0x09, 0x31, /*     Usage (Y) */
		0x15, 0x00, /*     Logical Minimum (0) */
		0x26, 0xff, 0x7f, /*     Logical Maximum (0x7fff) */
		0x35, 0x00, /*     Physical Minimum (0) */
		0x46, 0xff, 0x7f, /*     Physical Maximum (0x7fff) */
		0x75, 0x10, /*     Report Size (16) */
		0x95, 0x02, /*     Report Count (2) */
		0x81, 0x02, /*     Input (Data, Variable, Absolute) */
		0x05, 0x01, /*     Usage Page (Generic Desktop) */
		0x09, 0x38, /*     Usage (Wheel) */
		0x15, 0x81, /*     Logical Minimum (-0x7f) */
		0x25, 0x7f, /*     Logical Maximum (0x7f) */
		0x35, 0x00, /*     Physical Minimum (same as logical) */
		0x45, 0x00, /*     Physical Maximum (same as logical) */
		0x75, 0x08, /*     Report Size (8) */
		0x95, 0x01, /*     Report Count (1) */
		0x81, 0x06, /*     Input (Data, Variable, Relative) */
		0xc0, /*   End Collection */
		0xc0, /* End Collection */
	};

	static const uint8_t beatmania_dev_desc[] = {
		0x12, /*  u8 bLength; */
		0x01, /*  u8 bDescriptorType; Device */
		WBVAL(0x110), /*  u16 bcdUSB; v1.10 */

		0x00, /*  u8  bDeviceClass; */
		0x00, /*  u8  bDeviceSubClass; */
		0x00, /*  u8  bDeviceProtocol; [ low/full speeds only ] */
		0x08, /*  u8  bMaxPacketSize0; 8 Bytes */

		//  0x27, 0x06, /*  u16 idVendor; */
		WBVAL(0x0510),
		// 0x01, 0x00, /*  u16 idProduct; */
		WBVAL(0x0002),
		WBVAL(0x0020), /*  u16 bcdDevice */

		1, /*  u8  iManufacturer; */
		2, /*  u8  iProduct; */
		0, /*  u8  iSerialNumber; */
		0x01 /*  u8  bNumConfigurations; */
	};

	static const uint8_t beatmania_config_desc[] = {
		0x09, // bLength
		0x02, // bDescriptorType (Configuration)
		0x22, 0x00, // wTotalLength 34
		0x01, // bNumInterfaces 1
		0x01, // bConfigurationValue
		0x02, // iConfiguration (String Index)
		0xA0, // bmAttributes Remote Wakeup
		0x14, // bMaxPower 40mA

		0x09, // bLength
		0x04, // bDescriptorType (Interface)
		0x00, // bInterfaceNumber 0
		0x00, // bAlternateSetting
		0x01, // bNumEndpoints 1
		0x03, // bInterfaceClass
		0x01, // bInterfaceSubClass
		0x01, // bInterfaceProtocol
		0x00, // iInterface (String Index)

		0x09, // bLength
		0x21, // bDescriptorType (HID)
		0x10, 0x01, // bcdHID 1.10
		0x0F, // bCountryCode
		0x01, // bNumDescriptors
		0x22, // bDescriptorType[0] (HID)
		0x44, 0x00, // wDescriptorLength[0] 68

		0x07, // bLength
		0x05, // bDescriptorType (Endpoint)
		0x81, // bEndpointAddress (IN/D2H)
		0x03, // bmAttributes (Interrupt)
		0x08, 0x00, // wMaxPacketSize 8
		0x0A, // bInterval 10 (unit depends on device speed)

		// 34 bytes
	};

	static const uint8_t beatmania_dadada_hid_report_descriptor[] = {
		0x05, 0x01, // Usage Page (Generic Desktop Ctrls)
		0x09, 0x06, // Usage (Keyboard)
		0xA1, 0x01, // Collection (Application)
		0x05, 0x07, //   Usage Page (Kbrd/Keypad)
		0x19, 0xE0, //   Usage Minimum (0xE0)
		0x29, 0xE7, //   Usage Maximum (0xE7)
		0x15, 0x00, //   Logical Minimum (0)
		0x25, 0x01, //   Logical Maximum (1)
		0x75, 0x01, //   Report Size (1)
		0x95, 0x08, //   Report Count (8)
		0x81, 0x02, //   Input (Data,Var,Abs,No Wrap,Linear,Preferred State,No Null Position)
		0x75, 0x08, //   Report Size (8)
		0x95, 0x01, //   Report Count (1)
		0x81, 0x01, //   Input (Const,Array,Abs,No Wrap,Linear,Preferred State,No Null Position)
		0x05, 0x07, //   Usage Page (Kbrd/Keypad)
		0x19, 0x00, //   Usage Minimum (0x00)
		0x29, 0xFF, //   Usage Maximum (0xFF)
		0x15, 0x00, //   Logical Minimum (0)
		0x26, 0xFF, 0x00, //   Logical Maximum (255)
		0x75, 0x08, //   Report Size (8)
		0x95, 0x06, //   Report Count (6)
		0x81, 0x00, //   Input (Data,Array,Abs,No Wrap,Linear,Preferred State,No Null Position)
		0x05, 0x08, //   Usage Page (LEDs)
		0x19, 0x01, //   Usage Minimum (Num Lock)
		0x29, 0x05, //   Usage Maximum (Kana)
		0x15, 0x00, //   Logical Minimum (0)
		0x25, 0x01, //   Logical Maximum (1)
		0x75, 0x01, //   Report Size (1)
		0x95, 0x05, //   Report Count (5)
		0x91, 0x02, //   Output (Data,Var,Abs,No Wrap,Linear,Preferred State,No Null Position,Non-volatile)
		0x75, 0x03, //   Report Size (3)
		0x95, 0x01, //   Report Count (1)
		0x91, 0x01, //   Output (Const,Array,Abs,No Wrap,Linear,Preferred State,No Null Position,Non-volatile)
		0xC0, // End Collection

		// 68 bytes
	};

	// USB HID usage (keyboard page) of each host key. The keyboard sends these in its reports, the guest applies its own
	// layout. Several host keys may give the same usage: the keypad without Num Lock, Backtab (Shift+Tab).
	static constexpr const std::pair<u8, const char*> s_key_usages[] = {
		{0x04, "A"},
		{0x05, "B"},
		{0x06, "C"},
		{0x07, "D"},
		{0x08, "E"},
		{0x09, "F"},
		{0x0A, "G"},
		{0x0B, "H"},
		{0x0C, "I"},
		{0x0D, "J"},
		{0x0E, "K"},
		{0x0F, "L"},
		{0x10, "M"},
		{0x11, "N"},
		{0x12, "O"},
		{0x13, "P"},
		{0x14, "Q"},
		{0x15, "R"},
		{0x16, "S"},
		{0x17, "T"},
		{0x18, "U"},
		{0x19, "V"},
		{0x1A, "W"},
		{0x1B, "X"},
		{0x1C, "Y"},
		{0x1D, "Z"},
		{0x1E, "1"},
		{0x1F, "2"},
		{0x20, "3"},
		{0x21, "4"},
		{0x22, "5"},
		{0x23, "6"},
		{0x24, "7"},
		{0x25, "8"},
		{0x26, "9"},
		{0x27, "0"},
		{0x28, "Return"},
		{0x29, "Escape"},
		{0x2A, "Backspace"},
		{0x2B, "Backtab"},
		{0x2B, "Tab"},
		{0x2C, "Space"},
		{0x2D, "Minus"},
		{0x2E, "Equal"},
		{0x2F, "BracketLeft"},
		{0x30, "BracketRight"},
		{0x31, "Backslash"},
		{0x33, "Semicolon"},
		{0x34, "Apostrophe"},
		{0x35, "QuoteLeft"}, // grave and tilde
		{0x36, "Comma"},
		{0x37, "Period"},
		{0x38, "Slash"},
		{0x39, "CapsLock"},
		{0x3A, "F1"},
		{0x3B, "F2"},
		{0x3C, "F3"},
		{0x3D, "F4"},
		{0x3E, "F5"},
		{0x3F, "F6"},
		{0x40, "F7"},
		{0x41, "F8"},
		{0x42, "F9"},
		{0x43, "F10"},
		{0x44, "F11"},
		{0x45, "F12"},
		{0x46, "Print"},
		{0x46, "SysReq"},
		{0x47, "ScrollLock"},
		{0x48, "Pause"},
		{0x49, "Insert"},
		{0x4A, "Home"},
		{0x4B, "PageUp"},
		{0x4C, "Delete"},
		{0x4D, "End"},
		{0x4E, "PageDown"},
		{0x4F, "Right"},
		{0x50, "Left"},
		{0x51, "Down"},
		{0x52, "Up"},
		{0x53, "NumLock"},
		{0x54, "NumpadSlash"},
		{0x55, "Asterisk"},
		{0x55, "NumpadAsterisk"},
		{0x56, "NumpadMinus"},
		{0x57, "NumpadPlus"},
		{0x58, "NumpadReturn"},
		{0x59, "Numpad1"},
		{0x59, "NumpadEnd"},
		{0x5A, "Numpad2"},
		{0x5A, "NumpadDown"},
		{0x5B, "Numpad3"},
		{0x5B, "NumpadPageDown"},
		{0x5C, "Numpad4"},
		{0x5C, "NumpadLeft"},
		{0x5D, "Numpad5"},
		{0x5D, "NumpadClear"},
		{0x5E, "Numpad6"},
		{0x5E, "NumpadRight"},
		{0x5F, "Numpad7"},
		{0x5F, "NumpadHome"},
		{0x60, "Numpad8"},
		{0x60, "NumpadUp"},
		{0x61, "Numpad9"},
		{0x61, "NumpadPageUp"},
		{0x62, "Numpad0"},
		{0x62, "NumpadInsert"},
		{0x63, "NumpadDelete"},
		{0x63, "NumpadPeriod"},
		{0x64, "Less"},
		{0x65, "Menu"},
		{0x68, "NumpadEqual"},
		{0x74, "Open"},
		{0x75, "Help"},
		{0x78, "Stop"},
		{0x7A, "Undo"},
		{0x7B, "Cut"},
		{0x7C, "Copy"},
		{0x7D, "Paste"},
		{0x7E, "Find"},
		{0x7F, "VolumeMute"},
		{0x80, "VolumeUp"},
		{0x81, "VolumeDown"},
		{0x85, "NumpadComma"},
		{0x88, "Hiragana"},
		{0x88, "Hiragana_Katakana"},
		{0x88, "Katakana"},
		{0x89, "yen"},
		{0x8A, "Henkan"},
		{0x8B, "Muhenkan"},
		{0xE0, "Control"},
		{0xE1, "Shift"},
		{0xE2, "Alt"},
		{0xE3, "Meta"},
	};

	static void usb_hid_changed(HIDState* hs)
	{
		UsbHIDState* us = USB_CONTAINER_OF(hs, UsbHIDState, hid);

		usb_wakeup(us->intr, 0);
	}

	static void usb_hid_handle_reset(USBDevice* dev)
	{
		UsbHIDState* us = USB_CONTAINER_OF(dev, UsbHIDState, dev);

		hid_reset(&us->hid);
	}

	static void usb_hid_handle_control(USBDevice* dev, USBPacket* p,
		int request, int value, int index, int length, uint8_t* data)
	{
		UsbHIDState* us = USB_CONTAINER_OF(dev, UsbHIDState, dev);
		HIDState* hs = &us->hid;
		int ret;

		DevCon.WriteLn("usb-hid: req %04X val: %04X idx: %04X len: %d\n", request, value, index, length);
		ret = usb_desc_handle_control(dev, p, request, value, index, length, data);
		if (ret >= 0)
		{
			return;
		}

		switch (request)
		{
				/* hid specific requests */
			case InterfaceRequest | USB_REQ_GET_DESCRIPTOR:
				switch (value >> 8)
				{
					case 0x22:
						if (hs->kind == HID_MOUSE)
						{
							memcpy(data, qemu_mouse_hid_report_descriptor,
								sizeof(qemu_mouse_hid_report_descriptor));
							p->actual_length = sizeof(qemu_mouse_hid_report_descriptor);
						}
						else if (hs->kind == HID_TABLET)
						{
							memcpy(data, qemu_tablet_hid_report_descriptor,
								sizeof(qemu_tablet_hid_report_descriptor));
							p->actual_length = sizeof(qemu_tablet_hid_report_descriptor);
						}
						else if (hs->kind == HID_KEYBOARD)
						{
							p->actual_length = sizeof(beatmania_dadada_hid_report_descriptor);
							memcpy(data, beatmania_dadada_hid_report_descriptor, p->actual_length);
						}
						break;
					default:
						goto fail;
				}
				break;
			case GET_REPORT:
				if (hs->kind == HID_MOUSE || hs->kind == HID_TABLET)
				{
					p->actual_length = hid_pointer_poll(hs, data, length);
				}
				else if (hs->kind == HID_KEYBOARD)
				{
					p->actual_length = hid_keyboard_poll(hs, data, length);
				}
				break;
			case SET_REPORT:
				if (hs->kind == HID_KEYBOARD)
				{
					p->actual_length = hid_keyboard_write(hs, data, length);
				}
				else
				{
					goto fail;
				}
				break;
			case GET_PROTOCOL:
				if (hs->kind != HID_KEYBOARD && hs->kind != HID_MOUSE)
				{
					goto fail;
				}
				data[0] = hs->protocol;
				p->actual_length = 1;
				break;
			case SET_PROTOCOL:
				if (hs->kind != HID_KEYBOARD && hs->kind != HID_MOUSE)
				{
					goto fail;
				}
				hs->protocol = value;
				break;
			case GET_IDLE:
				data[0] = hs->idle;
				p->actual_length = 1;
				break;
			case SET_IDLE:
				hs->idle = (uint8_t)(value >> 8);
				DevCon.WriteLn("IDLE %d\n", hs->idle);
				hid_set_next_idle(hs);
				if (hs->kind == HID_MOUSE || hs->kind == HID_TABLET)
				{
					hid_pointer_activate(hs);
				}
				break;
			default:
			fail:
				p->status = USB_RET_STALL;
				break;
		}
	}

	static void usb_hid_handle_data(USBDevice* dev, USBPacket* p)
	{
		UsbHIDState* us = USB_CONTAINER_OF(dev, UsbHIDState, dev);
		HIDState* hs = &us->hid;
		uint8_t buf[16];
		size_t len = 0;

		switch (p->pid)
		{
			case USB_TOKEN_IN:
				if (p->ep->nr == 1)
				{
					if (hs->kind == HID_MOUSE || hs->kind == HID_TABLET)
					{
						hid_pointer_activate(hs);
					}
					if (!hid_has_events(hs))
					{
						p->status = USB_RET_NAK;
						return;
					}
					hid_set_next_idle(hs);
					if (hs->kind == HID_MOUSE || hs->kind == HID_TABLET)
					{
						len = hid_pointer_poll(hs, buf, p->buffer_size);
					}
					else if (hs->kind == HID_KEYBOARD)
					{
						len = hid_keyboard_poll(hs, buf, p->buffer_size);
					}
					usb_packet_copy(p, buf, len);
				}
				else
				{
					goto fail;
				}
				break;
			case USB_TOKEN_OUT:
			default:
			fail:
				p->status = USB_RET_STALL;
				break;
		}
	}

	static void usb_hid_unrealize(USBDevice* dev)
	{
		UsbHIDState* us = USB_CONTAINER_OF(dev, UsbHIDState, dev);
		hid_free(&us->hid);
		delete us;
	}

	UsbHIDState::UsbHIDState(u32 port_)
		: port(port_)
	{
	}

	// NOTE: This is really cruddy, reusing qemu's stuff here, when we could just do
	// it ourselves. But this code isn't used often enough to make it worthwhile.

	void UsbHIDState::QueueMouseButtonState(InputButton button, bool pressed)
	{
		InputEvent evt;
		evt.type = INPUT_EVENT_KIND_BTN;
		evt.u.btn.button = button;
		evt.u.btn.down = pressed;
		hid.ptr.eh_entry(&hid, &evt);
		hid.ptr.eh_sync(&hid);
	}

	void UsbHIDState::QueueMouseAxisState(InputPointerAxis axis, float delta)
	{
		if (axis < InputPointerAxis::WheelX)
		{
			// x/y
			InputEvent evt;
			evt.type = INPUT_EVENT_KIND_REL;
			evt.u.rel.axis = static_cast<InputAxis>(axis);
			evt.u.rel.value = static_cast<s64>(delta);
			hid.ptr.eh_entry(&hid, &evt);
			hid.ptr.eh_sync(&hid);
		}
		else if (axis == InputPointerAxis::WheelY)
		{
			InputEvent evt;
			evt.type = INPUT_EVENT_KIND_BTN;
			evt.u.btn.button = (delta > 0.0f) ? INPUT_BUTTON_WHEEL_UP : INPUT_BUTTON_WHEEL_DOWN;
			evt.u.btn.down = true;
			hid.ptr.eh_entry(&hid, &evt);
			hid.ptr.eh_sync(&hid);
		}
	}

	void UsbHIDState::QueueTrackballAxisState(InputPointerAxis axis, float delta)
	{
		static constexpr float TRACKBALL_SCALE = 0.5f;

		if (axis >= InputPointerAxis::WheelX)
		{
			QueueMouseAxisState(axis, delta);
			return;
		}

		if (InputManager::IsPointerButtonPressed(0, INPUT_BUTTON_LEFT))
		{
			trackball_accum_x = 0.0f;
			trackball_accum_y = 0.0f;
			return;
		}

		float& accum = (axis == InputPointerAxis::X) ? trackball_accum_x : trackball_accum_y;
		accum += delta * TRACKBALL_SCALE;

		const s64 movement = static_cast<s64>(accum);
		if (movement == 0)
			return;

		accum -= static_cast<float>(movement);
		const s64 step = std::clamp<s64>(movement, -127, 127);

		InputEvent evt;
		evt.type = INPUT_EVENT_KIND_REL;
		evt.u.rel.axis = static_cast<InputAxis>(axis);
		evt.u.rel.value = step;
		hid.ptr.eh_entry(&hid, &evt);
		hid.ptr.eh_sync(&hid);
	}

	void UsbHIDState::SetKeycodeMapping()
	{
		for (const auto& [usage, name] : s_key_usages)
		{
			std::optional<u32> hkeycode(InputManager::ConvertHostKeyboardStringToCode(name));
			if (!hkeycode.has_value())
			{
				DevCon.WriteLn("(UsbHIDState): Missing host mapping for key '%s'", name);
				continue;
			}

			keycode_mapping.emplace(hkeycode.value(), usage);
		}
	}

	USBDevice* HIDKbdDevice::CreateDevice(SettingsInterface& si, u32 port, u32 subtype) const
	{
		UsbHIDState* s = new UsbHIDState(port);
		s->desc.full = &s->desc_dev;
		s->desc.str = beatmania_dadada_desc_strings;

		if (usb_desc_parse_dev(beatmania_dev_desc, sizeof(beatmania_dev_desc), s->desc, s->desc_dev) < 0)
			goto fail;
		if (usb_desc_parse_config(beatmania_config_desc, sizeof(beatmania_config_desc), s->desc_dev) < 0)
			goto fail;

		s->dev.speed = USB_SPEED_FULL;
		s->dev.klass.handle_attach = usb_desc_attach;
		s->dev.klass.handle_reset = usb_hid_handle_reset;
		s->dev.klass.handle_control = usb_hid_handle_control;
		s->dev.klass.handle_data = usb_hid_handle_data;
		s->dev.klass.unrealize = usb_hid_unrealize;
		s->dev.klass.usb_desc = &s->desc;
		s->dev.klass.product_desc = s->desc.str[2];

		usb_desc_init(&s->dev);
		usb_ep_init(&s->dev);
		s->intr = usb_ep_get(&s->dev, USB_TOKEN_IN, 1);
		hid_init(&s->hid, HID_KEYBOARD, usb_hid_changed);

		usb_hid_handle_reset(&s->dev);

		s->SetKeycodeMapping();

		return &s->dev;
	fail:
		usb_hid_unrealize(&s->dev);
		return nullptr;
	}

	void HIDKbdDevice::SetBindingValue(USBDevice* dev, u32 bind, float value) const
	{
		UsbHIDState* s = USB_CONTAINER_OF(dev, UsbHIDState, dev);

		const auto it = s->keycode_mapping.find(bind);
		if (it == s->keycode_mapping.end())
			return;

		hid_keyboard_event(&s->hid, it->second, (value >= 0.5f));
	}

	const char* HIDKbdDevice::Name() const
	{
		return TRANSLATE_NOOP("USB", "HID Keyboard (Konami)");
	}

	const char* HIDKbdDevice::TypeName() const
	{
		return "hidkbd";
	}

	const char* HIDKbdDevice::IconName() const
	{
		return ICON_PF_KEYBOARD_ALT;
	}

	std::span<const InputBindingInfo> HIDKbdDevice::Bindings(u32 subtype) const
	{
		static constexpr const InputBindingInfo info[] = {
			{"Keyboard", TRANSLATE_NOOP("USB", "Keyboard"), nullptr, InputBindingInfo::Type::Keyboard, 0, GenericInputBinding::Unknown},
		};
		return info;
	}

	bool HIDKbdDevice::Freeze(USBDevice* dev, StateWrapper& sw) const
	{
		UsbHIDState* s = USB_CONTAINER_OF(dev, UsbHIDState, dev);

		if (!sw.DoMarker("HIDKbdDevice"))
			return false;

		sw.DoPODArray(s->hid.kbd.keycodes, std::size(s->hid.kbd.keycodes));
		sw.Do(&s->hid.kbd.modifiers);
		sw.Do(&s->hid.kbd.leds);
		sw.DoPODArray(s->hid.kbd.key, std::size(s->hid.kbd.key));
		sw.Do(&s->hid.kbd.keys);

		sw.Do(&s->hid.head);
		sw.Do(&s->hid.n);
		sw.Do(&s->hid.protocol);
		sw.Do(&s->hid.idle);

		return !sw.HasError();
	}

	static USBDevice* CreateMouseLikeDevice(u32 port)
	{
		UsbHIDState* s = new UsbHIDState(port);

		s->desc.full = &s->desc_dev;
		s->desc.str = desc_strings;

		if (usb_desc_parse_dev(qemu_mouse_dev_descriptor, sizeof(qemu_mouse_dev_descriptor), s->desc, s->desc_dev) < 0)
			goto fail;
		if (usb_desc_parse_config(qemu_mouse_config_descriptor, sizeof(qemu_mouse_config_descriptor), s->desc_dev) < 0)
			goto fail;

		s->dev.speed = USB_SPEED_FULL;
		s->dev.klass.handle_attach = usb_desc_attach;
		s->dev.klass.handle_reset = usb_hid_handle_reset;
		s->dev.klass.handle_control = usb_hid_handle_control;
		s->dev.klass.handle_data = usb_hid_handle_data;
		s->dev.klass.unrealize = usb_hid_unrealize;
		s->dev.klass.usb_desc = &s->desc;
		s->dev.klass.product_desc = s->desc.str[STR_CONFIG_MOUSE];

		usb_desc_init(&s->dev);
		usb_ep_init(&s->dev);
		s->intr = usb_ep_get(&s->dev, USB_TOKEN_IN, 1);
		hid_init(&s->hid, HID_MOUSE, usb_hid_changed);

		usb_hid_handle_reset(&s->dev);

		return &s->dev;
	fail:
		usb_hid_unrealize(&s->dev);
		return nullptr;
	}

	USBDevice* HIDMouseDevice::CreateDevice(SettingsInterface& si, u32 port, u32 subtype) const
	{
		return CreateMouseLikeDevice(port);
	}

	const char* HIDMouseDevice::Name() const
	{
		return TRANSLATE_NOOP("USB", "HID Mouse");
	}

	const char* HIDMouseDevice::TypeName() const
	{
		return "hidmouse";
	}

	const char* HIDMouseDevice::IconName() const
	{
		return ICON_PF_MOUSE;
	}

	bool HIDMouseDevice::Freeze(USBDevice* dev, StateWrapper& sw) const
	{
		UsbHIDState* s = USB_CONTAINER_OF(dev, UsbHIDState, dev);

		if (!sw.DoMarker("HIDMouseDevice"))
			return false;

		sw.DoPODArray(s->hid.ptr.queue, std::size(s->hid.ptr.queue));
		sw.Do(&s->hid.ptr.mouse_grabbed);

		sw.Do(&s->hid.head);
		sw.Do(&s->hid.n);
		sw.Do(&s->hid.protocol);
		sw.Do(&s->hid.idle);

		return !sw.HasError();
	}

	std::span<const InputBindingInfo> HIDMouseDevice::Bindings(u32 subtype) const
	{
		static constexpr const InputBindingInfo info[] = {
			{"Pointer", TRANSLATE_NOOP("USB", "Pointer"), nullptr, InputBindingInfo::Type::Pointer, INPUT_BUTTON__MAX, GenericInputBinding::Unknown},
			{"LeftButton", TRANSLATE_NOOP("USB", "Left Button"), nullptr, InputBindingInfo::Type::Button, INPUT_BUTTON_LEFT, GenericInputBinding::Unknown},
			{"RightButton", TRANSLATE_NOOP("USB", "Right Button"), nullptr, InputBindingInfo::Type::Button, INPUT_BUTTON_RIGHT, GenericInputBinding::Unknown},
			{"MiddleButton", TRANSLATE_NOOP("USB", "Middle Button"), nullptr, InputBindingInfo::Type::Button, INPUT_BUTTON_MIDDLE, GenericInputBinding::Unknown},
		};
		return info;
	}

	float HIDMouseDevice::GetBindingValue(const USBDevice* dev, u32 bind) const
	{
		const UsbHIDState* s = USB_CONTAINER_OF(dev, const UsbHIDState, dev);

		if (bind >= INPUT_BUTTON__MAX)
		{
			// axis, don't bother returning, we don't have an absolute value here anyway
			return 0.0f;
		}

		const int index = (s->hid.n ? s->hid.head : s->hid.head - 1);
		const HIDPointerEvent* e = &s->hid.ptr.queue[index & QUEUE_MASK];

		static const int bmap[INPUT_BUTTON__MAX] = {
			/*[INPUT_BUTTON_LEFT] =*/0x01,
			/*[INPUT_BUTTON_MIDDLE] =*/0x04,
			/*[INPUT_BUTTON_RIGHT] =*/0x02,
			0, 0, 0, 0};

		return ((e->buttons_state & bmap[bind]) != 0) ? 1.0f : 0.0f;
	}

	void HIDMouseDevice::SetBindingValue(USBDevice* dev, u32 bind, float value) const
	{
		UsbHIDState* s = USB_CONTAINER_OF(dev, UsbHIDState, dev);

		if (bind < INPUT_BUTTON__MAX)
			s->QueueMouseButtonState(static_cast<InputButton>(bind), (value >= 0.5f));
		else
			s->QueueMouseAxisState(static_cast<InputPointerAxis>(bind - INPUT_BUTTON__MAX), value);
	}

	USBDevice* TrackballDevice::CreateDevice(SettingsInterface& si, u32 port, u32 subtype) const
	{
		return CreateMouseLikeDevice(port);
	}

	const char* TrackballDevice::Name() const
	{
		return TRANSLATE_NOOP("USB", "Trackball");
	}

	const char* TrackballDevice::TypeName() const
	{
		return "trackball";
	}

	const char* TrackballDevice::IconName() const
	{
		return ICON_PF_MOUSE;
	}

	bool TrackballDevice::Freeze(USBDevice* dev, StateWrapper& sw) const
	{
		UsbHIDState* s = USB_CONTAINER_OF(dev, UsbHIDState, dev);

		if (!sw.DoMarker("TrackballDevice"))
			return false;

		sw.DoPODArray(s->hid.ptr.queue, std::size(s->hid.ptr.queue));
	sw.Do(&s->hid.ptr.mouse_grabbed);
	sw.Do(&s->trackball_accum_x);
	sw.Do(&s->trackball_accum_y);

	sw.Do(&s->hid.head);
		sw.Do(&s->hid.n);
		sw.Do(&s->hid.protocol);
		sw.Do(&s->hid.idle);

		return !sw.HasError();
	}

	std::span<const InputBindingInfo> TrackballDevice::Bindings(u32 subtype) const
	{
		return HIDMouseDevice().Bindings(subtype);
	}

	float TrackballDevice::GetBindingValue(const USBDevice* dev, u32 bind) const
	{
		return HIDMouseDevice().GetBindingValue(dev, bind);
	}

	void TrackballDevice::SetBindingValue(USBDevice* dev, u32 bind, float value) const
	{
		UsbHIDState* s = USB_CONTAINER_OF(dev, UsbHIDState, dev);

		if (bind < INPUT_BUTTON__MAX)
			s->QueueMouseButtonState(static_cast<InputButton>(bind), (value >= 0.5f));
		else
			s->QueueTrackballAxisState(static_cast<InputPointerAxis>(bind - INPUT_BUTTON__MAX), value);
	}
} // namespace usb_hid
