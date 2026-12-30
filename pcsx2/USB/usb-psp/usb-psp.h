// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "USB/deviceproxy.h"

// A PSP running usbpspcm.prx in PPSSPP (the TCP server on 127.0.0.1:27015), seen as a USB device.
//
// The link protocol (version 1, PPSSPP's Core/HLE/pspcm_manager.h, devtools/pspcm/PROTOCOL.md): messages of an 8 byte
// header (type, endpoint, session, payload length) and the payload. Whole transfers cross the link, never single packets.
//  - HELLO is answered with the PSP's descriptors, then the device is plugged into the port. One connection is one
//    cable plugged in, a lost connection unplugs it.
//  - The standard requests are answered here. SET_CONFIGURATION and SET_INTERFACE are passed on, the others go to the
//    PSP's driver with an id, and the guest is NAKed until the reply with that id came.
//  - OUT: the PSP gives a credit (id, size) for each receive request of its driver. The guest's packets are NAKed
//    without one, else collected until the transfer ends and sent as one message for that credit.
//  - IN: the guest's IN is NAKed and the PSP gets a token, it answers with the transfer of its oldest send request.
//  - A bus reset after the configuration and a loaded state start a new session (RESET), the connection stays.
//    Everything of the old session is dropped on both sides.
namespace usb_psp
{
	class PspDevice final : public DeviceProxy
	{
	public:
		USBDevice* CreateDevice(SettingsInterface& si, u32 port, u32 subtype) const override;
		const char* Name() const override;
		const char* TypeName() const override;
		const char* IconName() const override;

		bool Freeze(USBDevice* dev, StateWrapper& sw) const override;

		bool IsHotplug() const override { return true; }
		void Poll(USBDevice* dev, USBPort* port) const override;
		void StateReattached(USBDevice* dev) const override;
	};
} // namespace usb_psp
