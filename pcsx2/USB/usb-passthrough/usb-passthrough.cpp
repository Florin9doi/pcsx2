// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "USB/usb-passthrough/usb-passthrough.h"

#include "Host.h"
#include "IconsPromptFont.h"
#include "StateWrapper.h"
#include "USB/USB.h"
#include "USB/qemu-usb/USBinternal.h"
#include "USB/qemu-usb/desc.h"
#include "USB/qemu-usb/qusb.h"

#include "common/Console.h"
#include "common/FileSystem.h"
#include "common/StringUtil.h"
#include "common/Timer.h"

#include "fmt/format.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#endif
#include <libusb.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>

// The PS2 has a USB 1.1 controller (OHCI). A device of the computer is shown to it as a full speed (or low speed)
// device, whatever its real speed. The controller asks the device for a whole transfer descriptor at once
// (USB_DEV_FLAG_IS_HOST), it is sent to the device with libusb, and the PS2 gets NAKs until it has finished.
// This keeps the order of the transfers and their results as they are on the real bus, the price is at least
// one frame (1 ms) for each.

namespace usb_passthrough
{
	static constexpr bool LOG_TRANSFERS = false;

	static constexpr unsigned int CONTROL_TIMEOUT_MS = 5000;
	static constexpr double SCAN_INTERVAL_MS = 1000.0;
	static constexpr double PUMP_INTERVAL_MS = 0.5;

	// Full speed limits, the descriptors of faster devices are changed to fit them.
	static constexpr u16 FS_MAX_BULK = 64;
	static constexpr u16 FS_MAX_INTERRUPT = 64;
	static constexpr u16 FS_MAX_ISO = 1023;

	// Isochronous streams: transfers in flight, packets in each, packets kept for the PS2.
	static constexpr int ISO_TRANSFERS = 4;
	static constexpr int ISO_PACKETS = 8;
	static constexpr size_t ISO_FIFO_MAX = 64;
	static constexpr size_t ISO_OUT_MAX_TRANSFERS = 8;
	static constexpr double ISO_OUT_FLUSH_MS = 4.0;

	static const char* const s_no_strings[256] = {};

	struct PassthroughState;

	struct Transfer
	{
		PassthroughState* s = nullptr;
		libusb_transfer* t = nullptr;
		std::vector<u8> buffer;
		u8 endpoint = 0; // address with the direction bit, 0 for control transfers
		bool active = false; // submitted, the callback hasn't run yet
		bool orphan = false; // nobody waits for it any more, the callback frees it
		int status = LIBUSB_TRANSFER_ERROR;
		int length = 0;

		~Transfer()
		{
			if (t)
				libusb_free_transfer(t);
		}
	};

	struct Endpoint
	{
		u8 type = USB_ENDPOINT_XFER_INVALID;
		u8 ifnum = 0;
		u16 mps = 0; // of the real device, bytes per (micro)frame
		std::unique_ptr<Transfer> xfer; // bulk and interrupt
		std::vector<u8> leftover; // IN data the PS2 hasn't read yet

		// Isochronous
		bool streaming = false;
		std::vector<std::unique_ptr<Transfer>> iso;
		std::deque<std::vector<u8>> iso_in;
		std::vector<std::vector<u8>> iso_out;
		Common::Timer::Value iso_out_time = 0;
		bool iso_out_dropped = false;
	};

	static u32 EndpointIndex(u8 address)
	{
		return (address & 0x0f) | ((address & USB_DIR_IN) ? 16 : 0);
	}

	static int MapStatus(int status)
	{
		switch (status)
		{
			case LIBUSB_TRANSFER_COMPLETED:
				return USB_RET_SUCCESS;
			case LIBUSB_TRANSFER_STALL:
				return USB_RET_STALL;
			case LIBUSB_TRANSFER_NO_DEVICE:
				return USB_RET_NODEV;
			case LIBUSB_TRANSFER_OVERFLOW:
				return USB_RET_BABBLE;
			default:
				return USB_RET_IOERROR;
		}
	}

	static const char* SpeedName(int speed)
	{
		switch (speed)
		{
			case LIBUSB_SPEED_LOW:
				return "1.5 Mbit/s";
			case LIBUSB_SPEED_FULL:
				return "12 Mbit/s";
			case LIBUSB_SPEED_HIGH:
				return "480 Mbit/s";
			case LIBUSB_SPEED_SUPER:
				return "5 Gbit/s";
			case LIBUSB_SPEED_SUPER_PLUS:
				return "10 Gbit/s";
			default:
				return "";
		}
	}

	static std::string GetLocation(libusb_device* dev)
	{
		std::array<u8, 8> ports;
		const int count = libusb_get_port_numbers(dev, ports.data(), static_cast<int>(ports.size()));
		std::string location = fmt::format("{}", libusb_get_bus_number(dev));
		for (int i = 0; i < count; i++)
			location += fmt::format("{}{}", (i == 0) ? '-' : '.', ports[i]);
		return location;
	}

	static std::string MakeDeviceId(u16 vendor_id, u16 product_id, const std::string& location)
	{
		return fmt::format("{:04x}:{:04x}:{}", vendor_id, product_id, location);
	}

	bool ParseDeviceId(const std::string_view id, u16* vendor_id, u16* product_id, std::string* location)
	{
		const std::vector<std::string_view> parts = StringUtil::SplitString(id, ':', false);
		if (parts.size() < 2 || parts.size() > 3)
			return false;

		const std::optional<u16> vid = StringUtil::FromChars<u16>(parts[0], 16);
		const std::optional<u16> pid = StringUtil::FromChars<u16>(parts[1], 16);
		if (!vid.has_value() || !pid.has_value())
			return false;

		*vendor_id = vid.value();
		*product_id = pid.value();
		*location = (parts.size() == 3) ? std::string(parts[2]) : std::string();
		return true;
	}

	static std::string ReadString(libusb_device_handle* handle, u8 index)
	{
		if (index == 0)
			return {};
		std::array<unsigned char, 256> buf;
		const int len = libusb_get_string_descriptor_ascii(handle, index, buf.data(), static_cast<int>(buf.size()));
		if (len <= 0)
			return {};
		return std::string(reinterpret_cast<const char*>(buf.data()), static_cast<size_t>(len));
	}

	static std::string JoinName(std::string manufacturer, std::string product)
	{
		StringUtil::StripWhitespace(&manufacturer);
		StringUtil::StripWhitespace(&product);
		if (manufacturer.empty() || product.starts_with(manufacturer))
			return product;
		if (product.empty())
			return manufacturer;
		return manufacturer + " " + product;
	}

#ifdef __linux__
	// Sysfs files claim to be 4096 bytes long, FileSystem::ReadFileToString() fails on them.
	static std::string ReadSysfsLine(const std::string& path)
	{
		std::string line;
		if (std::FILE* fp = FileSystem::OpenCFile(path.c_str(), "r"))
		{
			std::array<char, 256> buf;
			if (std::fgets(buf.data(), static_cast<int>(buf.size()), fp))
				line = buf.data();
			std::fclose(fp);
		}
		return line;
	}

	// The names are there without access to the device.
	static std::string ReadSysfsName(const std::string& location)
	{
		const std::string base = "/sys/bus/usb/devices/" + location + "/";
		return JoinName(ReadSysfsLine(base + "manufacturer"), ReadSysfsLine(base + "product"));
	}
#endif

	std::vector<HostDevice> GetHostDevices()
	{
		std::vector<HostDevice> result;

		libusb_context* ctx = nullptr;
		if (libusb_init(&ctx) != 0)
			return result;

		libusb_device** list = nullptr;
		const ssize_t count = libusb_get_device_list(ctx, &list);
		for (ssize_t i = 0; i < count; i++)
		{
			libusb_device* dev = list[i];
			libusb_device_descriptor dd;
			if (libusb_get_device_descriptor(dev, &dd) != 0 || dd.bDeviceClass == LIBUSB_CLASS_HUB)
				continue;

			HostDevice& hd = result.emplace_back();
			hd.vendor_id = dd.idVendor;
			hd.product_id = dd.idProduct;
			hd.location = GetLocation(dev);
			hd.id = MakeDeviceId(dd.idVendor, dd.idProduct, hd.location);
			hd.speed = SpeedName(libusb_get_device_speed(dev));

			libusb_device_handle* handle;
			if (libusb_open(dev, &handle) == 0)
			{
				hd.accessible = true;
				hd.name = JoinName(ReadString(handle, dd.iManufacturer), ReadString(handle, dd.iProduct));
				libusb_close(handle);
			}
#ifdef __linux__
			if (hd.name.empty())
				hd.name = ReadSysfsName(hd.location);
#endif
		}
		if (list)
			libusb_free_device_list(list, 1);
		libusb_exit(ctx);

		std::sort(result.begin(), result.end(), [](const HostDevice& a, const HostDevice& b) { return a.location < b.location; });
		return result;
	}

	static std::vector<std::pair<std::string, std::string>> GetDeviceOptions()
	{
		std::vector<std::pair<std::string, std::string>> options;
		options.emplace_back("", TRANSLATE_STR("USB", "None"));
		for (const HostDevice& hd : GetHostDevices())
		{
			options.emplace_back(hd.id, fmt::format("{} [{:04x}:{:04x}] ({})",
											hd.name.empty() ? TRANSLATE_STR("USB", "Unknown Device") : hd.name,
											hd.vendor_id, hd.product_id, hd.location));
		}
		return options;
	}

	static void LIBUSB_CALL TransferCallback(libusb_transfer* t);

	struct PassthroughState
	{
		explicit PassthroughState(u32 port_)
			: port(port_)
		{
		}

		~PassthroughState()
		{
			Close();
			if (ctx)
				libusb_exit(ctx);
		}

		USBDevice dev{};
		USBDesc desc{};
		USBDescDevice desc_dev{};

		const u32 port;
		std::string device_id;
		libusb_context* ctx = nullptr;
		libusb_device_handle* handle = nullptr;
		int real_speed = LIBUSB_SPEED_UNKNOWN;
		bool gone = false; // unplugged from the computer
		bool reopen = false; // the setting has changed
		bool needs_replug = false; // a state was loaded
		Common::Timer::Value last_scan = 0;
		Common::Timer::Value last_pump = 0;
		int last_open_error = 0;
		std::string product;
		std::string description; // for the log

		std::vector<u8> device_descriptor; // as the PS2 sees it
		std::vector<std::vector<u8>> configs_raw; // of the real device
		std::vector<std::vector<u8>> configs; // as the PS2 sees them
		std::vector<int> claimed;
		std::vector<int> detached;

		std::array<Endpoint, 32> eps;

		std::unique_ptr<Transfer> ctrl;
		std::array<u8, 8> ctrl_setup{};
		std::vector<u8> ctrl_out;

		std::vector<std::unique_ptr<Transfer>> orphans;

		bool IsHighSpeed() const { return real_speed >= LIBUSB_SPEED_HIGH; }

		void Pump()
		{
			if (!ctx)
				return;
			struct timeval tv = {};
			libusb_handle_events_timeout_completed(ctx, &tv, nullptr);
			last_pump = Common::Timer::GetCurrentValue();
		}

		std::unique_ptr<Transfer> NewTransfer(u8 endpoint, size_t size, int iso_packets = 0)
		{
			std::unique_ptr<Transfer> x = std::make_unique<Transfer>();
			x->s = this;
			x->endpoint = endpoint;
			x->t = libusb_alloc_transfer(iso_packets);
			x->buffer.resize(std::max<size_t>(size, 1));
			return x;
		}

		bool Submit(Transfer* x)
		{
			const int r = libusb_submit_transfer(x->t);
			if (r == 0)
			{
				x->active = true;
				return true;
			}
			if (r == LIBUSB_ERROR_NO_DEVICE)
				gone = true;
			else
				Console.Warning("USB Passthrough: Can't submit a transfer to endpoint %02x: %s", x->endpoint, libusb_error_name(r));
			return false;
		}

		/// Drops a transfer. One which is still in flight is cancelled and freed by its callback.
		void Orphan(std::unique_ptr<Transfer>& x)
		{
			if (!x)
				return;
			if (x->active)
			{
				x->orphan = true;
				libusb_cancel_transfer(x->t);
				orphans.push_back(std::move(x));
			}
			x.reset();
		}

		void RemoveOrphan(Transfer* x)
		{
			const auto it = std::find_if(orphans.begin(), orphans.end(), [x](const auto& o) { return o.get() == x; });
			if (it != orphans.end())
				orphans.erase(it);
		}

		void StopEndpoint(Endpoint& ep)
		{
			Orphan(ep.xfer);
			for (std::unique_ptr<Transfer>& x : ep.iso)
				Orphan(x);
			ep.iso.clear();
			ep.leftover.clear();
			ep.iso_in.clear();
			ep.iso_out.clear();
			ep.streaming = false;
		}

		void StopAll()
		{
			for (Endpoint& ep : eps)
				StopEndpoint(ep);
			Orphan(ctrl);
		}

		/// Waits until the cancelled transfers have come back, libusb doesn't allow to free them earlier.
		void WaitForOrphans()
		{
			const Common::Timer::Value start = Common::Timer::GetCurrentValue();
			while (!orphans.empty() &&
				   Common::Timer::ConvertValueToMilliseconds(Common::Timer::GetCurrentValue() - start) < 2000.0)
			{
				struct timeval tv = {0, 10000};
				libusb_handle_events_timeout_completed(ctx, &tv, nullptr);
			}
			if (!orphans.empty())
			{
				// Better a leak than freeing a transfer which libusb still uses.
				Console.Error("USB Passthrough: %zu transfers didn't come back.", orphans.size());
				for (std::unique_ptr<Transfer>& x : orphans)
					x.release();
				orphans.clear();
			}
		}

		std::vector<int> InterfacesOf(int config_value) const
		{
			std::vector<int> result;
			for (const std::vector<u8>& cfg : configs_raw)
			{
				if (cfg.size() < 9 || cfg[5] != config_value)
					continue;
				for (size_t pos = 0; pos + 2 <= cfg.size() && cfg[pos] >= 2; pos += cfg[pos])
				{
					if (cfg[pos + 1] == USB_DT_INTERFACE && pos + 9 <= cfg.size() &&
						std::find(result.begin(), result.end(), cfg[pos + 2]) == result.end())
					{
						result.push_back(cfg[pos + 2]);
					}
				}
			}
			return result;
		}

		int ActiveConfiguration() const
		{
			int config = 0;
			if (libusb_get_configuration(handle, &config) != 0)
				return 0;
			return config;
		}

		void DetachKernelDrivers(int config_value)
		{
			for (const int i : InterfacesOf(config_value))
			{
				if (libusb_kernel_driver_active(handle, i) != 1)
					continue;
				const int r = libusb_detach_kernel_driver(handle, i);
				if (r == 0)
				{
					DevCon.WriteLn("USB Passthrough: Detached the driver of interface %d from the computer.", i);
					if (std::find(detached.begin(), detached.end(), i) == detached.end())
						detached.push_back(i);
				}
				else
				{
					Console.Warning("USB Passthrough: Can't detach the driver of interface %d: %s", i, libusb_error_name(r));
				}
			}
		}

		void ClaimInterfaces()
		{
			const int config = ActiveConfiguration();
			DetachKernelDrivers(config);
			for (const int i : InterfacesOf(config))
			{
				const int r = libusb_claim_interface(handle, i);
				if (r == 0)
					claimed.push_back(i);
				else
					Console.Warning("USB Passthrough: Can't claim interface %d: %s", i, libusb_error_name(r));
			}
		}

		void ReleaseInterfaces()
		{
			for (const int i : claimed)
				libusb_release_interface(handle, i);
			claimed.clear();
		}

		/// The endpoints of the configuration and alternate settings the PS2 has picked.
		void UpdateEndpoints()
		{
			for (Endpoint& ep : eps)
			{
				if (!ep.xfer && ep.iso.empty())
					ep.type = USB_ENDPOINT_XFER_INVALID;
			}

			for (const std::vector<u8>& cfg : configs_raw)
			{
				if (cfg.size() < 9 || cfg[5] != dev.configuration)
					continue;

				int ifnum = -1;
				int alt = -1;
				for (size_t pos = 0; pos + 2 <= cfg.size() && cfg[pos] >= 2; pos += cfg[pos])
				{
					const u8 type = cfg[pos + 1];
					if (type == USB_DT_INTERFACE && pos + 9 <= cfg.size())
					{
						ifnum = cfg[pos + 2];
						alt = cfg[pos + 3];
					}
					else if (type == USB_DT_ENDPOINT && pos + 7 <= cfg.size() && ifnum >= 0 && ifnum < USB_MAX_INTERFACES &&
							 dev.altsetting[ifnum] == alt)
					{
						Endpoint& ep = eps[EndpointIndex(cfg[pos + 2])];
						const u16 raw = cfg[pos + 4] | (cfg[pos + 5] << 8);
						ep.type = cfg[pos + 3] & 3;
						ep.ifnum = static_cast<u8>(ifnum);
						ep.mps = static_cast<u16>((raw & 0x7ff) * (((raw >> 11) & 3) + 1));
					}
				}
			}
		}

		/// Makes the descriptors of a high speed (or faster) device valid for full speed.
		void PatchForFullSpeed(std::vector<u8>& cfg) const
		{
			for (size_t pos = 0; pos + 2 <= cfg.size() && cfg[pos] >= 2; pos += cfg[pos])
			{
				if (cfg[pos + 1] != USB_DT_ENDPOINT || pos + 7 > cfg.size())
					continue;

				const u16 raw = cfg[pos + 4] | (cfg[pos + 5] << 8);
				const u32 size = (raw & 0x7ff) * (((raw >> 11) & 3) + 1);
				// High speed intervals are 2^(n-1) microframes, full speed ones are in frames (or 2^(n-1) frames for iso).
				const u32 microframes = 1u << (std::clamp<int>(cfg[pos + 6], 1, 16) - 1);
				u32 new_size = size;
				u8 new_interval = cfg[pos + 6];
				switch (cfg[pos + 3] & 3)
				{
					case USB_ENDPOINT_XFER_BULK:
						new_size = std::min<u32>(size, FS_MAX_BULK);
						break;
					case USB_ENDPOINT_XFER_INT:
						new_size = std::min<u32>(size, FS_MAX_INTERRUPT);
						new_interval = static_cast<u8>(std::clamp<u32>(microframes / 8, 1, 255));
						break;
					case USB_ENDPOINT_XFER_ISOC:
						// What the device sends in one frame. Needs proper testing, no such device was tried.
						new_size = std::min<u32>(size * std::max<u32>(8 / microframes, 1), FS_MAX_ISO);
						new_interval = 1;
						break;
					default:
						break;
				}
				cfg[pos + 4] = static_cast<u8>(new_size);
				cfg[pos + 5] = static_cast<u8>(new_size >> 8);
				cfg[pos + 6] = new_interval;
			}
		}

		bool ReadDescriptors()
		{
			std::array<u8, 18> dd;
			int r = libusb_get_descriptor(handle, LIBUSB_DT_DEVICE, 0, dd.data(), static_cast<int>(dd.size()));
			if (r < static_cast<int>(dd.size()))
			{
				Console.Error("USB Passthrough: Can't read the device descriptor: %s", libusb_error_name(r));
				return false;
			}
			device_descriptor.assign(dd.begin(), dd.end());

			configs_raw.clear();
			for (u8 i = 0; i < dd[17]; i++)
			{
				std::array<u8, 9> header;
				r = libusb_get_descriptor(handle, LIBUSB_DT_CONFIG, i, header.data(), static_cast<int>(header.size()));
				if (r < static_cast<int>(header.size()))
				{
					Console.Error("USB Passthrough: Can't read configuration descriptor %u: %s", i, libusb_error_name(r));
					return false;
				}
				std::vector<u8> cfg(std::max<size_t>(header[2] | (header[3] << 8), header.size()));
				r = libusb_get_descriptor(handle, LIBUSB_DT_CONFIG, i, cfg.data(), static_cast<int>(cfg.size()));
				if (r < static_cast<int>(header.size()))
				{
					Console.Error("USB Passthrough: Can't read configuration descriptor %u: %s", i, libusb_error_name(r));
					return false;
				}
				cfg.resize(static_cast<size_t>(r));
				configs_raw.push_back(std::move(cfg));
			}

			configs = configs_raw;
			if (IsHighSpeed())
			{
				const u16 bcd = device_descriptor[2] | (device_descriptor[3] << 8);
				if (bcd > 0x0200)
				{
					device_descriptor[2] = 0x00;
					device_descriptor[3] = 0x02;
				}
				// Super speed devices give the size of endpoint 0 as a power of two.
				if (real_speed >= LIBUSB_SPEED_SUPER)
					device_descriptor[7] = 64;
				for (std::vector<u8>& cfg : configs)
					PatchForFullSpeed(cfg);
			}

			product = ReadString(handle, dd[15]);
			return true;
		}

		/// The descriptors for the generic code, which keeps track of the configuration and the alternate settings.
		void BuildDescriptors()
		{
			desc_dev = {};
			desc_dev.bcdUSB = device_descriptor[2] | (device_descriptor[3] << 8);
			desc_dev.bDeviceClass = device_descriptor[4];
			desc_dev.bDeviceSubClass = device_descriptor[5];
			desc_dev.bDeviceProtocol = device_descriptor[6];
			desc_dev.bMaxPacketSize0 = device_descriptor[7];
			desc_dev.bNumConfigurations = static_cast<u8>(configs.size());

			desc.id.idVendor = device_descriptor[8] | (device_descriptor[9] << 8);
			desc.id.idProduct = device_descriptor[10] | (device_descriptor[11] << 8);
			desc.id.bcdDevice = device_descriptor[12] | (device_descriptor[13] << 8);
			desc.id.iManufacturer = device_descriptor[14];
			desc.id.iProduct = device_descriptor[15];
			desc.id.iSerialNumber = device_descriptor[16];

			for (const std::vector<u8>& cfg : configs)
			{
				USBDescConfig& c = desc_dev.confs.emplace_back();
				c.bNumInterfaces = cfg[4];
				c.bConfigurationValue = cfg[5];
				c.iConfiguration = cfg[6];
				c.bmAttributes = cfg[7];
				c.bMaxPower = cfg[8];

				for (size_t pos = 0; pos + 2 <= cfg.size() && cfg[pos] >= 2; pos += cfg[pos])
				{
					if (cfg[pos + 1] == USB_DT_INTERFACE && pos + 9 <= cfg.size())
					{
						USBDescIface& i = c.ifs.emplace_back();
						i.bInterfaceNumber = cfg[pos + 2];
						i.bAlternateSetting = cfg[pos + 3];
						i.bInterfaceClass = cfg[pos + 5];
						i.bInterfaceSubClass = cfg[pos + 6];
						i.bInterfaceProtocol = cfg[pos + 7];
						i.iInterface = cfg[pos + 8];
					}
					else if (cfg[pos + 1] == USB_DT_ENDPOINT && pos + 7 <= cfg.size() && !c.ifs.empty())
					{
						USBDescEndpoint ep = {};
						ep.bEndpointAddress = cfg[pos + 2];
						ep.bmAttributes = cfg[pos + 3];
						ep.wMaxPacketSize = cfg[pos + 4] | (cfg[pos + 5] << 8);
						ep.bInterval = cfg[pos + 6];
						c.ifs.back().eps.push_back(ep);
						c.ifs.back().bNumEndpoints = static_cast<u8>(c.ifs.back().eps.size());
					}
				}
			}

			desc.full = &desc_dev;
			desc.str = s_no_strings;
			dev.klass.product_desc = product.c_str();

			usb_desc_init(&dev);
			if (real_speed == LIBUSB_SPEED_LOW)
			{
				dev.speed = USB_SPEED_LOW;
				dev.speedmask = USB_SPEED_MASK_LOW;
			}
		}

		bool Open()
		{
			u16 vendor_id, product_id;
			std::string location;
			if (!ParseDeviceId(device_id, &vendor_id, &product_id, &location))
				return false;

			libusb_device** list = nullptr;
			const ssize_t count = libusb_get_device_list(ctx, &list);
			libusb_device* found = nullptr;
			for (ssize_t i = 0; i < count; i++)
			{
				libusb_device_descriptor dd;
				if (libusb_get_device_descriptor(list[i], &dd) != 0 || dd.idVendor != vendor_id || dd.idProduct != product_id)
					continue;
				// The same port first, else the same kind of device in another one.
				if (GetLocation(list[i]) == location)
				{
					found = list[i];
					break;
				}
				if (!found)
					found = list[i];
			}

			int r = LIBUSB_ERROR_NOT_FOUND;
			if (found)
			{
				r = libusb_open(found, &handle);
				if (r == 0)
				{
					real_speed = libusb_get_device_speed(found);
					location = GetLocation(found);
				}
			}
			if (list)
				libusb_free_device_list(list, 1);

			if (r != 0)
			{
				handle = nullptr;
				if (r != last_open_error)
				{
					if (r == LIBUSB_ERROR_NOT_FOUND)
						Console.WriteLn("USB Passthrough: Waiting for %04x:%04x to be plugged in.", vendor_id, product_id);
					else if (r == LIBUSB_ERROR_ACCESS)
						Console.Error("USB Passthrough: No permission to open %04x:%04x.", vendor_id, product_id);
					else
						Console.Error("USB Passthrough: Can't open %04x:%04x: %s", vendor_id, product_id, libusb_error_name(r));
					last_open_error = r;
				}
				return false;
			}
			last_open_error = 0;
			gone = false;

			if (!ReadDescriptors())
			{
				Close();
				return false;
			}
			ClaimInterfaces();
			BuildDescriptors();

			description = fmt::format("{} [{:04x}:{:04x}] at {}", product.empty() ? "device" : product, vendor_id, product_id, location);
			Console.WriteLn("USB Passthrough: Connected %s, %s.", description.c_str(), SpeedName(real_speed));
			if (IsHighSpeed())
				Console.WriteLn("USB Passthrough: The PS2 sees it as a full speed device.");
			return true;
		}

		void Close()
		{
			if (!handle)
				return;

			StopAll();
			WaitForOrphans();
			ReleaseInterfaces();
			for (const int i : detached)
				libusb_attach_kernel_driver(handle, i);
			detached.clear();
			libusb_close(handle);
			handle = nullptr;
			Console.WriteLn("USB Passthrough: Released %s.", description.c_str());
		}

		bool SetConfiguration(int value)
		{
			StopAll();
			ReleaseInterfaces();
			// Linux refuses to change the configuration while a driver of the computer uses the device.
			DetachKernelDrivers(ActiveConfiguration());
			const int r = libusb_set_configuration(handle, (value == 0) ? -1 : value);
			if (r != 0 && r != LIBUSB_ERROR_NOT_SUPPORTED)
			{
				Console.Error("USB Passthrough: Can't set configuration %d: %s", value, libusb_error_name(r));
				ClaimInterfaces();
				return false;
			}
			ClaimInterfaces();
			usb_desc_set_config(&dev, value);
			UpdateEndpoints();
			return true;
		}

		bool SetInterface(int ifnum, int alt)
		{
			for (Endpoint& ep : eps)
			{
				if (ep.type != USB_ENDPOINT_XFER_INVALID && ep.ifnum == ifnum)
					StopEndpoint(ep);
			}
			const int r = libusb_set_interface_alt_setting(handle, ifnum, alt);
			if (r != 0)
			{
				Console.Error("USB Passthrough: Can't select alternate setting %d of interface %d: %s", alt, ifnum,
					libusb_error_name(r));
				return false;
			}
			usb_desc_set_interface(&dev, ifnum, alt);
			UpdateEndpoints();
			return true;
		}

		bool ClearHalt(u8 address)
		{
			StopEndpoint(eps[EndpointIndex(address)]);
			const int r = libusb_clear_halt(handle, address);
			if (r != 0)
				DevCon.Warning("USB Passthrough: Can't clear the halt of endpoint %02x: %s", address, libusb_error_name(r));
			return (r == 0);
		}

		void IsoDone(Transfer* x)
		{
			Endpoint& ep = eps[EndpointIndex(x->endpoint)];
			libusb_transfer* t = x->t;
			bool keep = false;

			if (x->endpoint & USB_DIR_IN)
			{
				if (x->status == LIBUSB_TRANSFER_COMPLETED)
				{
					for (int i = 0; i < t->num_iso_packets; i++)
					{
						const libusb_iso_packet_descriptor& pd = t->iso_packet_desc[i];
						if (pd.status != LIBUSB_TRANSFER_COMPLETED)
							continue;
						const u8* data = libusb_get_iso_packet_buffer_simple(t, static_cast<unsigned int>(i));
						ep.iso_in.emplace_back(data, data + pd.actual_length);
					}
					while (ep.iso_in.size() > ISO_FIFO_MAX)
						ep.iso_in.pop_front();
				}
				keep = ep.streaming && x->status != LIBUSB_TRANSFER_NO_DEVICE && x->status != LIBUSB_TRANSFER_CANCELLED &&
					   Submit(x);
			}

			if (!keep)
			{
				const auto it = std::find_if(ep.iso.begin(), ep.iso.end(), [x](const auto& o) { return o.get() == x; });
				if (it != ep.iso.end())
					ep.iso.erase(it);
				if (ep.iso.empty())
					ep.streaming = false;
			}
		}

		void StartIsoIn(u8 address, Endpoint& ep)
		{
			if (ep.mps == 0)
				return;

			ep.streaming = true;
			for (int i = 0; i < ISO_TRANSFERS; i++)
			{
				std::unique_ptr<Transfer> x = NewTransfer(address, static_cast<size_t>(ep.mps) * ISO_PACKETS, ISO_PACKETS);
				libusb_fill_iso_transfer(x->t, handle, address, x->buffer.data(), static_cast<int>(x->buffer.size()),
					ISO_PACKETS, TransferCallback, x.get(), 0);
				libusb_set_iso_packet_lengths(x->t, ep.mps);
				if (!Submit(x.get()))
					break;
				ep.iso.push_back(std::move(x));
			}
			if (ep.iso.empty())
				ep.streaming = false;
		}

		void FlushIsoOut(u8 address, Endpoint& ep)
		{
			if (ep.iso_out.empty())
				return;

			if (ep.iso.size() >= ISO_OUT_MAX_TRANSFERS)
			{
				// The PS2 sends faster than the device takes it.
				if (!ep.iso_out_dropped)
					Console.Warning("USB Passthrough: Dropping isochronous data for endpoint %02x.", address);
				ep.iso_out_dropped = true;
				ep.iso_out.clear();
				return;
			}

			size_t total = 0;
			for (const std::vector<u8>& pk : ep.iso_out)
				total += pk.size();

			const int packets = static_cast<int>(ep.iso_out.size());
			std::unique_ptr<Transfer> x = NewTransfer(address, total, packets);
			libusb_fill_iso_transfer(x->t, handle, address, x->buffer.data(), static_cast<int>(total), packets,
				TransferCallback, x.get(), 0);
			size_t pos = 0;
			for (int i = 0; i < packets; i++)
			{
				const std::vector<u8>& pk = ep.iso_out[static_cast<size_t>(i)];
				if (!pk.empty())
					std::memcpy(x->buffer.data() + pos, pk.data(), pk.size());
				x->t->iso_packet_desc[i].length = static_cast<unsigned int>(pk.size());
				pos += pk.size();
			}
			ep.iso_out.clear();
			if (Submit(x.get()))
				ep.iso.push_back(std::move(x));
		}

		void HandleIso(USBPacket* p, u8 address, Endpoint& ep)
		{
			const size_t len = usb_packet_size(p);
			if (address & USB_DIR_IN)
			{
				if (!ep.streaming)
					StartIsoIn(address, ep);

				// A full speed frame holds one packet, the 8 microframes of a high speed one up to 8.
				const int max_packets = IsHighSpeed() ? 8 : 1;
				for (int i = 0; i < max_packets && !ep.iso_in.empty(); i++)
				{
					const std::vector<u8>& pk = ep.iso_in.front();
					const size_t done = static_cast<size_t>(p->actual_length);
					if (done + pk.size() > len)
					{
						if (done == 0)
						{
							usb_packet_copy(p, const_cast<u8*>(pk.data()), len);
							ep.iso_in.pop_front();
						}
						break;
					}
					if (!pk.empty())
						usb_packet_copy(p, const_cast<u8*>(pk.data()), pk.size());
					ep.iso_in.pop_front();
				}
				return;
			}

			std::vector<u8> data(len);
			if (len)
				usb_packet_copy(p, data.data(), len);

			// A high speed device takes the data of one frame in several microframes.
			const size_t chunk = (IsHighSpeed() && ep.mps) ? ep.mps : std::max<size_t>(len, 1);
			for (size_t pos = 0; pos < len || pos == 0; pos += chunk)
			{
				ep.iso_out.emplace_back(data.begin() + pos, data.begin() + std::min(len, pos + chunk));
				if (len == 0)
					break;
			}
			ep.iso_out_time = Common::Timer::GetCurrentValue();
			if (ep.iso_out.size() >= ISO_PACKETS)
				FlushIsoOut(address, ep);
		}

		void FlushIsoOutputs()
		{
			const Common::Timer::Value now = Common::Timer::GetCurrentValue();
			for (u32 i = 0; i < eps.size(); i++)
			{
				Endpoint& ep = eps[i];
				if (!ep.iso_out.empty() && Common::Timer::ConvertValueToMilliseconds(now - ep.iso_out_time) >= ISO_OUT_FLUSH_MS)
					FlushIsoOut(static_cast<u8>(i & 0x0f), ep);
			}
		}

		void HandleData(USBPacket* p)
		{
			const u8 address = static_cast<u8>(p->ep->nr | ((p->pid == USB_TOKEN_IN) ? USB_DIR_IN : USB_DIR_OUT));
			Endpoint& ep = eps[EndpointIndex(address)];
			if (ep.type == USB_ENDPOINT_XFER_INVALID || ep.type == USB_ENDPOINT_XFER_CONTROL)
			{
				p->status = USB_RET_STALL;
				return;
			}
			if (ep.type == USB_ENDPOINT_XFER_ISOC)
			{
				HandleIso(p, address, ep);
				return;
			}

			const size_t len = usb_packet_size(p);
			if (address & USB_DIR_IN)
			{
				if (!ep.leftover.empty())
				{
					const size_t n = std::min(len, ep.leftover.size());
					usb_packet_copy(p, ep.leftover.data(), n);
					ep.leftover.erase(ep.leftover.begin(), ep.leftover.begin() + n);
					return;
				}

				if (ep.xfer)
				{
					if (ep.xfer->active)
					{
						p->status = USB_RET_NAK;
						return;
					}
					std::unique_ptr<Transfer> x = std::move(ep.xfer);
					if constexpr (LOG_TRANSFERS)
						DevCon.WriteLn("USB Passthrough: IN %02x: %d bytes, status %d", address, x->length, x->status);
					p->status = MapStatus(x->status);
					if (p->status != USB_RET_SUCCESS)
						return;
					const size_t got = static_cast<size_t>(x->length);
					const size_t n = std::min(len, got);
					if (n)
						usb_packet_copy(p, x->buffer.data(), n);
					// The request was rounded up to whole packets of the device, the rest is for the next one.
					if (got > n)
						ep.leftover.assign(x->buffer.begin() + n, x->buffer.begin() + got);
					return;
				}

				if (len == 0)
					return;

				const size_t size = ep.mps ? ((len + ep.mps - 1) / ep.mps * ep.mps) : len;
				std::unique_ptr<Transfer> x = NewTransfer(address, size);
				if (ep.type == USB_ENDPOINT_XFER_INT)
					libusb_fill_interrupt_transfer(x->t, handle, address, x->buffer.data(), static_cast<int>(size), TransferCallback, x.get(), 0);
				else
					libusb_fill_bulk_transfer(x->t, handle, address, x->buffer.data(), static_cast<int>(size), TransferCallback, x.get(), 0);
				if (!Submit(x.get()))
				{
					p->status = gone ? USB_RET_NODEV : USB_RET_STALL;
					return;
				}
				ep.xfer = std::move(x);
				p->status = USB_RET_NAK;
				return;
			}

			// OUT: the controller presents the same data again until the transfer has finished.
			if (ep.xfer)
			{
				if (ep.xfer->active)
				{
					p->status = USB_RET_NAK;
					return;
				}
				std::unique_ptr<Transfer> x = std::move(ep.xfer);
				if constexpr (LOG_TRANSFERS)
					DevCon.WriteLn("USB Passthrough: OUT %02x: %d bytes, status %d", address, x->length, x->status);
				p->status = MapStatus(x->status);
				if (p->status == USB_RET_SUCCESS)
					p->actual_length = std::min(x->length, static_cast<int>(len));
				return;
			}

			std::unique_ptr<Transfer> x = NewTransfer(address, len);
			if (len)
				usb_packet_copy(p, x->buffer.data(), len);
			p->actual_length = 0;
			if (ep.type == USB_ENDPOINT_XFER_INT)
				libusb_fill_interrupt_transfer(x->t, handle, address, x->buffer.data(), static_cast<int>(len), TransferCallback, x.get(), 0);
			else
				libusb_fill_bulk_transfer(x->t, handle, address, x->buffer.data(), static_cast<int>(len), TransferCallback, x.get(), 0);
			if (!Submit(x.get()))
			{
				p->status = gone ? USB_RET_NODEV : USB_RET_STALL;
				return;
			}
			ep.xfer = std::move(x);
			p->status = USB_RET_NAK;
		}

		void CopyDescriptor(USBPacket* p, const std::vector<u8>& d, int length, u8* data)
		{
			const size_t n = std::min(d.size(), static_cast<size_t>(length));
			std::memcpy(data, d.data(), n);
			p->actual_length = static_cast<int>(n);
		}

		void HandleControl(USBPacket* p, int request, int value, int index, int length, u8* data)
		{
			switch (request)
			{
				case DeviceOutRequest | USB_REQ_SET_ADDRESS:
					dev.addr = static_cast<u8>(value);
					return;

				case DeviceOutRequest | USB_REQ_SET_CONFIGURATION:
					if (!SetConfiguration(value & 0xff))
						p->status = USB_RET_STALL;
					return;

				case DeviceRequest | USB_REQ_GET_CONFIGURATION:
					if (length > 0)
					{
						data[0] = static_cast<u8>(dev.configuration);
						p->actual_length = 1;
					}
					return;

				case InterfaceOutRequest | USB_REQ_SET_INTERFACE:
					if (!SetInterface(index & 0xff, value & 0xff))
						p->status = USB_RET_STALL;
					return;

				case InterfaceRequest | USB_REQ_GET_INTERFACE:
					if (length > 0 && index >= 0 && index < USB_MAX_INTERFACES)
					{
						data[0] = static_cast<u8>(dev.altsetting[index]);
						p->actual_length = 1;
					}
					return;

				case EndpointOutRequest | USB_REQ_CLEAR_FEATURE:
					if (value == 0) // ENDPOINT_HALT
					{
						if (!ClearHalt(static_cast<u8>(index & 0xff)))
							p->status = USB_RET_STALL;
						return;
					}
					break;

				case DeviceRequest | USB_REQ_GET_DESCRIPTOR:
					switch (value >> 8)
					{
						case USB_DT_DEVICE:
							CopyDescriptor(p, device_descriptor, length, data);
							return;
						case USB_DT_CONFIG:
							if ((value & 0xff) < static_cast<int>(configs.size()))
								CopyDescriptor(p, configs[value & 0xff], length, data);
							else
								p->status = USB_RET_STALL;
							return;
						case USB_DT_DEVICE_QUALIFIER:
						case USB_DT_OTHER_SPEED_CONFIG:
							// A full speed only device has none.
							if (IsHighSpeed())
							{
								p->status = USB_RET_STALL;
								return;
							}
							break;
						default:
							break;
					}
					break;

				default:
					break;
			}

			ForwardControl(p, request, length, data);
		}

		/// Sends a request to the device. The PS2 gets NAKs until the answer is there, then the same request again.
		void ForwardControl(USBPacket* p, int request, int length, u8* data)
		{
			const bool in = (request & (USB_DIR_IN << 8)) != 0;
			if (ctrl && std::memcmp(ctrl_setup.data(), dev.setup_buf, ctrl_setup.size()) == 0 &&
				(in || (ctrl_out.size() == static_cast<size_t>(length) && (length == 0 || std::memcmp(ctrl_out.data(), data, length) == 0))))
			{
				if (ctrl->active)
				{
					p->status = USB_RET_NAK;
					return;
				}

				std::unique_ptr<Transfer> x = std::move(ctrl);
				if constexpr (LOG_TRANSFERS)
					DevCon.WriteLn("USB Passthrough: control %04x: %d bytes, status %d", request, x->length, x->status);
				p->status = MapStatus(x->status);
				if (p->status == USB_RET_SUCCESS && in)
				{
					const size_t n = std::min(static_cast<size_t>(x->length), static_cast<size_t>(length));
					std::memcpy(data, x->buffer.data() + LIBUSB_CONTROL_SETUP_SIZE, n);
					p->actual_length = static_cast<int>(n);
				}
				return;
			}

			// The PS2 has given up on the last one, or this is a new one.
			Orphan(ctrl);

			std::unique_ptr<Transfer> x = NewTransfer(0, LIBUSB_CONTROL_SETUP_SIZE + static_cast<size_t>(length));
			std::memcpy(x->buffer.data(), dev.setup_buf, LIBUSB_CONTROL_SETUP_SIZE);
			// The generic code may have shortened the request, the device gets what the data stage carries.
			x->buffer[6] = static_cast<u8>(length);
			x->buffer[7] = static_cast<u8>(length >> 8);
			if (!in && length > 0)
				std::memcpy(x->buffer.data() + LIBUSB_CONTROL_SETUP_SIZE, data, length);
			libusb_fill_control_transfer(x->t, handle, x->buffer.data(), TransferCallback, x.get(), CONTROL_TIMEOUT_MS);
			if (!Submit(x.get()))
			{
				p->status = gone ? USB_RET_NODEV : USB_RET_STALL;
				return;
			}

			std::memcpy(ctrl_setup.data(), dev.setup_buf, ctrl_setup.size());
			if (in)
				ctrl_out.clear();
			else
				ctrl_out.assign(data, data + length);
			ctrl = std::move(x);
			p->status = USB_RET_NAK;
		}

		void Unplug(USBPort* usb_port)
		{
			if (!dev.attached)
				return;
			if (dev.state != USB_STATE_NOTATTACHED)
				usb_detach(usb_port);
			dev.attached = false;
			dev.addr = 0;
			dev.remote_wakeup = 0;
		}
	};

	static void LIBUSB_CALL TransferCallback(libusb_transfer* t)
	{
		Transfer* x = static_cast<Transfer*>(t->user_data);
		PassthroughState* s = x->s;
		x->active = false;
		x->status = t->status;
		x->length = t->actual_length;
		if (t->status == LIBUSB_TRANSFER_NO_DEVICE)
			s->gone = true;

		if (x->orphan)
		{
			s->RemoveOrphan(x);
			return;
		}
		if (t->type == LIBUSB_TRANSFER_TYPE_ISOCHRONOUS)
			s->IsoDone(x);
	}

	static void passthrough_handle_reset(USBDevice* dev)
	{
		PassthroughState* s = USB_CONTAINER_OF(dev, PassthroughState, dev);
		s->StopAll();
	}

	static void passthrough_handle_control(USBDevice* dev, USBPacket* p, int request, int value, int index, int length, u8* data)
	{
		PassthroughState* s = USB_CONTAINER_OF(dev, PassthroughState, dev);
		s->Pump();
		if (!s->handle || s->gone)
		{
			p->status = USB_RET_NODEV;
			return;
		}
		s->HandleControl(p, request, value, index, length, data);
	}

	static void passthrough_handle_data(USBDevice* dev, USBPacket* p)
	{
		PassthroughState* s = USB_CONTAINER_OF(dev, PassthroughState, dev);
		s->Pump();
		if (!s->handle || s->gone)
		{
			p->status = USB_RET_NODEV;
			return;
		}
		s->HandleData(p);
	}

	static void passthrough_handle_destroy(USBDevice* dev)
	{
		delete USB_CONTAINER_OF(dev, PassthroughState, dev);
	}

	static std::string GetConfiguredDevice(SettingsInterface& si, u32 port)
	{
		return USB::GetConfigString(si, port, PassthroughDevice::TYPE_NAME, PassthroughDevice::DEVICE_KEY);
	}

	USBDevice* PassthroughDevice::CreateDevice(SettingsInterface& si, u32 port, u32 subtype) const
	{
		PassthroughState* s = new PassthroughState(port);
		const int r = libusb_init(&s->ctx);
		if (r != 0)
		{
			Console.Error("USB Passthrough: libusb_init() failed: %s", libusb_error_name(r));
			s->ctx = nullptr;
			delete s;
			return nullptr;
		}

		s->device_id = GetConfiguredDevice(si, port);
		s->desc.full = &s->desc_dev;
		s->desc.str = s_no_strings;
		s->dev.flags |= (1 << USB_DEV_FLAG_IS_HOST);
		s->dev.klass.handle_attach = usb_desc_attach;
		s->dev.klass.handle_reset = passthrough_handle_reset;
		s->dev.klass.handle_control = passthrough_handle_control;
		s->dev.klass.handle_data = passthrough_handle_data;
		s->dev.klass.unrealize = passthrough_handle_destroy;
		s->dev.klass.usb_desc = &s->desc;
		s->dev.klass.product_desc = "USB Passthrough";

		usb_desc_init(&s->dev);
		usb_ep_init(&s->dev);

		if (s->device_id.empty())
			Console.Warning("USB Passthrough: No device selected for port %s.", USB::GetPortName(port).c_str());
		return &s->dev;
	}

	void PassthroughDevice::Poll(USBDevice* dev, USBPort* port) const
	{
		PassthroughState* s = USB_CONTAINER_OF(dev, PassthroughState, dev);
		const Common::Timer::Value now = Common::Timer::GetCurrentValue();

		if (s->handle && Common::Timer::ConvertValueToMilliseconds(now - s->last_pump) >= PUMP_INTERVAL_MS)
		{
			s->Pump();
			s->FlushIsoOutputs();
		}

		// A loaded state brings the bus of its time: unplug, the device is plugged in again below.
		if (s->needs_replug)
		{
			s->needs_replug = false;
			s->Unplug(port);
		}

		if (s->handle && (s->gone || s->reopen))
		{
			if (s->gone)
				Console.WriteLn("USB Passthrough: %s was unplugged from the computer.", s->description.c_str());
			s->Unplug(port);
			s->Close();
			s->gone = false;
			if (s->reopen)
				s->last_scan = 0;
		}
		s->reopen = false;

		if (!s->handle)
		{
			if (s->device_id.empty() || (s->last_scan != 0 && Common::Timer::ConvertValueToMilliseconds(now - s->last_scan) < SCAN_INTERVAL_MS))
				return;
			s->last_scan = now;
			if (!s->Open())
				return;
		}

		if (!dev->attached)
		{
			dev->attached = true;
			usb_attach(port);
		}
	}

	const char* PassthroughDevice::Name() const
	{
		return TRANSLATE_NOOP("USB", "USB Passthrough");
	}

	const char* PassthroughDevice::TypeName() const
	{
		return TYPE_NAME;
	}

	const char* PassthroughDevice::IconName() const
	{
		return ICON_PF_USB;
	}

	bool PassthroughDevice::IsHotplug() const
	{
		return true;
	}

	bool PassthroughDevice::Freeze(USBDevice* dev, StateWrapper& sw) const
	{
		// The real device can't go back in time: what was in flight is dropped, and the PS2 sees it plugged in anew.
		if (!sw.DoMarker("PassthroughDevice"))
			return false;

		if (sw.IsReading())
		{
			PassthroughState* s = USB_CONTAINER_OF(dev, PassthroughState, dev);
			s->StopAll();
			s->needs_replug = true;
		}
		return true;
	}

	std::span<const SettingInfo> PassthroughDevice::Settings(u32 subtype) const
	{
		static constexpr SettingInfo info[] = {
			{SettingInfo::Type::StringList, DEVICE_KEY, TRANSLATE_NOOP("USB", "Device"),
				TRANSLATE_NOOP("USB", "USB device of this computer which is connected to the PS2. The computer can't use it meanwhile."),
				"", nullptr, nullptr, nullptr, nullptr, nullptr, &GetDeviceOptions, 0.0f},
		};
		return info;
	}

	void PassthroughDevice::UpdateSettings(USBDevice* dev, SettingsInterface& si) const
	{
		PassthroughState* s = USB_CONTAINER_OF(dev, PassthroughState, dev);
		std::string id = GetConfiguredDevice(si, s->port);
		if (id == s->device_id)
			return;
		s->device_id = std::move(id);
		s->reopen = true;
		s->last_scan = 0;
		s->last_open_error = 0;
	}
} // namespace usb_passthrough
