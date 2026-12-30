// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: MIT

/*
 * QEMU USB HUB emulation
 *
 * Copyright (c) 2005 Fabrice Bellard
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

#include "USB/usb-hub/usb-hub.h"

#include "Host.h"
#include "IconsPromptFont.h"
#include "StateWrapper.h"
#include "USB/USB.h"
#include "USB/qemu-usb/USBinternal.h"
#include "USB/qemu-usb/desc.h"

#include "common/Assertions.h"

#include <cstring>

namespace usb_hub
{
	// Class requests (USB 1.1, 11.16.2)
	enum : int
	{
		ClearHubFeature = 0x2000 | USB_REQ_CLEAR_FEATURE,
		ClearPortFeature = 0x2300 | USB_REQ_CLEAR_FEATURE,
		GetHubDescriptor = 0xa000 | USB_REQ_GET_DESCRIPTOR,
		GetHubStatus = 0xa000 | USB_REQ_GET_STATUS,
		GetPortStatus = 0xa300 | USB_REQ_GET_STATUS,
		SetHubFeature = 0x2000 | USB_REQ_SET_FEATURE,
		SetPortFeature = 0x2300 | USB_REQ_SET_FEATURE,
	};

	// wPortStatus, the low five bits are the same in wPortChange
	enum : u16
	{
		PORT_STAT_CONNECTION = 0x0001,
		PORT_STAT_ENABLE = 0x0002,
		PORT_STAT_SUSPEND = 0x0004,
		PORT_STAT_OVERCURRENT = 0x0008,
		PORT_STAT_RESET = 0x0010,
		PORT_STAT_POWER = 0x0100,
		PORT_STAT_LOW_SPEED = 0x0200,
	};

	// Feature selectors
	enum : int
	{
		PORT_ENABLE = 1,
		PORT_SUSPEND = 2,
		PORT_RESET = 4,
		PORT_POWER = 8,
		PORT_C_CONNECTION = 16,
		PORT_C_ENABLE = 17,
		PORT_C_SUSPEND = 18,
		PORT_C_OVERCURRENT = 19,
		PORT_C_RESET = 20,
	};

	static const USBDescStrings desc_strings = {
		"",
		"PCSX2",
		"USB Hub",
	};

	static constexpr u8 hub_dev_desc[] = {
		0x12,       // bLength
		0x01,       // bDescriptorType (Device)
		0x10, 0x01, // bcdUSB 1.10
		0x09,       // bDeviceClass (Hub)
		0x00,       // bDeviceSubClass
		0x00,       // bDeviceProtocol
		0x08,       // bMaxPacketSize0 8
		0x09, 0x04, // idVendor 0x0409 (the hub QEMU uses)
		0xAA, 0x55, // idProduct 0x55AA
		0x01, 0x01, // bcdDevice 1.01
		0x01,       // iManufacturer (String Index)
		0x02,       // iProduct (String Index)
		0x00,       // iSerialNumber (String Index)
		0x01,       // bNumConfigurations 1
	};

	static constexpr u8 hub_config_desc[] = {
		0x09,       // bLength
		0x02,       // bDescriptorType (Configuration)
		0x19, 0x00, // wTotalLength 25
		0x01,       // bNumInterfaces 1
		0x01,       // bConfigurationValue
		0x00,       // iConfiguration (String Index)
		0xE0,       // bmAttributes Self Powered, Remote Wakeup
		0x00,       // bMaxPower 0mA

		0x09, // bLength
		0x04, // bDescriptorType (Interface)
		0x00, // bInterfaceNumber 0
		0x00, // bAlternateSetting
		0x01, // bNumEndpoints 1
		0x09, // bInterfaceClass (Hub)
		0x00, // bInterfaceSubClass
		0x00, // bInterfaceProtocol
		0x00, // iInterface (String Index)

		0x07,       // bLength
		0x05,       // bDescriptorType (Endpoint)
		0x81,       // bEndpointAddress (IN/D2H)
		0x03,       // bmAttributes (Interrupt)
		0x01, 0x00, // wMaxPacketSize 1
		0xFF,       // bInterval 255
	};

	static_assert(USB::NUM_HUB_PORTS <= 7, "The status and the descriptor have one byte of port bits");

	static constexpr u8 hub_hub_desc[] = {
		0x09,               // bLength
		0x29,               // bDescriptorType (Hub)
		USB::NUM_HUB_PORTS, // bNbrPorts
		0x0A, 0x00,         // wHubCharacteristics (no power switching, overcurrent protection per port)
		0x01,               // bPwrOn2PwrGood 2ms
		0x00,               // bHubContrCurrent 0mA
		0x00,               // DeviceRemovable (all)
		0xFF,               // PortPwrCtrlMask
	};

	struct HubPort
	{
		USBPort port{};
		u16 status = 0; // wPortStatus
		u16 change = 0; // wPortChange
	};

	struct HubState
	{
		USBDevice dev{};
		USBDesc desc{};
		USBDescDevice desc_dev{};

		USBEndpoint* intr = nullptr;
		HubPort ports[USB::NUM_HUB_PORTS];
	};

	// Unlike QEMU, C_PORT_ENABLE is never set, that is only for ports disabled by an error (USB 1.1, 11.16.2.6.2.2).
	static void UpdateConnection(HubPort& port)
	{
		const USBDevice* dev = port.port.dev;
		const u16 old_status = port.status;

		port.status &= ~(PORT_STAT_CONNECTION | PORT_STAT_LOW_SPEED);
		if (dev && dev->attached)
			port.status |= PORT_STAT_CONNECTION | ((dev->speed == USB_SPEED_LOW) ? PORT_STAT_LOW_SPEED : 0);

		port.change |= (port.status ^ old_status) & PORT_STAT_CONNECTION;
	}

	static void Disconnect(HubPort& port)
	{
		if (port.status & PORT_STAT_CONNECTION)
			port.change |= PORT_STAT_CONNECTION;
		port.status &= ~(PORT_STAT_CONNECTION | PORT_STAT_ENABLE | PORT_STAT_SUSPEND | PORT_STAT_LOW_SPEED);
	}

	static void Resume(HubPort& port)
	{
		if (port.status & PORT_STAT_SUSPEND)
		{
			port.status &= ~PORT_STAT_SUSPEND;
			port.change |= PORT_STAT_SUSPEND;
		}
	}

	// The device is gone or was reset, a packet it still works on has to be cancelled by the host controller.
	static void hub_child_detach(USBPort* port, USBDevice* child)
	{
		HubState* s = static_cast<HubState*>(port->opaque);
		if (s->dev.port)
			s->dev.port->ops->child_detach(s->dev.port, child);
	}

	static void hub_attach(USBPort* port)
	{
		HubState* s = static_cast<HubState*>(port->opaque);

		port->dev->port = port;

		// A device which is replaced at once has to look disconnected first, drivers ignore a change bit for a port which is
		// still connected. In that case hub_handle_data connects it, after the host has seen that the old one is gone.
		HubPort& hub_port = s->ports[port->index];
		if (!(hub_port.change & PORT_STAT_CONNECTION))
			UpdateConnection(hub_port);
		usb_wakeup(s->intr, 0);
	}

	static void hub_detach(USBPort* port)
	{
		HubState* s = static_cast<HubState*>(port->opaque);

		hub_child_detach(port, port->dev);
		Disconnect(s->ports[port->index]);
		usb_wakeup(s->intr, 0);
	}

	static void hub_wakeup(USBPort* port)
	{
		HubState* s = static_cast<HubState*>(port->opaque);

		Resume(s->ports[port->index]);
		usb_wakeup(s->intr, 0);
	}

	static void hub_complete(USBPort* port, USBPacket* packet)
	{
		HubState* s = static_cast<HubState*>(port->opaque);
		s->dev.port->ops->complete(s->dev.port, packet);
	}

	static USBPortOps hub_port_ops = {
		.attach = hub_attach,
		.detach = hub_detach,
		.child_detach = hub_child_detach,
		.wakeup = hub_wakeup,
		.complete = hub_complete,
	};

	static USBDevice* hub_find_device(USBDevice* dev, u8 addr)
	{
		HubState* s = USB_CONTAINER_OF(dev, HubState, dev);

		for (HubPort& port : s->ports)
		{
			if (!(port.status & PORT_STAT_ENABLE))
				continue;

			if (USBDevice* downstream = usb_find_device(&port.port, addr))
				return downstream;
		}

		return nullptr;
	}

	static void hub_handle_reset(USBDevice* dev)
	{
		HubState* s = USB_CONTAINER_OF(dev, HubState, dev);

		for (HubPort& port : s->ports)
		{
			if (port.port.dev)
				hub_child_detach(&port.port, port.port.dev);

			port.status = PORT_STAT_POWER;
			port.change = 0;
			UpdateConnection(port);
		}
	}

	static bool SetFeature(HubState* s, HubPort& port, int feature)
	{
		switch (feature)
		{
			case PORT_SUSPEND:
				if (port.status & PORT_STAT_ENABLE)
					port.status |= PORT_STAT_SUSPEND;
				return true;

			case PORT_RESET:
				// Done at once, the host only sees that it has ended.
				port.status &= ~PORT_STAT_SUSPEND;
				if (port.port.dev && port.port.dev->attached)
				{
					usb_device_reset(port.port.dev);
					port.status |= PORT_STAT_ENABLE;
				}
				port.change |= PORT_STAT_RESET;
				usb_wakeup(s->intr, 0);
				return true;

			case PORT_POWER:
				return true; // always on

			default:
				return false;
		}
	}

	static bool ClearFeature(HubPort& port, int feature)
	{
		switch (feature)
		{
			case PORT_ENABLE:
				port.status &= ~(PORT_STAT_ENABLE | PORT_STAT_SUSPEND);
				return true;

			case PORT_SUSPEND:
				Resume(port);
				return true;

			case PORT_POWER:
				return true; // always on

			case PORT_C_CONNECTION:
			case PORT_C_ENABLE:
			case PORT_C_SUSPEND:
			case PORT_C_OVERCURRENT:
			case PORT_C_RESET:
				port.change &= ~(1 << (feature - PORT_C_CONNECTION));
				return true;

			default:
				return false;
		}
	}

	static void hub_handle_control(USBDevice* dev, USBPacket* p, int request, int value, int index, int length, u8* data)
	{
		HubState* s = USB_CONTAINER_OF(dev, HubState, dev);

		if (usb_desc_handle_control(dev, p, request, value, index, length, data) >= 0)
			return;

		// The ports are numbered from 1.
		HubPort* port = (index >= 1 && index <= static_cast<int>(USB::NUM_HUB_PORTS)) ? &s->ports[index - 1] : nullptr;
		bool handled = false;

		switch (request)
		{
			case GetHubDescriptor:
				std::memcpy(data, hub_hub_desc, sizeof(hub_hub_desc));
				p->actual_length = sizeof(hub_hub_desc);
				handled = true;
				break;

			case GetHubStatus:
				std::memset(data, 0, 4);
				p->actual_length = 4;
				handled = true;
				break;

			case GetPortStatus:
				if (port)
				{
					data[0] = static_cast<u8>(port->status);
					data[1] = static_cast<u8>(port->status >> 8);
					data[2] = static_cast<u8>(port->change);
					data[3] = static_cast<u8>(port->change >> 8);
					p->actual_length = 4;
					handled = true;
				}
				break;

			case SetHubFeature:
			case ClearHubFeature:
				handled = (value == 0 || value == 1); // C_HUB_LOCAL_POWER, C_HUB_OVER_CURRENT
				break;

			case SetPortFeature:
				handled = port && SetFeature(s, *port, value);
				break;

			case ClearPortFeature:
				handled = port && ClearFeature(*port, value);
				break;

			case EndpointOutRequest | USB_REQ_CLEAR_FEATURE:
				handled = true; // the endpoint never halts
				break;

			default:
				break;
		}

		if (!handled)
			p->status = USB_RET_STALL;
	}

	static void hub_handle_data(USBDevice* dev, USBPacket* p)
	{
		HubState* s = USB_CONTAINER_OF(dev, HubState, dev);

		if (p->pid != USB_TOKEN_IN || p->ep->nr != 1)
		{
			p->status = USB_RET_STALL;
			return;
		}

		// Bit 0 is the hub itself.
		u8 changed = 0;
		for (u32 i = 0; i < USB::NUM_HUB_PORTS; i++)
		{
			if (!s->ports[i].change)
				UpdateConnection(s->ports[i]);
			if (s->ports[i].change)
				changed |= 1 << (i + 1);
		}

		if (!changed)
			p->status = USB_RET_NAK;
		else if (p->buffer_size < 1)
			p->status = USB_RET_BABBLE;
		else
			usb_packet_copy(p, &changed, 1);
	}

	static void hub_unrealize(USBDevice* dev)
	{
		delete USB_CONTAINER_OF(dev, HubState, dev);
	}

	USBPort* GetPort(USBDevice* hub, u32 index)
	{
		pxAssert(index < USB::NUM_HUB_PORTS);
		return &USB_CONTAINER_OF(hub, HubState, dev)->ports[index].port;
	}

	void DisconnectPort(USBDevice* hub, u32 index)
	{
		pxAssert(index < USB::NUM_HUB_PORTS);
		Disconnect(USB_CONTAINER_OF(hub, HubState, dev)->ports[index]);
	}

	const char* HubDevice::Name() const
	{
		return TRANSLATE_NOOP("USB", "USB Hub");
	}

	const char* HubDevice::TypeName() const
	{
		return "Hub";
	}

	const char* HubDevice::IconName() const
	{
		return ICON_PF_USB;
	}

	bool HubDevice::Freeze(USBDevice* dev, StateWrapper& sw) const
	{
		HubState* s = USB_CONTAINER_OF(dev, HubState, dev);

		if (!sw.DoMarker("HubState"))
			return false;

		for (HubPort& port : s->ports)
		{
			sw.Do(&port.status);
			sw.Do(&port.change);
		}

		return !sw.HasError();
	}

	USBDevice* HubDevice::CreateDevice(SettingsInterface& si, u32 port, u32 subtype) const
	{
		HubState* s = new HubState();
		s->desc.full = &s->desc_dev;
		s->desc.str = desc_strings;

		if (usb_desc_parse_dev(hub_dev_desc, sizeof(hub_dev_desc), s->desc, s->desc_dev) < 0 ||
			usb_desc_parse_config(hub_config_desc, sizeof(hub_config_desc), s->desc_dev) < 0)
		{
			delete s;
			return nullptr;
		}

		s->dev.speed = USB_SPEED_FULL;
		s->dev.klass.find_device = hub_find_device;
		s->dev.klass.handle_attach = usb_desc_attach;
		s->dev.klass.handle_reset = hub_handle_reset;
		s->dev.klass.handle_control = hub_handle_control;
		s->dev.klass.handle_data = hub_handle_data;
		s->dev.klass.unrealize = hub_unrealize;
		s->dev.klass.usb_desc = &s->desc;
		s->dev.klass.product_desc = s->desc.str[2];

		usb_desc_init(&s->dev);
		usb_ep_init(&s->dev);
		s->intr = usb_ep_get(&s->dev, USB_TOKEN_IN, 1);

		for (u32 i = 0; i < USB::NUM_HUB_PORTS; i++)
		{
			USBPort& hub_port = s->ports[i].port;
			hub_port.opaque = s;
			hub_port.index = static_cast<int>(i);
			hub_port.ops = &hub_port_ops;
			hub_port.speedmask = USB_SPEED_MASK_LOW | USB_SPEED_MASK_FULL;
			s->ports[i].status = PORT_STAT_POWER;
		}

		return &s->dev;
	}
} // namespace usb_hub
