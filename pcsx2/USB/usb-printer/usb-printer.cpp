// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "USB/usb-printer/usb-printer.h"

#include "Host.h"
#include "IconsPromptFont.h"
#include "StateWrapper.h"
#include "USB/USB.h"
#include "USB/qemu-usb/USBinternal.h"
#include "USB/qemu-usb/desc.h"
#include "USB/qemu-usb/qusb.h"
#include "USB/usb-printer/printer-protocol.h"

#include "common/Console.h"
#include "common/FileSystem.h"
#include "common/Path.h"

#include <algorithm>
#include <cstring>

namespace usb_printer
{
	// Saves the bulk transfers to printer.usb in the logs directory: 'O' or 'I', 16 bit length, data.
	static constexpr bool SAVE_TRANSFERS = false;

	enum Request : u8
	{
		GET_DEVICE_ID = 0,
		GET_PORT_STATUS = 1,
		SOFT_RESET = 2,
	};

	static constexpr u8 PORT_STATUS_SELECTED = 1 << 4;
	static constexpr u8 PORT_STATUS_NO_ERROR = 1 << 3;

	enum Model : u32
	{
		// The settings and the save states contain the index, only add new ones at the end.
		MPR_G600,
		MPR_505,
		DPP_MP1,
		DPP_EX5,
		PM_880C,
		STYLUS_C86,
		PICTUREMATE,
	};

	struct ModelInfo
	{
		u16 usb_version;
		u16 vendor;
		u16 product;
		u16 version;
		USBDescStrings strings; // manufacturer, product and serial number
		const char* device_id;
	};

	static const char* s_model_names[] = {
		"Sony MPR-G600 (Popegg)",
		"Sony MPR-505 (Tapis)",
		"Sony DPP-MP1",
		"Sony DPP-EX5",
		"Epson PM-880C",
		"Epson Stylus C86",
		"Epson PictureMate",
	};

	// The descriptors of the MPR-G600 and the DPP-MP1 are from the real printers.
	static const ModelInfo s_models[] = {
		{0x0100, 0x054c, 0x003d, 0x0100, {"", "Sony", "MPR-G600", "3H2IJg"},
			"MFG:SONY;CMD:BJL,BJRaster3,BSCCe;MDL:MPR-G600;CLS:PRINTER;DES:Sony MPR-G600;"},
		{0x0100, 0x04a9, 0x1075, 0x0100, {"", "Sony", "MPR-505", "3H2IJg"},
			"MFG:Sony;CMD:BJL,BJRaster3,BSCCe;MDL:MPR-505;CLS:PRINTER;DES:Sony MPR-505;"},
		{0x0110, 0x054c, 0x0065, 0x0204, {"", "SONY", "USB printer"},
			"MFG:SONY;MDL:DPP-MP1;DES:SONYDPP-MP1;CMD:SONY-Original;CLS:PRINTER"},
		{0x0110, 0x054c, 0x00af, 0x0204, {"", "Sony", "USB Printer"},
			"MFG:Sony;MDL:DPP-EX5;DES:Sony DPP-EX5;CMD:SONY-Original;CLS:PRINTER"},
		{0x0110, 0x04b8, 0x0005, 0x0100, {"", "EPSON", "USB Printer", "M01P20507011602200"},
			"MFG:EPSON;CMD:ESCPL2,BDC,D4;MDL:PM-880C;CLS:PRINTER;DES:EPSON PM-880C;"},
		{0x0110, 0x04b8, 0x0005, 0x0100, {"", "EPSON", "USB Printer", "M01P20507011602200"},
			"MFG:EPSON;CMD:ESCPL2,BDC,D4;MDL:Stylus C86;CLS:PRINTER;DES:EPSON Stylus C86;"},
		{0x0110, 0x04b8, 0x0005, 0x0100, {"", "EPSON", "USB Printer", "M01P20507011602200"},
			"MFG:EPSON;CMD:ESCPL2,BDC,D4;MDL:PictureMate;CLS:PRINTER;DES:EPSON PictureMate;"},
	};
	static_assert(std::size(s_model_names) == std::size(s_models));

	static constexpr u8 s_config_descriptor[] = {
		0x09, // bLength
		0x02, // bDescriptorType (Configuration)
		0x20, 0x00, // wTotalLength 32
		0x01, // bNumInterfaces 1
		0x01, // bConfigurationValue
		0x00, // iConfiguration (String Index)
		0xc0, // bmAttributes Self Powered
		0x01, // bMaxPower 2mA

		0x09, // bLength
		0x04, // bDescriptorType (Interface)
		0x00, // bInterfaceNumber 0
		0x00, // bAlternateSetting
		0x02, // bNumEndpoints 2
		0x07, // bInterfaceClass (Printer)
		0x01, // bInterfaceSubClass
		0x02, // bInterfaceProtocol (Bidirectional)
		0x00, // iInterface (String Index)

		0x07, // bLength
		0x05, // bDescriptorType (Endpoint)
		0x01, // bEndpointAddress (OUT/H2D)
		0x02, // bmAttributes (Bulk)
		0x40, 0x00, // wMaxPacketSize 64
		0x00, // bInterval 0 (unit depends on device speed)

		0x07, // bLength
		0x05, // bDescriptorType (Endpoint)
		0x82, // bEndpointAddress (IN/D2H)
		0x02, // bmAttributes (Bulk)
		0x40, 0x00, // wMaxPacketSize 64
		0x00, // bInterval 0 (unit depends on device speed)
	};

	static constexpr SonyPaper MP1_PAPER = {307, 1010, 628, 1010, 628, 0x01, 0x01};
	static constexpr SonyPaper EX5_PAPERS[] = {
		{403, 2466, 1664, 2466, 1664, 0x1f, 0x1f}, // 4 x 6 inch
		{403, 2466, 1664, 2064, 1464, 0x1f, 0x1f}, // 3.5 x 5 inch
		{403, 2466, 1664, 1516, 1137, 0x1f, 0x1f}, // 3.5 x 4 inch
	};
	static constexpr const char* s_ex5_paper_names[] = {
		TRANSLATE_NOOP("USB", "4 x 6 inch (postcard)"),
		TRANSLATE_NOOP("USB", "3.5 x 5 inch (medium)"),
		TRANSLATE_NOOP("USB", "3.5 x 4 inch (small)"),
		nullptr,
	};

	struct PrinterState
	{
		USBDevice dev{};
		USBDesc desc{};
		USBDescDevice desc_dev{};

		u32 model = 0;
		u32 port = 0;
		u32 paper = 0;
		std::unique_ptr<PrinterProtocol> protocol;
		FileSystem::ManagedCFilePtr transfers;
	};

	static void printer_log_transfer(PrinterState* s, char direction, const u8* data, u32 size)
	{
		if (!s->transfers)
			return;

		const u8 header[] = {static_cast<u8>(direction), static_cast<u8>(size), static_cast<u8>(size >> 8)};
		std::fwrite(header, 1, sizeof(header), s->transfers.get());
		std::fwrite(data, 1, size, s->transfers.get());
		std::fflush(s->transfers.get());
	}

	static void printer_handle_reset(USBDevice* dev)
	{
		PrinterState* s = USB_CONTAINER_OF(dev, PrinterState, dev);
		s->protocol->Reset();
	}

	static void printer_handle_control(USBDevice* dev, USBPacket* p, int request, int value, int index, int length, uint8_t* data)
	{
		PrinterState* s = USB_CONTAINER_OF(dev, PrinterState, dev);

		if constexpr (SAVE_TRANSFERS)
		{
			const u16 setup[] = {static_cast<u16>(request), static_cast<u16>(value), static_cast<u16>(index), static_cast<u16>(length)};
			printer_log_transfer(s, 'C', reinterpret_cast<const u8*>(setup), sizeof(setup));
		}

		if (usb_desc_handle_control(dev, p, request, value, index, length, data) >= 0)
			return;

		switch (request)
		{
			case ClassInterfaceRequest | GET_DEVICE_ID:
			{
				// The length includes itself.
				const u32 id_length = static_cast<u32>(std::strlen(s_models[s->model].device_id));
				const u8 header[] = {static_cast<u8>((id_length + 2) >> 8), static_cast<u8>(id_length + 2)};
				const u32 header_size = std::min<u32>(length, sizeof(header));
				const u32 id_size = std::min<u32>(length - header_size, id_length);
				std::memcpy(data, header, header_size);
				std::memcpy(data + header_size, s_models[s->model].device_id, id_size);
				p->actual_length = header_size + id_size;
				break;
			}

			case ClassInterfaceRequest | GET_PORT_STATUS:
				data[0] = PORT_STATUS_SELECTED | PORT_STATUS_NO_ERROR;
				p->actual_length = 1;
				break;

			case ClassInterfaceOutRequest | SOFT_RESET:
			case ((USB_DIR_OUT | USB_TYPE_CLASS | USB_RECIP_OTHER) << 8) | SOFT_RESET: // USB 1.0
				s->protocol->Reset();
				break;

			default:
				p->status = USB_RET_STALL;
				break;
		}
	}

	static void printer_handle_data(USBDevice* dev, USBPacket* p)
	{
		PrinterState* s = USB_CONTAINER_OF(dev, PrinterState, dev);
		std::vector<u8> data(p->buffer_size);

		switch (p->pid)
		{
			case USB_TOKEN_OUT:
				usb_packet_copy(p, data.data(), data.size());
				printer_log_transfer(s, 'O', data.data(), static_cast<u32>(data.size()));
				s->protocol->Write(data.data(), static_cast<u32>(data.size()));
				break;

			case USB_TOKEN_IN:
			{
				const s32 size = s->protocol->Read(data.data(), static_cast<u32>(data.size()));
				if (size < 0)
				{
					printer_log_transfer(s, 'N', data.data(), 0);
					p->status = USB_RET_NAK;
					break;
				}
				printer_log_transfer(s, 'I', data.data(), size);
				usb_packet_copy(p, data.data(), size);
				break;
			}

			default:
				p->status = USB_RET_STALL;
				break;
		}
	}

	static void printer_handle_destroy(USBDevice* dev)
	{
		delete USB_CONTAINER_OF(dev, PrinterState, dev);
	}

	static u32 GetPaper(SettingsInterface& si, u32 port)
	{
		return std::clamp<s32>(USB::GetConfigInt(si, port, "printer", "paper", 0), 0, std::size(EX5_PAPERS) - 1);
	}

	static std::unique_ptr<PrinterProtocol> CreateProtocol(u32 model, u32 paper)
	{
		switch (model)
		{
			case DPP_EX5:
				return CreateSonyProtocol(EX5_PAPERS[paper]);
			case MPR_G600:
			case MPR_505:
				return CreateCanonProtocol();
			case PM_880C:
				return CreateEpsonProtocol(EpsonHead::SixColors, s_models[model].device_id, 180);
			case STYLUS_C86:
				return CreateEpsonProtocol(EpsonHead::StackedColors, s_models[model].device_id, 180);
			case PICTUREMATE:
				return CreateEpsonProtocol(EpsonHead::RedBlue, s_models[model].device_id, 240);
			case DPP_MP1:
			default:
				return CreateSonyProtocol(MP1_PAPER);
		}
	}

	USBDevice* PrinterDevice::CreateDevice(SettingsInterface& si, u32 port, u32 subtype) const
	{
		const u32 model = std::min<u32>(subtype, std::size(s_models) - 1);
		const ModelInfo& info = s_models[model];

		PrinterState* s = new PrinterState();
		s->model = model;
		s->port = port;
		s->paper = GetPaper(si, port);
		s->protocol = CreateProtocol(model, s->paper);

		const auto lo = [](u16 value) { return static_cast<u8>(value); };
		const auto hi = [](u16 value) { return static_cast<u8>(value >> 8); };
		const u8 device_descriptor[] = {
			0x12, // bLength
			0x01, // bDescriptorType (Device)
			lo(info.usb_version), hi(info.usb_version), // bcdUSB
			0x00, // bDeviceClass (Use class information in the Interface Descriptors)
			0x00, // bDeviceSubClass
			0x00, // bDeviceProtocol
			0x08, // bMaxPacketSize0 8
			lo(info.vendor), hi(info.vendor), // idVendor
			lo(info.product), hi(info.product), // idProduct
			lo(info.version), hi(info.version), // bcdDevice
			0x01, // iManufacturer (String Index)
			0x02, // iProduct (String Index)
			static_cast<u8>(info.strings[3] ? 0x03 : 0x00), // iSerialNumber (String Index)
			0x01, // bNumConfigurations 1
		};

		s->dev.speed = USB_SPEED_FULL;
		s->desc.full = &s->desc_dev;
		s->desc.str = info.strings;
		if (usb_desc_parse_dev(device_descriptor, sizeof(device_descriptor), s->desc, s->desc_dev) < 0 ||
			usb_desc_parse_config(s_config_descriptor, sizeof(s_config_descriptor), s->desc_dev) < 0)
		{
			delete s;
			return nullptr;
		}

		if constexpr (SAVE_TRANSFERS)
			s->transfers = FileSystem::OpenManagedCFile(Path::Combine(EmuFolders::Logs, "printer.usb").c_str(), "wb");

		s->dev.klass.handle_attach = usb_desc_attach;
		s->dev.klass.handle_reset = printer_handle_reset;
		s->dev.klass.handle_control = printer_handle_control;
		s->dev.klass.handle_data = printer_handle_data;
		s->dev.klass.unrealize = printer_handle_destroy;
		s->dev.klass.usb_desc = &s->desc;
		s->dev.klass.product_desc = s->desc.str[2];

		usb_desc_init(&s->dev);
		usb_ep_init(&s->dev);
		printer_handle_reset(&s->dev);
		return &s->dev;
	}

	const char* PrinterDevice::Name() const
	{
		return TRANSLATE_NOOP("USB", "Printer");
	}

	const char* PrinterDevice::TypeName() const
	{
		return "printer";
	}

	const char* PrinterDevice::IconName() const
	{
		return ICON_PF_PRINTER;
	}

	bool PrinterDevice::Freeze(USBDevice* dev, StateWrapper& sw) const
	{
		PrinterState* s = USB_CONTAINER_OF(dev, PrinterState, dev);

		if (!sw.DoMarker("PrinterDevice2"))
			return false;

		s->protocol->DoState(sw);
		return !sw.HasError();
	}

	std::span<const char*> PrinterDevice::SubTypes() const
	{
		return s_model_names;
	}

	std::span<const SettingInfo> PrinterDevice::Settings(u32 subtype) const
	{
		if (subtype != DPP_EX5)
			return {};

		static constexpr SettingInfo info[] = {
			{SettingInfo::Type::IntegerList, "paper", TRANSLATE_NOOP("USB", "Paper Size"),
				TRANSLATE_NOOP("USB", "Selects the paper in the printer. Games ask the printer for it."),
				"0", "0", "2", nullptr, nullptr, s_ex5_paper_names, nullptr, 0.0f},
		};
		return info;
	}

	void PrinterDevice::UpdateSettings(USBDevice* dev, SettingsInterface& si) const
	{
		PrinterState* s = USB_CONTAINER_OF(dev, PrinterState, dev);
		const u32 paper = GetPaper(si, s->port);
		if (s->model != DPP_EX5 || s->paper == paper)
			return;

		s->paper = paper;
		s->protocol = CreateProtocol(s->model, paper);
	}
} // namespace usb_printer
