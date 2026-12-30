// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "USB/usb-link/usb-link.h"

#include "Host.h"
#include "IconsPromptFont.h"
#include "StateWrapper.h"
#include "USB/USB.h"
#include "USB/qemu-usb/USBinternal.h"
#include "USB/qemu-usb/desc.h"
#include "USB/qemu-usb/qusb.h"
#include "USB/usb-modem/modem-line.h"

#include "common/Console.h"

#include <algorithm>
#include <array>

namespace usb_link
{
	static constexpr u32 MAX_PACKET_SIZE = 64;

	// The software on both sides only sends whole blocks of this size.
	static constexpr u32 BLOCK_SIZE = 4096;

	static constexpr int DEFAULT_PORT = 23010;

	// Status bits of the PL-2301, see the Linux driver plusb.c
	static constexpr u8 STATUS_TX_READY = 1 << 5;
	static constexpr u8 STATUS_PEER_EXISTS = 1 << 0;

	// X-Port expects the endpoints in this order and only opens the two bulk endpoints.
	// The rest of the descriptors is not from a real cable.
	// clang-format off
	static constexpr u8 s_device_descriptor[] = {
		0x12, 0x01, 0x10, 0x01, // USB 1.1
		0xff, 0x00, 0xff, MAX_PACKET_SIZE,
		0x7b, 0x06, 0x00, 0x00, // 067b:0000
		0x00, 0x01, // Version 1.00
		0x01, 0x02, 0x00, // Strings
		0x01, // bNumConfigurations
	};
	static constexpr u8 s_config_descriptor[] = {
		0x09, 0x02, 0x27, 0x00, // wTotalLength 39
		0x01, 0x01, 0x00, 0xa0, 0x32, // Remote wakeup, 100 mA
		0x09, 0x04, 0x00, 0x00, 0x03, 0xff, 0x00, 0xff, 0x00, // Interface
		0x07, 0x05, 0x81, 0x03, 0x01, 0x00, 0x01, // Interrupt in
		0x07, 0x05, 0x02, 0x02, MAX_PACKET_SIZE, 0x00, 0x00, // Bulk out
		0x07, 0x05, 0x83, 0x02, MAX_PACKET_SIZE, 0x00, 0x00, // Bulk in
	};
	// clang-format on

	static const USBDescStrings s_strings = {"", "Prolific Technology Inc.", "USB Host-to-Host Link"};

	struct LinkState
	{
		explicit LinkState(u32 port_)
			: port(port_)
		{
		}

		USBDevice dev{};
		USBDesc desc{};
		USBDescDevice desc_dev{};

		const u32 port;
		int tcp_port = 0;
		usb_modem::TcpListener listener;
		std::unique_ptr<usb_modem::Line> line;

		std::vector<u8> rx; // From the PC, not read by the PS2 yet
		u32 rx_position = 0; // Bytes of the current block which the PS2 has read
		s32 last_status = -1;

		void Listen(int new_port)
		{
			if (new_port == tcp_port)
				return;
			tcp_port = new_port;
			listener.Close();
			if (tcp_port == 0)
				return;
			if (listener.Listen(static_cast<u16>(tcp_port), true))
				Console.WriteLn("Link Cable: Waiting for the PC side on port %d.", tcp_port);
			else
				Console.Error("Link Cable: Can't open port %d.", tcp_port);
		}

		/// The PS2 waits for whole blocks. It would mix up an unfinished one with the data of the next connection.
		void FinishBlock()
		{
			const u32 position = static_cast<u32>((rx_position + rx.size()) % BLOCK_SIZE);
			if (position != 0)
				rx.resize(rx.size() + BLOCK_SIZE - position);
		}

		void Disconnect()
		{
			if (!line)
				return;
			line.reset();
			FinishBlock();
			Console.WriteLn("Link Cable: The PC side has disconnected.");
		}

		void Poll()
		{
			if (!line)
			{
				line = listener.Accept();
				if (!line)
					return;
				Console.WriteLn("Link Cable: The PC side has connected.");
			}

			line->Poll();
			if (rx.size() < BLOCK_SIZE)
				line->Read(rx, BLOCK_SIZE);
			if (line->GetStatus() != usb_modem::Line::Status::Connected)
				Disconnect();
		}
	};

	static void link_handle_reset(USBDevice* dev)
	{
		LinkState* s = USB_CONTAINER_OF(dev, LinkState, dev);
		s->last_status = -1;
	}

	static void link_handle_control(USBDevice* dev, USBPacket* p, int request, int value, int index, int length, uint8_t* data)
	{
		enum : u8
		{
			CLEAR_FEATURES = 1,
			SET_FEATURES = 3,
		};

		if (usb_desc_handle_control(dev, p, request, value, index, length, data) >= 0)
			return;

		// Other drivers use these to reset the pipes. X-Port doesn't, so this needs proper testing.
		if (request == (VendorDeviceOutRequest | CLEAR_FEATURES) || request == (VendorDeviceOutRequest | SET_FEATURES))
			return;

		p->status = USB_RET_STALL;
	}

	static void link_handle_data(USBDevice* dev, USBPacket* p)
	{
		LinkState* s = USB_CONTAINER_OF(dev, LinkState, dev);
		const u8 endpoint = p->ep->nr;
		s->Poll();

		if (p->pid == USB_TOKEN_OUT && endpoint == 2)
		{
			if (s->line && !s->line->CanWrite())
			{
				p->status = USB_RET_NAK;
				return;
			}

			// Without a PC the data is dropped, so that the PS2 gets back to waiting for the next command.
			std::vector<u8> data(p->buffer_size);
			usb_packet_copy(p, data.data(), data.size());
			if (s->line)
				s->line->Write(data.data(), data.size());
		}
		else if (p->pid == USB_TOKEN_IN && endpoint == 3)
		{
			// The controller asks for all packets of a transfer at once, and less data would end the transfer.
			const u32 size = std::min<u32>(p->buffer_size, BLOCK_SIZE - s->rx_position);
			if (size == 0 || s->rx.size() < size)
			{
				p->status = USB_RET_NAK;
				return;
			}
			usb_packet_copy(p, s->rx.data(), size);
			s->rx.erase(s->rx.begin(), s->rx.begin() + size);
			s->rx_position = (s->rx_position + size) % BLOCK_SIZE;
		}
		else if (p->pid == USB_TOKEN_IN && endpoint == 1)
		{
			u8 status = STATUS_TX_READY | (s->line ? STATUS_PEER_EXISTS : 0);
			if (status == s->last_status)
			{
				p->status = USB_RET_NAK;
				return;
			}
			s->last_status = status;
			usb_packet_copy(p, &status, sizeof(status));
		}
		else
		{
			p->status = USB_RET_STALL;
		}
	}

	static void link_handle_destroy(USBDevice* dev)
	{
		delete USB_CONTAINER_OF(dev, LinkState, dev);
	}

	static int GetTcpPort(SettingsInterface& si, u32 port, const char* devname)
	{
		return std::clamp(USB::GetConfigInt(si, port, devname, "tcp_port", DEFAULT_PORT), 0, 65535);
	}

	USBDevice* LinkCableDevice::CreateDevice(SettingsInterface& si, u32 port, u32 subtype) const
	{
		LinkState* s = new LinkState(port);
		s->dev.speed = USB_SPEED_FULL;
		s->desc.full = &s->desc_dev;
		s->desc.str = s_strings;
		if (usb_desc_parse_dev(s_device_descriptor, sizeof(s_device_descriptor), s->desc, s->desc_dev) < 0 ||
			usb_desc_parse_config(s_config_descriptor, sizeof(s_config_descriptor), s->desc_dev) < 0)
		{
			delete s;
			return nullptr;
		}

		s->dev.klass.handle_attach = usb_desc_attach;
		s->dev.klass.handle_reset = link_handle_reset;
		s->dev.klass.handle_control = link_handle_control;
		s->dev.klass.handle_data = link_handle_data;
		s->dev.klass.unrealize = link_handle_destroy;
		s->dev.klass.usb_desc = &s->desc;
		s->dev.klass.product_desc = s->desc.str[2];

		usb_desc_init(&s->dev);
		usb_ep_init(&s->dev);
		link_handle_reset(&s->dev);
		s->Listen(GetTcpPort(si, port, TypeName()));
		return &s->dev;
	}

	const char* LinkCableDevice::Name() const
	{
		return TRANSLATE_NOOP("USB", "Link Cable (X-Port, SharkPort)");
	}

	const char* LinkCableDevice::TypeName() const
	{
		return "linkcable";
	}

	const char* LinkCableDevice::IconName() const
	{
		return ICON_PF_USB;
	}

	bool LinkCableDevice::Freeze(USBDevice* dev, StateWrapper& sw) const
	{
		LinkState* s = USB_CONTAINER_OF(dev, LinkState, dev);

		if (!sw.DoMarker("LinkCableDevice"))
			return false;

		sw.Do(&s->rx);
		sw.Do(&s->rx_position);
		if (sw.IsReading())
		{
			// The PC side doesn't know about the state, it has to connect again.
			s->rx_position %= BLOCK_SIZE;
			s->line.reset();
			s->FinishBlock();
			s->last_status = -1;
		}
		return !sw.HasError();
	}

	std::span<const SettingInfo> LinkCableDevice::Settings(u32 subtype) const
	{
		static constexpr SettingInfo info[] = {
			{SettingInfo::Type::Integer, "tcp_port", TRANSLATE_NOOP("USB", "Port for the PC Side"),
				TRANSLATE_NOOP("USB", "TCP port which stands for the PC's end of the cable. Use tools/xport.py to copy saves. "
									  "Only programs on this computer can connect. 0 disables it."),
				"23010", "0", "65535", "1", "%d", nullptr, nullptr, 1.0f},
		};
		return info;
	}

	void LinkCableDevice::UpdateSettings(USBDevice* dev, SettingsInterface& si) const
	{
		LinkState* s = USB_CONTAINER_OF(dev, LinkState, dev);
		s->Listen(GetTcpPort(si, s->port, TypeName()));
	}
} // namespace usb_link
