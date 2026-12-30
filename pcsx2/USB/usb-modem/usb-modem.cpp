// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "USB/usb-modem/usb-modem.h"

#include "Host.h"
#include "IconsPromptFont.h"
#include "StateWrapper.h"
#include "USB/USB.h"
#include "USB/qemu-usb/USBinternal.h"
#include "USB/qemu-usb/desc.h"
#include "USB/qemu-usb/qusb.h"
#include "USB/usb-modem/modem-at.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace usb_modem
{
	enum Model : u32
	{
		// The settings and the save states contain the index, only add new ones at the end.
		OMRON,
		SUNTAC,
		CONEXANT,
		MULTITECH,
	};

	static const char* s_model_names[] = {
		"Omron Viaggio (ME56PS2)",
		"Suntac OnlineStation (MS56KPS2)",
		"Conexant SmartSCM (P2GATE DFML-560/P2)",
		"Multi-Tech MultiMobileUSB",
	};

	static constexpr u32 MAX_PACKET_SIZE = 64;
	static constexpr u8 MULTITECH_CDC_CONFIG = 2;

	// 16550 modem status and line status, used by the Omron (FTDI) and the Conexant modem
	static constexpr u8 MSR_CTS = 1 << 4;
	static constexpr u8 MSR_DSR = 1 << 5;
	static constexpr u8 MSR_DCD = 1 << 7;
	static constexpr u8 LSR_DATA_READY = 1 << 0;
	static constexpr u8 LSR_TX_EMPTY = (1 << 5) | (1 << 6);

	// clang-format off
	static constexpr u8 s_omron_device_descriptor[] = {
		0x12, 0x01, 0x10, 0x01, // USB 1.1
		0x00, 0x00, 0x00, MAX_PACKET_SIZE,
		0x90, 0x05, 0x1a, 0x00, // 0590:001a
		0x01, 0x01, // Version 1.01
		0x01, 0x02, 0x03, // Strings
		0x01, // bNumConfigurations
	};
	static constexpr u8 s_omron_config_descriptor[] = {
		0x09, 0x02, 0x20, 0x00, // wTotalLength 32
		0x01, 0x01, 0x02, 0xa0, 0x1e, // Remote wakeup, 60 mA
		0x09, 0x04, 0x00, 0x00, 0x02, 0xff, 0xff, 0xff, 0x02, // Interface
		0x07, 0x05, 0x82, 0x02, MAX_PACKET_SIZE, 0x00, 0x00, // Bulk in
		0x07, 0x05, 0x02, 0x02, MAX_PACKET_SIZE, 0x00, 0x00, // Bulk out
	};

	static constexpr u8 s_suntac_device_descriptor[] = {
		0x12, 0x01, 0x10, 0x01, // USB 1.1
		0x00, 0x00, 0x00, MAX_PACKET_SIZE,
		0xdb, 0x05, 0x06, 0x00, // 05db:0006
		0x00, 0x01, // Version 1.00
		0x01, 0x02, 0x03, // Strings
		0x01, // bNumConfigurations
	};
	static constexpr u8 s_suntac_config_descriptor[] = {
		0x09, 0x02, 0x27, 0x00, // wTotalLength 39
		0x01, 0x01, 0x00, 0xe0, 0x32, // Self powered, remote wakeup, 100 mA
		0x09, 0x04, 0x00, 0x00, 0x03, 0xff, 0xff, 0xff, 0x00, // Interface
		0x07, 0x05, 0x81, 0x02, MAX_PACKET_SIZE, 0x00, 0x00, // Bulk in
		0x07, 0x05, 0x02, 0x02, MAX_PACKET_SIZE, 0x00, 0x00, // Bulk out
		0x07, 0x05, 0x83, 0x03, MAX_PACKET_SIZE, 0x00, 0x08, // Interrupt in
	};

	static constexpr u8 s_conexant_device_descriptor[] = {
		0x12, 0x01, 0x00, 0x01, // USB 1.0
		0xff, 0xff, 0xff, MAX_PACKET_SIZE,
		0x72, 0x05, 0x72, 0x12, // 0572:1272
		0x01, 0x00, // Version 0.01
		0x01, 0x02, 0x03, // Strings
		0x01, // bNumConfigurations
	};
	static constexpr u8 s_conexant_config_descriptor[] = {
		0x09, 0x02, 0x4a, 0x00, // wTotalLength 74
		0x01, 0x01, 0x04, 0xe0, 0x5a, // Self powered, remote wakeup, 180 mA
		0x09, 0x04, 0x00, 0x00, 0x08, 0xff, 0xff, 0xff, 0x05, // Interface
		0x07, 0x05, 0x01, 0x02, MAX_PACKET_SIZE, 0x00, 0x00, // UART registers
		0x07, 0x05, 0x81, 0x02, MAX_PACKET_SIZE, 0x00, 0x00,
		0x07, 0x05, 0x02, 0x02, MAX_PACKET_SIZE, 0x00, 0x00,
		0x07, 0x05, 0x82, 0x02, MAX_PACKET_SIZE, 0x00, 0x00,
		0x07, 0x05, 0x03, 0x02, MAX_PACKET_SIZE, 0x00, 0x00, // Data
		0x07, 0x05, 0x83, 0x02, MAX_PACKET_SIZE, 0x00, 0x00,
		0x07, 0x05, 0x04, 0x02, MAX_PACKET_SIZE, 0x00, 0x00, // GPIO, LEDs
		0x07, 0x05, 0x84, 0x02, MAX_PACKET_SIZE, 0x00, 0x00,
	};

	static constexpr u8 s_multitech_device_descriptor[] = {
		0x12, 0x01, 0x00, 0x01, // USB 1.0
		0x02, 0x00, 0x00, 0x08, // Communications device
		0xe0, 0x06, 0x03, 0xf1, // 06e0:f103
		0x00, 0x01, // Version 1.00
		0x01, 0x02, 0x00, // Strings
		0x02, // bNumConfigurations
	};
	static constexpr u8 s_multitech_config_descriptor[] = {
		// Vendor specific protocol, not emulated. The PS2 driver (SNDRV002.IRX) always selects the second configuration.
		0x09, 0x02, 0x29, 0x00, // wTotalLength 41
		0x02, 0x01, 0x03, 0xa0, 0xc8, // Remote wakeup, 400 mA
		0x09, 0x04, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0x04, // Control interface
		0x09, 0x04, 0x01, 0x00, 0x02, 0xff, 0xff, 0xff, 0x05, // Data interface
		0x07, 0x05, 0x02, 0x02, 0x10, 0x00, 0x00, // Bulk out
		0x07, 0x05, 0x84, 0x03, 0x3f, 0x00, 0x02, // Interrupt in

		// CDC ACM
		0x09, 0x02, 0x3c, 0x00, // wTotalLength 60
		0x02, MULTITECH_CDC_CONFIG, 0x06, 0xa0, 0xc8, // Remote wakeup, 400 mA
		0x09, 0x04, 0x00, 0x00, 0x01, 0x02, 0x02, 0x01, 0x04, // Control interface
		0x03, 0x24, 0x00, // Header
		0x05, 0x24, 0x01, 0x03, 0x01, // Call management
		0x04, 0x24, 0x02, 0x07, // Abstract control management
		0x07, 0x05, 0x84, 0x03, 0x20, 0x00, 0x80, // Interrupt in, notifications
		0x09, 0x04, 0x01, 0x00, 0x02, 0x0a, 0x02, 0x01, 0x05, // Data interface
		0x07, 0x05, 0x02, 0x02, MAX_PACKET_SIZE, 0x00, 0x00, // Bulk out
		0x07, 0x05, 0x86, 0x02, MAX_PACKET_SIZE, 0x00, 0x00, // Bulk in
	};
	// clang-format on

	struct ModelInfo
	{
		std::span<const u8> device_descriptor;
		std::span<const u8> config_descriptor;
		USBDescStrings strings;
	};

	static const ModelInfo s_models[] = {
		{s_omron_device_descriptor, s_omron_config_descriptor, {"", "OMRON", "ME56PS2", "N/A"}},
		{s_suntac_device_descriptor, s_suntac_config_descriptor, {"", "SUNTAC", "MS56KPS2", "N/A"}},
		{s_conexant_device_descriptor, s_conexant_config_descriptor,
			{"", "Conexant Systems, Inc.", "V.90 Modem with USB (Game App)", "N/A"}},
		{s_multitech_device_descriptor, s_multitech_config_descriptor,
			{"", "Multi-Tech Systems, Inc.", "MultiModemUSB", "Multi-Tech NT Modem USB", "Multi-Tech Win95 Modem USB",
				"Control Interface", "Data Interface"}},
	};
	static_assert(std::size(s_model_names) == std::size(s_models));

	static std::string_view GetOtherInfo(u32 number)
	{
		return {};
	}

	static std::string_view GetConexantInfo(u32 number)
	{
		switch (number)
		{
			case 0:
				return "56000";
			case 1:
				return "042";
			case 3:
				// Drivers send a firmware update if this is something else.
				return "P2109-V90";
			case 4:
				return "a007080284C6002F\r\n\r\nbC60000000\r\n\r\nr1005111151012004\r\n\r\nr3000111170000000";
			case 5:
				return "B5";
			case 6:
				return "RCV56DPF-PLL L8773A Rev 14.00/34.00";
			default:
				return {};
		}
	}

#pragma pack(push, 1)
	/// CDC: SET_LINE_CODING and GET_LINE_CODING
	struct CdcLineCoding
	{
		u32 baud_rate;
		u8 stop_bits; // 0: 1, 1: 1.5, 2: 2
		u8 parity; // 0: none
		u8 data_bits;
	};
	static_assert(sizeof(CdcLineCoding) == 7);

	/// CDC: SERIAL_STATE notification
	struct CdcSerialState
	{
		u8 request_type;
		u8 notification;
		u16 value;
		u16 interface;
		u16 length; // of the following part
		union
		{
			u16 state;
			struct
			{
				u16 dcd : 1;
				u16 dsr : 1;
				u16 break_received : 1;
				u16 ring : 1;
				u16 framing_error : 1;
				u16 parity_error : 1;
				u16 overrun : 1;
				u16 : 9;
			};
		};
	};
	static_assert(sizeof(CdcSerialState) == 10);
#pragma pack(pop)

	static constexpr CdcLineCoding DEFAULT_LINE_CODING = {115200, 0, 0, 8};

	struct ModemState
	{
		ModemState(u32 model_, u32 port_)
			: model(model_)
			, port(port_)
			, modem(model_ == CONEXANT ? GetConexantInfo : GetOtherInfo)
		{
		}

		USBDevice dev{};
		USBDesc desc{};
		USBDescDevice desc_dev{};

		const u32 model;
		const u32 port;
		Modem modem;

		s64 last_poll = 0;
		s64 last_status_time = 0;
		s32 last_status = -1; // -1: not sent yet
		bool rts = true; // Conexant only
		CdcLineCoding line_coding = DEFAULT_LINE_CODING; // Multi-Tech only

		void Poll()
		{
			// At most twice per USB frame
			const s64 now = usb_get_clock();
			if (now >= last_poll && now - last_poll < usb_get_ticks_per_second() / 2000)
				return;
			last_poll = now;
			modem.Poll();
		}

		/// True if the status has to be sent even without data: after a change and, if repeat is set, every 40 ms.
		bool IsStatusDue(u8 status, bool repeat) const
		{
			const s64 now = usb_get_clock();
			return status != last_status || now < last_status_time ||
				   (repeat && now - last_status_time >= usb_get_ticks_per_second() / 25);
		}

		void StatusSent(u8 status)
		{
			last_status = status;
			last_status_time = usb_get_clock();
		}

		u8 GetModemStatusRegister() const
		{
			return MSR_CTS | MSR_DSR | (modem.HasCarrier() ? MSR_DCD : 0);
		}
	};

	// Suntac and Multi-Tech: only data, without a status
	static s32 RawIn(ModemState* s, u8* data, u32 size)
	{
		if (!s->modem.HasData())
			return USB_RET_NAK;
		return static_cast<s32>(s->modem.Read(data, size));
	}

	// Omron: an FTDI USB serial converter

	static bool OmronControl(ModemState* s, USBPacket* p, int request, int value, int length, u8* data)
	{
		enum : u8
		{
			SET_MODEM_CONTROL = 1,
			GET_MODEM_STATUS = 5,
		};

		if (request == (VendorDeviceOutRequest | SET_MODEM_CONTROL))
		{
			// The upper byte selects which of DTR and RTS is changed.
			if (value & 0x0100)
				s->modem.SetDtr(value & 0x0001);
			return true;
		}
		if (request == (VendorDeviceRequest | GET_MODEM_STATUS))
		{
			const u8 status[] = {static_cast<u8>(s->GetModemStatusRegister() | 0x01), LSR_TX_EMPTY};
			p->actual_length = std::min<int>(length, sizeof(status));
			std::copy_n(status, p->actual_length, data);
			return true;
		}
		// Reset, baud rate, flow control, data format and so on
		return (request >> 8) == (VendorDeviceOutRequest >> 8);
	}

	static void OmronOut(ModemState* s, const u8* data, u32 size)
	{
		// Every packet starts with its length.
		for (u32 pos = 0; pos < size; pos += MAX_PACKET_SIZE)
		{
			const u32 packet_size = std::min(size - pos, MAX_PACKET_SIZE);
			const u32 payload = std::min<u32>(data[pos] >> 2, packet_size - 1);
			s->modem.Write(&data[pos + 1], payload);
		}
	}

	static s32 OmronIn(ModemState* s, u8* data, u32 size)
	{
		const u8 status = s->GetModemStatusRegister() | 0x01;
		if (size < 2 || (!s->modem.HasData() && !s->IsStatusDue(status, true)))
			return USB_RET_NAK;

		s->StatusSent(status);
		data[0] = status;
		data[1] = LSR_TX_EMPTY;
		return static_cast<s32>(2 + s->modem.Read(data + 2, size - 2));
	}

	// Suntac: works like the OpenBSD driver uvscom expects it

	static bool SuntacControl(ModemState* s, USBPacket* p, int request, int value, int length, u8* data)
	{
		enum : u8
		{
			SET_LINE_STATE = 0x11,
			READ_STATUS = 0xd0,
		};

		if (request == (VendorDeviceOutRequest | SET_LINE_STATE))
		{
			s->modem.SetDtr(value & 0x0001);
			return true;
		}
		if (request == (VendorDeviceRequest | READ_STATUS))
		{
			static constexpr u8 ready[] = {0x01, 0x00};
			p->actual_length = std::min<int>(length, sizeof(ready));
			std::copy_n(ready, p->actual_length, data);
			return true;
		}
		// Baud rate, data format, shutdown
		return (request >> 8) == (VendorDeviceOutRequest >> 8);
	}

	static s32 SuntacInterrupt(ModemState* s, u8* data, u32 size)
	{
		enum : u8
		{
			RX_READY = 1 << 0,
			TX_READY = 1 << 2,

			CTS = 1 << 0,
			DSR = 1 << 1,
			DCD = 1 << 3,
		};

		const u8 status = CTS | DSR | (s->modem.HasCarrier() ? DCD : 0);
		if (size < 2 || (!s->modem.HasData() && !s->IsStatusDue(status, true)))
			return USB_RET_NAK;

		s->StatusSent(status);
		data[0] = TX_READY | (s->modem.HasData() ? RX_READY : 0);
		data[1] = status;
		return 2;
	}


	// Conexant: the registers of a 16550 UART

	static void ConexantRegisters(ModemState* s, const u8* data, u32 size)
	{
		static constexpr u8 WRITE_REGISTER = 0x40;
		static constexpr u8 REG_MCR = 4;
		static constexpr u8 MCR_DTR = 1 << 0;
		static constexpr u8 MCR_RTS = 1 << 1;

		for (u32 i = 0; i + 3 <= size && data[i] == WRITE_REGISTER; i += 3)
		{
			if (data[i + 1] == REG_MCR)
			{
				// The driver clears RTS while its receive buffer is nearly full, it drops the data otherwise.
				s->rts = (data[i + 2] & MCR_RTS) != 0;
				s->modem.SetDtr((data[i + 2] & MCR_DTR) != 0);
			}
		}
	}

	static s32 ConexantIn(ModemState* s, u8* data, u32 size)
	{
		// Status, then pairs of line status and data. The last line status is without data.
		static constexpr u32 MAX_DATA = 15;

		const u8 status = s->GetModemStatusRegister();
		const bool has_data = s->rts && s->modem.HasData();
		if (size < 2 || (!has_data && !s->IsStatusDue(status, false)))
			return USB_RET_NAK;

		s->StatusSent(status);
		std::array<u8, MAX_DATA> buffer;
		const size_t count = has_data ? s->modem.Read(buffer.data(), std::min<size_t>(buffer.size(), (size - 2) / 2)) : 0;
		data[0] = status;
		for (size_t i = 0; i < count; i++)
		{
			data[1 + i * 2] = LSR_TX_EMPTY | LSR_DATA_READY;
			data[2 + i * 2] = buffer[i];
		}
		if (s->modem.HasData())
			return static_cast<s32>(1 + count * 2);
		data[1 + count * 2] = LSR_TX_EMPTY;
		return static_cast<s32>(2 + count * 2);
	}

	// Multi-Tech: USB communications device class, abstract control model

	static bool MultiTechControl(ModemState* s, USBPacket* p, int request, int value, int length, u8* data)
	{
		enum : u8
		{
			SET_LINE_CODING = 0x20,
			GET_LINE_CODING = 0x21,
			SET_CONTROL_LINE_STATE = 0x22,
			SEND_BREAK = 0x23,
		};

		switch (request)
		{
			case ClassInterfaceOutRequest | SET_LINE_CODING:
				if (length < static_cast<int>(sizeof(s->line_coding)))
					return false;
				std::memcpy(&s->line_coding, data, sizeof(s->line_coding));
				return true;

			case ClassInterfaceRequest | GET_LINE_CODING:
				p->actual_length = std::min<int>(length, sizeof(s->line_coding));
				std::memcpy(data, &s->line_coding, p->actual_length);
				return true;

			case ClassInterfaceOutRequest | SET_CONTROL_LINE_STATE:
				// Bit 0: DTR, bit 1: RTS
				s->modem.SetDtr(value & 0x0001);
				return true;

			case ClassInterfaceOutRequest | SEND_BREAK:
				return true;

			default:
				return false;
		}
	}

	static s32 MultiTechInterrupt(ModemState* s, u8* data, u32 size)
	{
		CdcSerialState packet = {};
		packet.request_type = 0xa1; // Class, from the interface
		packet.notification = 0x20; // SERIAL_STATE
		packet.length = sizeof(packet.state);
		packet.dcd = s->modem.HasCarrier();
		packet.dsr = 1;

		const u8 status = static_cast<u8>(packet.state);
		if (size < sizeof(packet) || !s->IsStatusDue(status, false))
			return USB_RET_NAK;

		s->StatusSent(status);
		std::memcpy(data, &packet, sizeof(packet));
		return sizeof(packet);
	}

	static void modem_handle_reset(USBDevice* dev)
	{
		ModemState* s = USB_CONTAINER_OF(dev, ModemState, dev);
		s->modem.Reset();
		s->last_status = -1;
		s->rts = true;
		s->line_coding = DEFAULT_LINE_CODING;
	}

	static void modem_handle_control(USBDevice* dev, USBPacket* p, int request, int value, int index, int length, uint8_t* data)
	{
		ModemState* s = USB_CONTAINER_OF(dev, ModemState, dev);

		if (usb_desc_handle_control(dev, p, request, value, index, length, data) >= 0)
			return;

		bool handled = false;
		if (s->model == OMRON)
			handled = OmronControl(s, p, request, value, length, data);
		else if (s->model == SUNTAC)
			handled = SuntacControl(s, p, request, value, length, data);
		else if (s->model == MULTITECH)
			handled = MultiTechControl(s, p, request, value, length, data);

		if (!handled)
			p->status = USB_RET_STALL;
	}

	static void modem_handle_data(USBDevice* dev, USBPacket* p)
	{
		ModemState* s = USB_CONTAINER_OF(dev, ModemState, dev);
		const u8 endpoint = p->ep->nr;
		s->Poll();

		if (s->model == MULTITECH && dev->configuration != MULTITECH_CDC_CONFIG)
		{
			p->status = USB_RET_STALL;
			return;
		}

		if (p->pid == USB_TOKEN_OUT)
		{
			const bool is_data = endpoint == (s->model == CONEXANT ? 3 : 2);
			if (is_data && !s->modem.CanWrite())
			{
				p->status = USB_RET_NAK;
				return;
			}

			std::vector<u8> data(p->buffer_size);
			usb_packet_copy(p, data.data(), data.size());
			const u32 size = static_cast<u32>(data.size());
			if (is_data)
			{
				if (s->model == OMRON)
					OmronOut(s, data.data(), size);
				else
					s->modem.Write(data.data(), size);
			}
			else if (s->model == CONEXANT && endpoint == 1)
			{
				ConexantRegisters(s, data.data(), size);
			}
			return;
		}
		if (p->pid != USB_TOKEN_IN)
		{
			p->status = USB_RET_STALL;
			return;
		}

		std::array<u8, MAX_PACKET_SIZE> data;
		const u32 size = std::min<u32>(p->buffer_size, data.size());
		s32 result = USB_RET_NAK;
		if (s->model == OMRON && endpoint == 2)
			result = OmronIn(s, data.data(), size);
		else if (s->model == SUNTAC && endpoint == 1)
			result = RawIn(s, data.data(), size);
		else if (s->model == SUNTAC && endpoint == 3)
			result = SuntacInterrupt(s, data.data(), size);
		else if (s->model == CONEXANT && endpoint == 3)
			result = ConexantIn(s, data.data(), size);
		else if (s->model == MULTITECH && endpoint == 4)
			result = MultiTechInterrupt(s, data.data(), size);
		else if (s->model == MULTITECH && endpoint == 6)
			result = RawIn(s, data.data(), size);

		if (result < 0)
		{
			p->status = result;
			return;
		}
		usb_packet_copy(p, data.data(), result);
	}

	static void modem_handle_destroy(USBDevice* dev)
	{
		delete USB_CONTAINER_OF(dev, ModemState, dev);
	}

	static Modem::Settings GetSettings(SettingsInterface& si, u32 port)
	{
		Modem::Settings settings;
		settings.provider_numbers = USB::GetConfigString(si, port, "modem", "provider_numbers", "100");
		settings.listen_port = static_cast<u16>(std::clamp(USB::GetConfigInt(si, port, "modem", "listen_port", 10023), 0, 65535));
		return settings;
	}

	USBDevice* ModemDevice::CreateDevice(SettingsInterface& si, u32 port, u32 subtype) const
	{
		const u32 model = std::min<u32>(subtype, std::size(s_models) - 1);
		const ModelInfo& info = s_models[model];

		ModemState* s = new ModemState(model, port);
		s->modem.SetSettings(GetSettings(si, port));

		s->dev.speed = USB_SPEED_FULL;
		s->desc.full = &s->desc_dev;
		s->desc.str = info.strings;
		if (usb_desc_parse_dev(info.device_descriptor.data(), info.device_descriptor.size(), s->desc, s->desc_dev) < 0 ||
			usb_desc_parse_config(info.config_descriptor.data(), info.config_descriptor.size(), s->desc_dev) < 0)
		{
			delete s;
			return nullptr;
		}

		s->dev.klass.handle_attach = usb_desc_attach;
		s->dev.klass.handle_reset = modem_handle_reset;
		s->dev.klass.handle_control = modem_handle_control;
		s->dev.klass.handle_data = modem_handle_data;
		s->dev.klass.unrealize = modem_handle_destroy;
		s->dev.klass.usb_desc = &s->desc;
		s->dev.klass.product_desc = s->desc.str[2];

		usb_desc_init(&s->dev);
		usb_ep_init(&s->dev);
		modem_handle_reset(&s->dev);
		return &s->dev;
	}

	const char* ModemDevice::Name() const
	{
		return TRANSLATE_NOOP("USB", "Modem");
	}

	const char* ModemDevice::TypeName() const
	{
		return "modem";
	}

	const char* ModemDevice::IconName() const
	{
		return ICON_PF_PHONE;
	}

	bool ModemDevice::Freeze(USBDevice* dev, StateWrapper& sw) const
	{
		ModemState* s = USB_CONTAINER_OF(dev, ModemState, dev);

		if (!sw.DoMarker("ModemDevice"))
			return false;

		s->modem.DoState(sw);
		sw.Do(&s->rts);
		if (s->model == MULTITECH)
			sw.DoPOD(&s->line_coding);
		if (sw.IsReading())
		{
			s->last_poll = 0;
			s->last_status = -1;
		}
		return !sw.HasError();
	}

	std::span<const char*> ModemDevice::SubTypes() const
	{
		return s_model_names;
	}

	std::span<const SettingInfo> ModemDevice::Settings(u32 subtype) const
	{
		static constexpr SettingInfo info[] = {
			{SettingInfo::Type::String, "provider_numbers", TRANSLATE_NOOP("USB", "Internet Phone Numbers"),
				TRANSLATE_NOOP("USB", "Dial one of these numbers in the game to connect to the internet, with any user name and password. "
									  "Separate several numbers with commas. To call another player, dial the address and port, "
									  "for example 127-0-0-1-10023."),
				"100"},
			{SettingInfo::Type::Integer, "listen_port", TRANSLATE_NOOP("USB", "Port for Incoming Calls"),
				TRANSLATE_NOOP("USB", "TCP port on which other players can call this modem. Every instance on the same computer needs "
									  "a different port. 0 disables incoming calls."),
				"10023", "0", "65535", "1", "%d", nullptr, nullptr, 1.0f},
		};
		return info;
	}

	void ModemDevice::UpdateSettings(USBDevice* dev, SettingsInterface& si) const
	{
		ModemState* s = USB_CONTAINER_OF(dev, ModemState, dev);
		s->modem.SetSettings(GetSettings(si, s->port));
	}
} // namespace usb_modem
