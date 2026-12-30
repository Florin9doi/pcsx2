// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "deviceproxy.h"
#include "usb-eyetoy/usb-eyetoy-webcam.h"
#include "usb-hid/usb-hid.h"
#include "usb-hub/usb-hub.h"
#include "usb-link/usb-link.h"
#include "usb-mic/usb-headset.h"
#include "usb-mic/usb-mic.h"
#include "usb-mic/usb-voice.h"
#include "usb-modem/usb-modem.h"
#include "usb-msd/usb-msd.h"
#include "usb-pad/usb-buzz.h"
#include "usb-pad/usb-flightstick.h"
#include "usb-pad/usb-gametrak.h"
#include "usb-pad/usb-headtracker.h"
#include "usb-pad/usb-pachislot.h"
#include "usb-pad/usb-realplay.h"
#include "usb-pad/usb-rhythm.h"
#include "usb-pad/usb-seamic.h"
#include "usb-pad/usb-train.h"
#include "usb-pad/usb-trance-vibrator.h"
#include "usb-pad/usb-turntable.h"
#include "usb-pad/usb-wheel.h"
#include "usb-printer/usb-printer.h"
#include "usb-passthrough/usb-passthrough.h"
#include "usb-psp/usb-psp.h"
#include "usb-lightgun/guncon2.h"
#include "usb-perfect-pool-camera/perfect-pool-camera.h"
#include "usb-python2/usb-python2.h"
#include "usb-radio/usb-radio.h"

RegisterDevice* RegisterDevice::registerDevice = nullptr;

DeviceProxy::~DeviceProxy() = default;

std::span<const char*> DeviceProxy::SubTypes() const
{
	return {};
}

std::span<const InputBindingInfo> DeviceProxy::Bindings(u32 subtype) const
{
	return {};
}

std::span<const SettingInfo> DeviceProxy::Settings(u32 subtype) const
{
	return {};
}

bool DeviceProxy::MapAutomaticBindings(SettingsInterface& si, u32 port, const std::vector<std::pair<GenericInputBinding, std::string>>& mapping) const
{
	return false;
}

float DeviceProxy::GetBindingValue(const USBDevice* dev, u32 bind) const
{
	return 0.0f;
}

void DeviceProxy::SetBindingValue(USBDevice* dev, u32 bind, float value) const
{
}

bool DeviceProxy::Freeze(USBDevice* dev, StateWrapper& sw) const
{
	return false;
}

void DeviceProxy::UpdateSettings(USBDevice* dev, SettingsInterface& si) const
{
}

void DeviceProxy::InputDeviceConnected(USBDevice* dev, const std::string_view identifier) const
{
}

void DeviceProxy::InputDeviceDisconnected(USBDevice* dev, const std::string_view identifier) const
{
}

bool DeviceProxy::IsHotplug() const
{
	return false;
}

void DeviceProxy::Poll(USBDevice* dev, USBPort* port) const
{
}

void DeviceProxy::StateReattached(USBDevice* dev) const
{
}

void RegisterDevice::Register()
{
	auto& inst = RegisterDevice::instance();
	if (inst.Map().size()) // FIXME Don't clear proxies, singstar keeps a copy to uninit audio
		return;
	inst.Add(DEVTYPE_WHEEL, new usb_pad::WheelDevice());
	inst.Add(DEVTYPE_RHYTHM, new usb_pad::RhythmDevice());
	inst.Add(DEVTYPE_MSD, new usb_msd::MsdDevice());
	inst.Add(DEVTYPE_MICROPHONE, new usb_mic::MicrophoneDevice());
	inst.Add(DEVTYPE_LOGITECH_HEADSET, new usb_mic::HeadsetDevice());
	inst.Add(DEVTYPE_HIDKEYBOARD, new usb_hid::HIDKbdDevice());
	inst.Add(DEVTYPE_HIDMOUSE, new usb_hid::HIDMouseDevice());
	inst.Add(DEVTYPE_TRACKBALL, new usb_hid::TrackballDevice());
	inst.Add(DEVTYPE_DJ, new usb_pad::DJTurntableDevice());
	inst.Add(DEVTYPE_BUZZ, new usb_pad::BuzzDevice());
	inst.Add(DEVTYPE_EYETOY, new usb_eyetoy::EyeToyWebCamDevice());
	inst.Add(DEVTYPE_TRANCE_VIBRATOR, new usb_pad::TranceVibratorDevice());
	inst.Add(DEVTYPE_SEGA_SEAMIC, new usb_pad::SeamicDevice());
	inst.Add(DEVTYPE_PRINTER, new usb_printer::PrinterDevice());
	inst.Add(DEVTYPE_GUNCON2, new usb_lightgun::GunCon2Device());
	inst.Add(DEVTYPE_GAMETRAK, new usb_pad::GametrakDevice());
	inst.Add(DEVTYPE_REALPLAY, new usb_pad::RealPlayDevice());
	inst.Add(DEVTYPE_TRAIN, new usb_pad::TrainDevice());
	inst.Add(DEVTYPE_PSP, new usb_psp::PspDevice());
	inst.Add(DEVTYPE_PYTHON2, new usb_python2::Python2Device());
	inst.Add(DEVTYPE_PERFECT_POOL_CAMERA, new usb_perfect_pool_camera::PerfectPoolCameraDevice());
	inst.Add(DEVTYPE_MODEM, new usb_modem::ModemDevice());
	inst.Add(DEVTYPE_LINK_CABLE, new usb_link::LinkCableDevice());
	inst.Add(DEVTYPE_HUB, new usb_hub::HubDevice());
	inst.Add(DEVTYPE_FLIGHTSTICK, new usb_pad::FlightStickDevice());
	inst.Add(DEVTYPE_HEAD_TRACKER, new usb_pad::HeadTrackerDevice());
	inst.Add(DEVTYPE_PACHISLOT, new usb_pad::PachiSlotDevice());
	inst.Add(DEVTYPE_RADIO, new usb_radio::RadioDevice());
	inst.Add(DEVTYPE_VOICE_RECOGNITION, new usb_mic::VoiceDevice());
	inst.Add(DEVTYPE_PASSTHROUGH, new usb_passthrough::PassthroughDevice());
}

void RegisterDevice::Unregister()
{
	registerDeviceMap.clear();
	delete registerDevice;
	registerDevice = nullptr;
}
