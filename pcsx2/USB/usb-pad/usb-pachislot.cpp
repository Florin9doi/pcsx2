// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "Host.h"
#include "IconsPromptFont.h"
#include "StateWrapper.h"
#include "USB/USB.h"
#include "USB/qemu-usb/USBinternal.h"
#include "USB/usb-pad/usb-pachislot.h"
#include "common/Console.h"

// Sammy's slot machine controller for the "Jissen Pachi-Slot Hisshouhou!" and similar games.

namespace usb_pad
{
	static const USBDescStrings desc_strings = {
		"",
		"Sammy CORPORATION",
		"Sammy Pach-slot"};

	static const uint8_t dev_descriptor[] = {
		0x12,        // bLength
		0x01,        // bDescriptorType (Device)
		0x00, 0x01,  // bcdUSB 1.00
		0x00,        // bDeviceClass (Use class information in the Interface Descriptors)
		0x00,        // bDeviceSubClass
		0x00,        // bDeviceProtocol
		0x08,        // bMaxPacketSize0 8
		0x7B, 0x0A,  // idVendor 0x0A7B
		0x01, 0xD0,  // idProduct 0xD001
		0x00, 0x01,  // bcdDevice 1.00
		0x01,        // iManufacturer (String Index)
		0x02,        // iProduct (String Index)
		0x00,        // iSerialNumber (String Index)
		0x01,        // bNumConfigurations 1
	};

	static const uint8_t config_descriptor[] = {
		0x09,        // bLength
		0x02,        // bDescriptorType (Configuration)
		0x22, 0x00,  // wTotalLength 34 - The real controller is configured with an incorrect value
		0x01,        // bNumInterfaces 1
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
		0x81,        // bEndpointAddress (IN/D2H)
		0x03,        // bmAttributes (Interrupt)
		0x08, 0x00,  // wMaxPacketSize 8
		0x0A,        // bInterval 10 (unit depends on device speed)
	};

	static void SetLEDs(PachiSlotState* s, int request, int value, int index)
	{
		static constexpr const char* colors[] = {"off", "red", "blue", "both"};

		PachiSlotState::LEDs leds = {};
		leds.setup = {static_cast<u8>(request), static_cast<u16>(value), static_cast<u16>(index)};
		if (std::memcmp(&s->leds, &leds, sizeof(leds)) == 0)
			return;

		s->leds = leds;
		DevCon.WriteLn("Pachi-slot controller: LEDs sides %03x %03x, stop buttons %s %s %s", static_cast<u32>(leds.side1),
			static_cast<u32>(leds.side2), colors[leds.stop_left], colors[leds.stop_middle], colors[leds.stop_right]);
	}

	static void pachislot_handle_control(USBDevice* dev, USBPacket* p,
		int request, int value, int index, int length, uint8_t* data)
	{
		PachiSlotState* s = USB_CONTAINER_OF(dev, PachiSlotState, dev);

		if ((request & 0xff00) == VendorDeviceOutRequest)
		{
			SetLEDs(s, request, value, index);
			return;
		}

		switch (request)
		{
			default:
				if (usb_desc_handle_control(dev, p, request, value, index, length, data) < 0)
					p->status = USB_RET_STALL;
				break;
		}
	}

	static void pachislot_handle_data(USBDevice* dev, USBPacket* p)
	{
		PachiSlotState* s = USB_CONTAINER_OF(dev, PachiSlotState, dev);

		if (p->pid != USB_TOKEN_IN || p->ep->nr != 1)
		{
			p->status = USB_RET_STALL;
			return;
		}

		usb_packet_copy(p, &s->data, std::min<size_t>(sizeof(s->data), p->buffer_size));
	}

	static void pachislot_unrealize(USBDevice* dev)
	{
		PachiSlotState* s = USB_CONTAINER_OF(dev, PachiSlotState, dev);
		delete s;
	}

	const char* PachiSlotDevice::Name() const
	{
		return TRANSLATE_NOOP("USB", "Pachi-Slot Controller");
	}

	const char* PachiSlotDevice::TypeName() const
	{
		return "PachiSlot";
	}

	const char* PachiSlotDevice::IconName() const
	{
		return ICON_PF_GAMEPAD_ALT;
	}

	USBDevice* PachiSlotDevice::CreateDevice(SettingsInterface& si, u32 port, u32 subtype) const
	{
		PachiSlotState* s = new PachiSlotState();

		s->desc.full = &s->desc_dev;
		s->desc.str = desc_strings;

		if (usb_desc_parse_dev(dev_descriptor, sizeof(dev_descriptor), s->desc, s->desc_dev) < 0)
			goto fail;
		if (usb_desc_parse_config(config_descriptor, sizeof(config_descriptor), s->desc_dev) < 0)
			goto fail;

		s->dev.speed = USB_SPEED_FULL;
		s->dev.klass.handle_attach = usb_desc_attach;
		s->dev.klass.handle_reset = nullptr;
		s->dev.klass.handle_control = pachislot_handle_control;
		s->dev.klass.handle_data = pachislot_handle_data;
		s->dev.klass.unrealize = pachislot_unrealize;
		s->dev.klass.usb_desc = &s->desc;
		s->dev.klass.product_desc = nullptr;

		usb_desc_init(&s->dev);
		usb_ep_init(&s->dev);

		return &s->dev;

	fail:
		pachislot_unrealize(&s->dev);
		return nullptr;
	}

	bool PachiSlotDevice::Freeze(USBDevice* dev, StateWrapper& sw) const
	{
		return true;
	}

	float PachiSlotDevice::GetBindingValue(const USBDevice* dev, u32 bind_index) const
	{
		const PachiSlotState* s = USB_CONTAINER_OF(dev, const PachiSlotState, dev);
		switch (bind_index)
		{
			case CID_SLOT_BET1:
				return s->data.button_bet1;
			case CID_SLOT_BET2:
				return s->data.button_bet2;
			case CID_SLOT_BET3:
				return s->data.button_bet3;
			case CID_SLOT_CREDIT:
				return s->data.button_credit;
			case CID_SLOT_LEVER:
				return s->data.lever;
			case CID_SLOT_STOP_LEFT:
				return s->data.stop_left;
			case CID_SLOT_STOP_MIDDLE:
				return s->data.stop_middle;
			case CID_SLOT_STOP_RIGHT:
				return s->data.stop_right;
			case CID_SLOT_START:
				return s->data.button_start;
			default:
				return 0.0f;
		}
	}

	void PachiSlotDevice::SetBindingValue(USBDevice* dev, u32 bind_index, float value) const
	{
		PachiSlotState* s = USB_CONTAINER_OF(dev, PachiSlotState, dev);
		const bool pressed = (value >= 0.5f);
		switch (bind_index)
		{
			case CID_SLOT_BET1:
				s->data.button_bet1 = pressed;
				break;
			case CID_SLOT_BET2:
				s->data.button_bet2 = pressed;
				break;
			case CID_SLOT_BET3:
				s->data.button_bet3 = pressed;
				break;
			case CID_SLOT_CREDIT:
				s->data.button_credit = pressed;
				break;
			case CID_SLOT_LEVER:
				s->data.lever = pressed;
				break;
			case CID_SLOT_STOP_LEFT:
				s->data.stop_left = pressed;
				break;
			case CID_SLOT_STOP_MIDDLE:
				s->data.stop_middle = pressed;
				break;
			case CID_SLOT_STOP_RIGHT:
				s->data.stop_right = pressed;
				break;
			case CID_SLOT_START:
				s->data.button_start = pressed;
				break;
			default:
				break;
		}
	}

	std::span<const InputBindingInfo> PachiSlotDevice::Bindings(u32 subtype) const
	{
		static constexpr const InputBindingInfo bindings[] = {
			{"Bet1", TRANSLATE_NOOP("USB", "Bet 1 (Up)"), nullptr, InputBindingInfo::Type::Button, CID_SLOT_BET1, GenericInputBinding::DPadUp},
			{"Bet2", TRANSLATE_NOOP("USB", "Bet 2 (Down)"), nullptr, InputBindingInfo::Type::Button, CID_SLOT_BET2, GenericInputBinding::DPadDown},
			{"Bet3", TRANSLATE_NOOP("USB", "Bet 3 (Circle)"), nullptr, InputBindingInfo::Type::Button, CID_SLOT_BET3, GenericInputBinding::Circle},
			{"Credit", TRANSLATE_NOOP("USB", "Credit"), nullptr, InputBindingInfo::Type::Button, CID_SLOT_CREDIT, GenericInputBinding::L2},
			{"Lever", TRANSLATE_NOOP("USB", "Lever"), nullptr, InputBindingInfo::Type::Button, CID_SLOT_LEVER, GenericInputBinding::R2},
			{"StopLeft", TRANSLATE_NOOP("USB", "Stop Left"), nullptr, InputBindingInfo::Type::Button, CID_SLOT_STOP_LEFT, GenericInputBinding::Square},
			{"StopMiddle", TRANSLATE_NOOP("USB", "Stop Middle (Cross)"), nullptr, InputBindingInfo::Type::Button, CID_SLOT_STOP_MIDDLE, GenericInputBinding::Cross},
			{"StopRight", TRANSLATE_NOOP("USB", "Stop Right"), nullptr, InputBindingInfo::Type::Button, CID_SLOT_STOP_RIGHT, GenericInputBinding::Triangle},
			{"Start", TRANSLATE_NOOP("USB", "Start"), nullptr, InputBindingInfo::Type::Button, CID_SLOT_START, GenericInputBinding::Start},
		};

		return bindings;
	}
} // namespace usb_pad
