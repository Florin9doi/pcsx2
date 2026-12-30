// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "Host.h"
#include "IconsPromptFont.h"
#include "StateWrapper.h"
#include "USB/USB.h"
#include "USB/qemu-usb/USBinternal.h"
#include "USB/usb-pad/usb-headtracker.h"

// Motion sensor of Sony's head mounted display (PUD-J5A), a USB HID "head tracker".

namespace usb_pad
{
	static const USBDescStrings desc_strings = {
		"",
		"SONY HMD",
		"SONY PUD-J5A"};

	static const uint8_t dev_descriptor[] = {
		0x12,        // bLength
		0x01,        // bDescriptorType (Device)
		0x10, 0x01,  // bcdUSB 1.10
		0x00,        // bDeviceClass (Use class information in the Interface Descriptors)
		0x00,        // bDeviceSubClass
		0x00,        // bDeviceProtocol
		0x08,        // bMaxPacketSize0 8
		0x4C, 0x05,  // idVendor 0x054C
		0x91, 0x00,  // idProduct 0x0091
		0x05, 0x01,  // bcdDevice 1.05
		0x01,        // iManufacturer (String Index)
		0x02,        // iProduct (String Index)
		0x00,        // iSerialNumber (String Index)
		0x01,        // bNumConfigurations 1
	};

	static const uint8_t config_descriptor[] = {
		0x09,        // bLength
		0x02,        // bDescriptorType (Configuration)
		0x22, 0x00,  // wTotalLength 34
		0x01,        // bNumInterfaces 1
		0x01,        // bConfigurationValue
		0x00,        // iConfiguration (String Index)
		0xC0,        // bmAttributes Self Powered
		0x00,        // bMaxPower 0mA

		0x09,        // bLength
		0x04,        // bDescriptorType (Interface)
		0x00,        // bInterfaceNumber 0
		0x00,        // bAlternateSetting
		0x01,        // bNumEndpoints 1
		0x03,        // bInterfaceClass
		0x00,        // bInterfaceSubClass
		0x00,        // bInterfaceProtocol
		0x00,        // iInterface (String Index)

		0x09,        // bLength
		0x21,        // bDescriptorType (HID)
		0x10, 0x01,  // bcdHID 1.10
		0x00,        // bCountryCode
		0x01,        // bNumDescriptors
		0x22,        // bDescriptorType[0] (HID)
		0x3B, 0x00,  // wDescriptorLength[0] 59

		0x07,        // bLength
		0x05,        // bDescriptorType (Endpoint)
		0x81,        // bEndpointAddress (IN/D2H)
		0x03,        // bmAttributes (Interrupt)
		0x08, 0x00,  // wMaxPacketSize 8
		0x08,        // bInterval 8 (unit depends on device speed)
	};

	static const uint8_t hid_report_descriptor[] = {
		0x05, 0x03,        // Usage Page (VR Ctrls)
		0x09, 0x05,        // Usage (Head Tracker)
		0xA1, 0x01,        // Collection (Application)
		0x05, 0x01,        //   Usage Page (Generic Desktop Ctrls)
		0x09, 0x35,        //   Usage (Rz)
		0x09, 0x33,        //   Usage (Rx)
		0x09, 0x34,        //   Usage (Ry)
		0x16, 0x00, 0x80,  //   Logical Minimum (-32768)
		0x26, 0xFF, 0x7F,  //   Logical Maximum (32767)
		0x36, 0x4C, 0xFF,  //   Physical Minimum (-180)
		0x46, 0xB4, 0x00,  //   Physical Maximum (180)
		0x75, 0x10,        //   Report Size (16)
		0x95, 0x03,        //   Report Count (3)
		0x81, 0x02,        //   Input (Data,Var,Abs,No Wrap,Linear,Preferred State,No Null Position)
		0x05, 0x08,        //   Usage Page (LEDs)
		0x15, 0x00,        //   Logical Minimum (0)
		0x25, 0x01,        //   Logical Maximum (1)
		0x35, 0x00,        //   Physical Minimum (0)
		0x45, 0x01,        //   Physical Maximum (1)
		0x75, 0x01,        //   Report Size (1)
		0x95, 0x06,        //   Report Count (6)
		0x19, 0x01,        //   Usage Minimum (Num Lock)
		0x29, 0x06,        //   Usage Maximum (Power)
		0x91, 0x02,        //   Output (Data,Var,Abs,No Wrap,Linear,Preferred State,No Null Position,Non-volatile)
		0x95, 0x01,        //   Report Count (1)
		0x75, 0x02,        //   Report Size (2)
		0x91, 0x01,        //   Output (Const,Array,Abs,No Wrap,Linear,Preferred State,No Null Position,Non-volatile)
		0xC0,              // End Collection
	};

	// Only the head can turn all the way (with the body), it can't nod or tilt further than this.
	static constexpr float YAW_RANGE = 32767.0f;
	static constexpr float PITCH_RANGE = 16384.0f;
	static constexpr float ROLL_RANGE = 16384.0f;

	static void headtracker_handle_control(USBDevice* dev, USBPacket* p,
		int request, int value, int index, int length, uint8_t* data)
	{
		switch (request)
		{
			case InterfaceRequest | USB_REQ_GET_DESCRIPTOR:
				if ((value >> 8) == USB_DT_REPORT)
				{
					std::memcpy(data, hid_report_descriptor, sizeof(hid_report_descriptor));
					p->actual_length = sizeof(hid_report_descriptor);
				}
				else
				{
					p->status = USB_RET_STALL;
				}
				break;
			case SET_REPORT: // resets the sensor
			case SET_IDLE:
				break;
			default:
				if (usb_desc_handle_control(dev, p, request, value, index, length, data) < 0)
					p->status = USB_RET_STALL;
				break;
		}
	}

	static void headtracker_handle_data(USBDevice* dev, USBPacket* p)
	{
		HeadTrackerState* s = USB_CONTAINER_OF(dev, HeadTrackerState, dev);

		if (p->pid != USB_TOKEN_IN || p->ep->nr != 1)
		{
			p->status = USB_RET_STALL;
			return;
		}

		const float* axis = s->axis;
		const s16 yaw = static_cast<s16>((axis[CID_HT_YAW_LEFT] - axis[CID_HT_YAW_RIGHT]) * YAW_RANGE);
		const s16 pitch = static_cast<s16>((axis[CID_HT_PITCH_UP] - axis[CID_HT_PITCH_DOWN]) * PITCH_RANGE);
		const s16 roll = static_cast<s16>((axis[CID_HT_ROLL_LEFT] - axis[CID_HT_ROLL_RIGHT]) * ROLL_RANGE);
		if (s->recenter)
		{
			s->center_yaw = yaw;
			s->center_pitch = pitch;
			s->center_roll = roll;
		}

		// These wrap around at 180 degrees.
		s->data.yaw = static_cast<s16>(yaw - s->center_yaw);
		s->data.pitch = static_cast<s16>(pitch - s->center_pitch);
		s->data.roll = static_cast<s16>(roll - s->center_roll);
		usb_packet_copy(p, &s->data, std::min<size_t>(sizeof(s->data), p->buffer_size));
	}

	static void headtracker_unrealize(USBDevice* dev)
	{
		HeadTrackerState* s = USB_CONTAINER_OF(dev, HeadTrackerState, dev);
		delete s;
	}

	const char* HeadTrackerDevice::Name() const
	{
		return TRANSLATE_NOOP("USB", "Head Tracker (PUD-J5A)");
	}

	const char* HeadTrackerDevice::TypeName() const
	{
		return "HeadTracker";
	}

	const char* HeadTrackerDevice::IconName() const
	{
		return ICON_PF_VR_HEADSET;
	}

	USBDevice* HeadTrackerDevice::CreateDevice(SettingsInterface& si, u32 port, u32 subtype) const
	{
		HeadTrackerState* s = new HeadTrackerState();

		s->desc.full = &s->desc_dev;
		s->desc.str = desc_strings;

		if (usb_desc_parse_dev(dev_descriptor, sizeof(dev_descriptor), s->desc, s->desc_dev) < 0)
			goto fail;
		if (usb_desc_parse_config(config_descriptor, sizeof(config_descriptor), s->desc_dev) < 0)
			goto fail;

		s->dev.speed = USB_SPEED_FULL;
		s->dev.klass.handle_attach = usb_desc_attach;
		s->dev.klass.handle_reset = nullptr;
		s->dev.klass.handle_control = headtracker_handle_control;
		s->dev.klass.handle_data = headtracker_handle_data;
		s->dev.klass.unrealize = headtracker_unrealize;
		s->dev.klass.usb_desc = &s->desc;
		s->dev.klass.product_desc = nullptr;

		usb_desc_init(&s->dev);
		usb_ep_init(&s->dev);

		return &s->dev;

	fail:
		headtracker_unrealize(&s->dev);
		return nullptr;
	}

	bool HeadTrackerDevice::Freeze(USBDevice* dev, StateWrapper& sw) const
	{
		return true;
	}

	float HeadTrackerDevice::GetBindingValue(const USBDevice* dev, u32 bind_index) const
	{
		const HeadTrackerState* s = USB_CONTAINER_OF(dev, const HeadTrackerState, dev);
		if (bind_index == CID_HT_RECENTER)
			return s->recenter ? 1.0f : 0.0f;
		return (bind_index < CID_HT_NUM_AXES) ? s->axis[bind_index] : 0.0f;
	}

	void HeadTrackerDevice::SetBindingValue(USBDevice* dev, u32 bind_index, float value) const
	{
		HeadTrackerState* s = USB_CONTAINER_OF(dev, HeadTrackerState, dev);
		if (bind_index == CID_HT_RECENTER)
			s->recenter = (value >= 0.5f);
		else if (bind_index < CID_HT_NUM_AXES)
			s->axis[bind_index] = std::clamp(value, 0.0f, 1.0f);
	}

	std::span<const InputBindingInfo> HeadTrackerDevice::Bindings(u32 subtype) const
	{
		static constexpr const InputBindingInfo bindings[] = {
			{"YawLeft", TRANSLATE_NOOP("USB", "Yaw Left"), nullptr, InputBindingInfo::Type::HalfAxis, CID_HT_YAW_LEFT, GenericInputBinding::MotionYawLeft},
			{"YawRight", TRANSLATE_NOOP("USB", "Yaw Right"), nullptr, InputBindingInfo::Type::HalfAxis, CID_HT_YAW_RIGHT, GenericInputBinding::MotionYawRight},
			{"PitchUp", TRANSLATE_NOOP("USB", "Pitch Up"), nullptr, InputBindingInfo::Type::HalfAxis, CID_HT_PITCH_UP, GenericInputBinding::MotionPitchUp},
			{"PitchDown", TRANSLATE_NOOP("USB", "Pitch Down"), nullptr, InputBindingInfo::Type::HalfAxis, CID_HT_PITCH_DOWN, GenericInputBinding::MotionPitchDown},
			{"RollLeft", TRANSLATE_NOOP("USB", "Roll Left"), nullptr, InputBindingInfo::Type::HalfAxis, CID_HT_ROLL_LEFT, GenericInputBinding::MotionRollLeft},
			{"RollRight", TRANSLATE_NOOP("USB", "Roll Right"), nullptr, InputBindingInfo::Type::HalfAxis, CID_HT_ROLL_RIGHT, GenericInputBinding::MotionRollRight},
			{"Recenter", TRANSLATE_NOOP("USB", "Recenter"), nullptr, InputBindingInfo::Type::Button, CID_HT_RECENTER, GenericInputBinding::R3},
		};

		return bindings;
	}
} // namespace usb_pad
