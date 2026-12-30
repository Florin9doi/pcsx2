// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "FireWire/deviceproxy.h"

namespace FireWire::Devices
{
	class HDDDevice final : public FireWire::FireWireDevice
	{
	public:
		bool Open(FireWireDeviceHost& host) override;
		void Close() override;
		bool ReadQuadlet(u64 offset, u32* value) override;
		bool Write(u64 offset, const u32* payload, u32 payload_quads) override;

	private:
		bool Handle_scsi(u32 *cdb);
		void OpenImage(const std::string& path);
		void CloseImage();

		FireWireDeviceHost* m_host;
		u32 m_fifoStatusAddr;
		std::FILE* m_hdd_file = nullptr;
	};

	class HDDDeviceProxy final : public FireWireDeviceProxy
	{
	public:
		const char* Name() const override;
		const char* TypeName() const override;
		const char* IconName() const override;
		std::unique_ptr<FireWireDevice> CreateDevice() const override;
		std::span<const SettingInfo> Settings() const override;
		bool Freeze(FireWireDevice* dev, StateWrapper& sw) const override;
	};
} // namespace FireWire::Devices
