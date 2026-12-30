// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "Host.h"
#include "IconsPromptFont.h"
#include "StateWrapper.h"
#include "USB/USB.h"
#include "USB/qemu-usb/USBinternal.h"
#include "USB/usb-radio/usb-radio.h"
#include "common/Console.h"
#include "fmt/format.h"

// FM radio which came with "Xtreme FM". The sound went to the radio's own output and not to the console, so there is nothing to play here.

namespace usb_radio
{
	// The real strings aren't known.
	static const USBDescStrings desc_strings = {
		"",
		"Xtreme FM",
		"Xtreme FM Radio",
		"1"};

	static const uint8_t dev_descriptor[] = {
		0x12,        // bLength
		0x01,        // bDescriptorType (Device)
		0x10, 0x01,  // bcdUSB 1.10
		0x00,        // bDeviceClass (Use class information in the Interface Descriptors)
		0x00,        // bDeviceSubClass
		0x00,        // bDeviceProtocol
		0x08,        // bMaxPacketSize0 8
		0xb4, 0x04,  // idVendor 0x04b4
		0x02, 0x20,  // idProduct 0x2002
		0x02, 0x02,  // bcdDevice 2.02
		0x01,        // iManufacturer (String Index)
		0x02,        // iProduct (String Index)
		0x03,        // iSerialNumber (String Index)
		0x01,        // bNumConfigurations 1
	};

	static const uint8_t config_descriptor[] = {
		0x09,        // bLength
		0x02,        // bDescriptorType (Configuration)
		0x19, 0x00,  // wTotalLength 25
		0x01,        // bNumInterfaces 1
		0x01,        // bConfigurationValue
		0x00,        // iConfiguration (String Index)
		0xA0,        // bmAttributes
		0x32,        // bMaxPower 100mA

		0x09,        // bLength
		0x04,        // bDescriptorType (Interface)
		0x00,        // bInterfaceNumber 0
		0x00,        // bAlternateSetting
		0x01,        // bNumEndpoints 1
		0x00,        // bInterfaceClass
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

	static constexpr int REQ_TUNE = 0x4210; // vendor request to an endpoint
	static constexpr int TUNE_OFF = 0x200;

	static void ShowFrequency(const RadioState* s)
	{
		Host::AddKeyedOSDMessage(fmt::format("usb_radio_{}", s->port),
			s->frequency ? fmt::format(TRANSLATE_FS("USB", "FM radio: {:.2f} MHz (no sound)"), s->frequency / 100.0f) :
						   TRANSLATE_STR("USB", "FM radio: off"),
			Host::OSD_QUICK_DURATION);
	}

	static void radio_handle_control(USBDevice* dev, USBPacket* p,
		int request, int value, int index, int length, uint8_t* data)
	{
		RadioState* s = USB_CONTAINER_OF(dev, RadioState, dev);

		switch (request)
		{
			case REQ_TUNE: // Oscillator of the tuner in steps of 12.5 kHz, 10.675 MHz above the station.
			{
				const u32 frequency = (value == TUNE_OFF) ? 0 : static_cast<u32>(std::max((value * 5 - 4270 + 2) / 4, 0));
				if (s->frequency != frequency)
				{
					s->frequency = frequency;
					DevCon.WriteLn("FM radio: tuned to %u (%04x)", frequency, value);
					ShowFrequency(s);
				}
				break;
			}
			default:
				if (usb_desc_handle_control(dev, p, request, value, index, length, data) < 0)
					p->status = USB_RET_STALL;
				break;
		}
	}

	static void radio_handle_data(USBDevice* dev, USBPacket* p)
	{
		RadioState* s = USB_CONTAINER_OF(dev, RadioState, dev);

		if (p->pid != USB_TOKEN_IN || p->ep->nr != 1)
		{
			p->status = USB_RET_STALL;
			return;
		}

		// There are no real stations, pretend that there is one at every full MHz.
		s->data.station = (s->frequency != 0 && s->frequency % 100 == 0);
		usb_packet_copy(p, &s->data, std::min<size_t>(sizeof(s->data), p->buffer_size));
	}

	static void radio_unrealize(USBDevice* dev)
	{
		RadioState* s = USB_CONTAINER_OF(dev, RadioState, dev);
		delete s;
	}

	const char* RadioDevice::Name() const
	{
		return TRANSLATE_NOOP("USB", "FM Radio (Xtreme FM)");
	}

	const char* RadioDevice::TypeName() const
	{
		return "FMRadio";
	}

	const char* RadioDevice::IconName() const
	{
		return ICON_PF_USB;
	}

	USBDevice* RadioDevice::CreateDevice(SettingsInterface& si, u32 port, u32 subtype) const
	{
		RadioState* s = new RadioState();
		s->port = port;

		s->desc.full = &s->desc_dev;
		s->desc.str = desc_strings;

		if (usb_desc_parse_dev(dev_descriptor, sizeof(dev_descriptor), s->desc, s->desc_dev) < 0)
			goto fail;
		if (usb_desc_parse_config(config_descriptor, sizeof(config_descriptor), s->desc_dev) < 0)
			goto fail;

		s->dev.speed = USB_SPEED_FULL;
		s->dev.klass.handle_attach = usb_desc_attach;
		s->dev.klass.handle_reset = nullptr;
		s->dev.klass.handle_control = radio_handle_control;
		s->dev.klass.handle_data = radio_handle_data;
		s->dev.klass.unrealize = radio_unrealize;
		s->dev.klass.usb_desc = &s->desc;
		s->dev.klass.product_desc = nullptr;

		usb_desc_init(&s->dev);
		usb_ep_init(&s->dev);

		return &s->dev;

	fail:
		radio_unrealize(&s->dev);
		return nullptr;
	}

	bool RadioDevice::Freeze(USBDevice* dev, StateWrapper& sw) const
	{
		RadioState* s = USB_CONTAINER_OF(dev, RadioState, dev);

		if (!sw.DoMarker("RadioDevice"))
			return false;

		sw.Do(&s->frequency);
		return !sw.HasError();
	}
} // namespace usb_radio
