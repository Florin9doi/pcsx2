// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "SIO/Pad/PadLightgun.h"
#include "SIO/Pad/Pad.h"
#include "SIO/Sio.h"
#include "SIO/Sio0.h"

#include "Common.h"
#include "Counters.h"
#include "GS.h"
#include "GS/GS.h"
#include "GS/GSRegs.h"
#include "Host.h"
#include "ImGui/ImGuiManager.h"
#include "Input/InputManager.h"
#include "IopCounters.h"
#include "IopDma.h"
#include "IopHw.h"
#include "R3000A.h"

#include "common/SettingsInterface.h"
#include "common/StringUtil.h"

#include "IconsPromptFont.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>

// clang-format off
#define LIGHTGUN_AIMING_BINDINGS \
	{"RelativeLeft", TRANSLATE_NOOP("Pad", "Relative Left"), nullptr, InputBindingInfo::Type::HalfAxis, PadLightgun::PAD_RELATIVE_LEFT, GenericInputBinding::Unknown}, \
	{"RelativeRight", TRANSLATE_NOOP("Pad", "Relative Right"), nullptr, InputBindingInfo::Type::HalfAxis, PadLightgun::PAD_RELATIVE_RIGHT, GenericInputBinding::Unknown}, \
	{"RelativeUp", TRANSLATE_NOOP("Pad", "Relative Up"), nullptr, InputBindingInfo::Type::HalfAxis, PadLightgun::PAD_RELATIVE_UP, GenericInputBinding::Unknown}, \
	{"RelativeDown", TRANSLATE_NOOP("Pad", "Relative Down"), nullptr, InputBindingInfo::Type::HalfAxis, PadLightgun::PAD_RELATIVE_DOWN, GenericInputBinding::Unknown}

static const InputBindingInfo s_guncon_bindings[] = {
	{"Trigger", TRANSLATE_NOOP("Pad", "Trigger"), nullptr, InputBindingInfo::Type::Button, PadLightgun::PAD_TRIGGER, GenericInputBinding::R2},
	{"ShootOffscreen", TRANSLATE_NOOP("Pad", "Shoot Offscreen"), nullptr, InputBindingInfo::Type::Button, PadLightgun::PAD_SHOOT_OFFSCREEN, GenericInputBinding::R1},
	{"A", TRANSLATE_NOOP("Pad", "A (Left Side)"), ICON_PF_BUTTON_A, InputBindingInfo::Type::Button, PadLightgun::PAD_A, GenericInputBinding::Cross},
	{"B", TRANSLATE_NOOP("Pad", "B (Right Side)"), ICON_PF_BUTTON_B, InputBindingInfo::Type::Button, PadLightgun::PAD_B, GenericInputBinding::Circle},
	{"Recalibrate", TRANSLATE_NOOP("Pad", "Calibration Shot"), nullptr, InputBindingInfo::Type::Button, PadLightgun::PAD_RECALIBRATE, GenericInputBinding::Unknown},
	LIGHTGUN_AIMING_BINDINGS,
};

static const InputBindingInfo s_hyper_blaster_bindings[] = {
	{"Trigger", TRANSLATE_NOOP("Pad", "Trigger"), nullptr, InputBindingInfo::Type::Button, PadLightgun::PAD_TRIGGER, GenericInputBinding::R2},
	{"ShootOffscreen", TRANSLATE_NOOP("Pad", "Shoot Offscreen"), nullptr, InputBindingInfo::Type::Button, PadLightgun::PAD_SHOOT_OFFSCREEN, GenericInputBinding::R1},
	{"Start", TRANSLATE_NOOP("Pad", "Start"), ICON_PF_START, InputBindingInfo::Type::Button, PadLightgun::PAD_A, GenericInputBinding::Start},
	{"Special", TRANSLATE_NOOP("Pad", "Special (Rear)"), nullptr, InputBindingInfo::Type::Button, PadLightgun::PAD_B, GenericInputBinding::Circle},
	LIGHTGUN_AIMING_BINDINGS,
};
// clang-format on

static const SettingInfo s_settings[] = {
	{SettingInfo::Type::Path, "CursorPath", TRANSLATE_NOOP("Pad", "Cursor Path"),
		TRANSLATE_NOOP("Pad", "Sets the crosshair image that this lightgun will use. Setting a crosshair image will disable the system cursor."),
		""},
	{SettingInfo::Type::Float, "CursorScale", TRANSLATE_NOOP("Pad", "Cursor Scale"),
		TRANSLATE_NOOP("Pad", "Scales the crosshair image set above."),
		"1", "0.01", "10", "0.01", TRANSLATE_NOOP("Pad", "%.0f%%"), nullptr, nullptr, 100.0f},
	{SettingInfo::Type::String, "CursorColor", TRANSLATE_NOOP("Pad", "Cursor Color"),
		TRANSLATE_NOOP("Pad", "Applies a color to the chosen crosshair images, can be used for multiple players. Specify in HTML/CSS format (e.g. #aabbcc)"),
		"#ffffff"},
};

const Pad::ControllerInfo PadGunCon::ControllerInfo = {Pad::ControllerType::GunCon, "GunCon",
	TRANSLATE_NOOP("Pad", "GunCon (G-Con 45)"), ICON_PF_GUNCON2, s_guncon_bindings, s_settings,
	Pad::VibrationCapabilities::NoVibration};

const Pad::ControllerInfo PadHyperBlaster::ControllerInfo = {Pad::ControllerType::HyperBlaster, "HyperBlaster",
	TRANSLATE_NOOP("Pad", "Hyper Blaster (Justifier)"), ICON_PF_GUNCON2, s_hyper_blaster_bindings, s_settings,
	Pad::VibrationCapabilities::NoVibration};

//////////////////////////////////////////////////////////////////////////
// Common part
//////////////////////////////////////////////////////////////////////////

PadLightgun::PadLightgun(u8 unifiedSlot, size_t ejectTicks, Pad::Mode mode)
	: PadBase(unifiedSlot, ejectTicks)
{
	currentMode = mode;
}

PadLightgun::~PadLightgun()
{
	if (!m_cursor_path.empty())
		ImGuiManager::ClearSoftwareCursor(GetCursorIndex());
}

void PadLightgun::Set(u32 index, float value)
{
	if (index >= LENGTH)
		return;

	rawInputs[index] = static_cast<u8>(std::clamp(value * 255.0f, 0.0f, 255.0f));
	if (index >= PAD_RELATIVE_LEFT)
		UpdateCursorPosition();
}

void PadLightgun::SetRawAnalogs(const std::tuple<u8, u8> left, const std::tuple<u8, u8> right)
{
}

void PadLightgun::SetRawPressureButton(u32 index, const std::tuple<bool, u8> value)
{
	if (index < LENGTH)
		rawInputs[index] = std::get<1>(value);
}

void PadLightgun::SetAxisScale(float deadzone, float scale)
{
}

void PadLightgun::SetDiagonalScaleCorrection(bool enabled)
{
}

float PadLightgun::GetVibrationScale(u32 motor) const
{
	return 0.0f;
}

void PadLightgun::SetVibrationScale(u32 motor, float scale)
{
}

float PadLightgun::GetPressureModifier() const
{
	return 0.0f;
}

void PadLightgun::SetPressureModifier(float mod)
{
}

void PadLightgun::SetButtonDeadzone(float deadzone)
{
}

void PadLightgun::SetAnalogInvertL(bool x, bool y)
{
}

void PadLightgun::SetAnalogInvertR(bool x, bool y)
{
}

float PadLightgun::GetEffectiveInput(u32 index) const
{
	return GetRawInput(index) / 255.0f;
}

u8 PadLightgun::GetRawInput(u32 index) const
{
	return (index < LENGTH) ? rawInputs[index] : 0;
}

std::tuple<u8, u8> PadLightgun::GetRawLeftAnalog() const
{
	return {Pad::ANALOG_NEUTRAL_POSITION, Pad::ANALOG_NEUTRAL_POSITION};
}

std::tuple<u8, u8> PadLightgun::GetRawRightAnalog() const
{
	return {Pad::ANALOG_NEUTRAL_POSITION, Pad::ANALOG_NEUTRAL_POSITION};
}

u8 PadLightgun::GetPressure(u32 index) const
{
	return 0;
}

bool PadLightgun::IsAnalogLightEnabled() const
{
	return false;
}

bool PadLightgun::IsAnalogLocked() const
{
	return false;
}

void PadLightgun::LoadSettings(const SettingsInterface& si, const char* section)
{
	std::string cursor_path = si.GetStringValue(section, "CursorPath");
	const float cursor_scale = si.GetFloatValue(section, "CursorScale", 1.0f);
	const std::string color_string = si.GetStringValue(section, "CursorColor");
	const std::string_view color = color_string;
	const u32 cursor_color =
		StringUtil::FromChars<u32>(color.starts_with('#') ? color.substr(1) : color, 16).value_or(0xFFFFFF);

	const u32 old_index = GetCursorIndex();
	m_has_relative_binds = false;
	for (const char* name : {"RelativeLeft", "RelativeRight", "RelativeUp", "RelativeDown"})
		m_has_relative_binds |= !si.GetStringList(section, name).empty();

	const u32 new_index = GetCursorIndex();
	if (new_index == old_index && cursor_path == m_cursor_path && cursor_scale == m_cursor_scale && cursor_color == m_cursor_color)
		return;

	if (!m_cursor_path.empty() && (cursor_path.empty() || new_index != old_index))
		ImGuiManager::ClearSoftwareCursor(old_index);

	m_cursor_path = std::move(cursor_path);
	m_cursor_scale = cursor_scale;
	m_cursor_color = cursor_color;
	if (!m_cursor_path.empty())
	{
		ImGuiManager::SetSoftwareCursor(new_index, m_cursor_path, m_cursor_scale, m_cursor_color);
		UpdateCursorPosition();
	}
}

u32 PadLightgun::GetCursorIndex() const
{
	return m_has_relative_binds ? (InputManager::FIRST_PAD_SOFTWARE_CURSOR + unifiedSlot) : 0;
}

void PadLightgun::UpdateCursorPosition() const
{
	if (m_cursor_path.empty() || !m_has_relative_binds)
		return;

	const auto [x, y] = GetPointerPosition();
	ImGuiManager::SetSoftwareCursorPosition(GetCursorIndex(), x, y);
}

std::pair<float, float> PadLightgun::GetPointerPosition() const
{
	if (!m_has_relative_binds)
		return InputManager::GetPointerAbsolutePosition(0);

	const auto axis = [this](Inputs negative, Inputs positive) {
		return (static_cast<float>(rawInputs[positive] - rawInputs[negative]) / 255.0f + 1.0f) * 0.5f;
	};
	return {axis(PAD_RELATIVE_LEFT, PAD_RELATIVE_RIGHT) * ImGuiManager::GetWindowWidth(),
		axis(PAD_RELATIVE_UP, PAD_RELATIVE_DOWN) * ImGuiManager::GetWindowHeight()};
}

std::optional<PadLightgun::BeamPosition> PadLightgun::GetBeamPosition() const
{
	if (IsPressed(PAD_SHOOT_OFFSCREEN))
		return std::nullopt;

	const auto [window_x, window_y] = GetPointerPosition();
	float x, y;
	GSTranslateWindowToDisplayCoordinates(window_x, window_y, &x, &y);
	if (x < 0.0f || y < 0.0f)
		return std::nullopt;

	// The picture in the window starts at the offset of the display circuits and is cut at the size of a TV screen.
	// This has to match GSPCRTCRegs in GSState.cpp.
	const bool pal = (gsVideoMode == GS_VideoMode::PAL || gsVideoMode == GS_VideoMode::DVD_PAL);
	const bool overscan = EmuConfig.GS.PCRTCOverscan;
	const bool interlaced = reinterpret_cast<const GSRegSMODE2*>(PS2GS_BASE(GS_SMODE2))->INT;
	const int fields = interlaced ? 2 : 1;
	const int screen_x = (overscan ? 498 : 642) + (pal ? 34 : 0);
	const int screen_y = (pal ? (overscan ? 21 : 36) : (overscan ? 17 : 25)) * fields;
	const int screen_width = (overscan ? 711 : 640) * 4;
	const int screen_height = (pal ? (overscan ? 288 : 256) : (overscan ? 240 : 224)) * fields;

	int left = screen_x;
	int top = screen_y;
	int width = screen_width;
	int height = screen_height;
	if (!EmuConfig.GS.PCRTCOffsets)
	{
		const GSRegPMODE* const pmode = reinterpret_cast<const GSRegPMODE*>(PS2GS_BASE(GS_PMODE));
		const GSRegDISPLAY* const displays[] = {
			reinterpret_cast<const GSRegDISPLAY*>(PS2GS_BASE(GS_DISPLAY1)),
			reinterpret_cast<const GSRegDISPLAY*>(PS2GS_BASE(GS_DISPLAY2)),
		};
		// Games leave circuits enabled which they don't use, with an empty area.
		const bool enabled[] = {
			pmode->EN1 && displays[0]->DW != 0 && displays[0]->DH != 0,
			pmode->EN2 && displays[1]->DW != 0 && displays[1]->DH != 0,
		};
		if (!enabled[0] && !enabled[1])
			return std::nullopt;

		int right = 0, bottom = 0;
		left = top = INT_MAX;
		for (int i = 0; i < 2; i++)
		{
			if (!enabled[i])
				continue;

			left = std::min(left, static_cast<int>(displays[i]->DX));
			top = std::min(top, static_cast<int>(displays[i]->DY));
			right = std::max(right, static_cast<int>(displays[i]->DX + displays[i]->DW) + 1);
			bottom = std::max(bottom, static_cast<int>(displays[i]->DY + displays[i]->DH) + 1);
		}
		width = std::min(right - left, screen_width);
		height = std::min(bottom - top, screen_height);

		// Pictures which start above the screen are cut there.
		if (top <= screen_y + 4)
			top = screen_y;
	}

	// The crop settings are in pixels of the picture.
	const auto& crop = EmuConfig.GS.Crop;
	const float crop_x = static_cast<float>((crop[0] + crop[2]) * 4);
	const float crop_y = static_cast<float>(crop[1] + crop[3]);
	return BeamPosition{
		static_cast<float>(left + crop[0] * 4) + x * (static_cast<float>(width) - crop_x),
		(static_cast<float>(top + crop[1]) + y * (static_cast<float>(height) - crop_y)) / static_cast<float>(fields),
	};
}

u8 PadLightgun::SendCommandByte(u8 commandByte)
{
	const u32 position = static_cast<u32>(commandBytesReceived++);
	if (position == 0)
		return 0x00;

	if (position == 1)
	{
		// The guns only know the poll command, there is no configuration mode.
		currentCommand = static_cast<Pad::Command>(commandByte);
		if (currentCommand != Pad::Command::POLL)
			g_Sio0.SetAcknowledge(false);
		return static_cast<u8>(currentMode);
	}

	if (currentCommand != Pad::Command::POLL)
		return 0xff;

	if (position == 2)
		return 0x5a;

	const u32 index = position - 3;
	const u32 size = GetPollSize();
	if (index + 1 >= size)
		g_Sio0.SetAcknowledge(false);
	return (index < size) ? Poll(index, commandByte) : 0xff;
}

bool PadLightgun::IsCommandRejected() const
{
	return (currentCommand != Pad::Command::POLL);
}

//////////////////////////////////////////////////////////////////////////
// GunCon
//////////////////////////////////////////////////////////////////////////

// Sent instead of a position if the gun didn't see the beam.
static constexpr u16 GUNCON_NO_LIGHT_X = 0x01;
static constexpr u16 GUNCON_NO_LIGHT_Y = 0x0a;

// Games calibrate with a black picture after the shot and wait until the gun loses the light. The calibration shot
// does that at a fixed time (in frames), because we don't know what the gun sees.
static constexpr u32 GUNCON_CALIBRATION_DARK = 6;
static constexpr u32 GUNCON_CALIBRATION_END = 18;

PadGunCon::PadGunCon(u8 unifiedSlot, size_t ejectTicks)
	: PadLightgun(unifiedSlot, ejectTicks, Pad::Mode::PS1_NAMCO_LIGHTGUN)
{
}

PadGunCon::~PadGunCon() = default;

Pad::ControllerType PadGunCon::GetType() const
{
	return Pad::ControllerType::GunCon;
}

const Pad::ControllerInfo& PadGunCon::GetInfo() const
{
	return ControllerInfo;
}

u32 PadGunCon::GetButtons() const
{
	u32 buttons = 0xffff;
	if (IsPressed(PAD_A))
		buttons &= ~(1u << 3);
	if (IsPressed(PAD_TRIGGER) || IsPressed(PAD_SHOOT_OFFSCREEN) || m_calibration_frame != 0)
		buttons &= ~(1u << 13);
	if (IsPressed(PAD_B))
		buttons &= ~(1u << 14);
	return buttons;
}

u32 PadGunCon::GetPollSize() const
{
	return 6;
}

u8 PadGunCon::Poll(u32 index, u8 commandByte)
{
	if (index == 0)
	{
		if (m_calibration_frame == 0)
			m_calibration_frame = IsPressed(PAD_RECALIBRATE) ? 1 : 0;
		else if (m_last_frame != g_FrameCount)
			m_calibration_frame = (m_calibration_frame < GUNCON_CALIBRATION_END) ? (m_calibration_frame + 1) : 0;
		m_last_frame = g_FrameCount;

		// The gun measures the horizontal position with a clock of 8 MHz.
		const bool dark = (m_calibration_frame > GUNCON_CALIBRATION_DARK);
		const std::optional<BeamPosition> beam = dark ? std::nullopt : GetBeamPosition();
		m_position_x = beam ? static_cast<u16>(std::lround(beam->clock * (8.0f / 54.0f))) : GUNCON_NO_LIGHT_X;
		m_position_y = beam ? static_cast<u16>(beam->line) : GUNCON_NO_LIGHT_Y;
	}

	const u16 data[] = {static_cast<u16>(GetButtons()), m_position_x, m_position_y};
	return static_cast<u8>(data[index / 2] >> ((index & 1) * 8));
}

bool PadGunCon::Freeze(StateWrapper& sw)
{
	if (!PadBase::Freeze(sw) || !sw.DoMarker("PadGunCon"))
		return false;

	sw.Do(&m_position_x);
	sw.Do(&m_position_y);
	sw.Do(&m_calibration_frame);
	return !sw.HasError();
}

//////////////////////////////////////////////////////////////////////////
// Hyper Blaster
//////////////////////////////////////////////////////////////////////////

// The spot the gun sees is several scanlines high. Sony's PADMAN takes the fourth of them, older games use other ones.
static constexpr u32 LIGHT_LINES = 8;
static constexpr u32 LIGHT_CENTER = 3;

// Light signals of the two ports. They copy the timers 0 and 1 to a hold register, if its hold mode is enabled.
static constexpr u32 HW_TIMER_HOLD = 0x1f8014b0;
static constexpr u32 HW_TIMER_HOLD_MODE = 0x1f8014c0;
static constexpr u32 IRQ_PS1_LIGHTGUN = 10;
static constexpr u32 IRQ_TIMER_HOLD = 18;

// The guns which see the beam in this field, one for each port.
static std::array<PadHyperBlaster*, 2> s_visible_guns = {};
static u32 s_line = 0;

PadHyperBlaster::PadHyperBlaster(u8 unifiedSlot, size_t ejectTicks)
	: PadLightgun(unifiedSlot, ejectTicks, Pad::Mode::PS1_KONAMI_LIGHTGUN)
{
}

PadHyperBlaster::~PadHyperBlaster()
{
	std::replace(s_visible_guns.begin(), s_visible_guns.end(), this, static_cast<PadHyperBlaster*>(nullptr));
}

Pad::ControllerType PadHyperBlaster::GetType() const
{
	return Pad::ControllerType::HyperBlaster;
}

const Pad::ControllerInfo& PadHyperBlaster::GetInfo() const
{
	return ControllerInfo;
}

u32 PadHyperBlaster::GetButtons() const
{
	u32 buttons = 0xffff;
	if (IsPressed(PAD_A))
		buttons &= ~(1u << 3);
	if (IsPressed(PAD_B))
		buttons &= ~(1u << 14);
	if (IsPressed(PAD_TRIGGER) || IsPressed(PAD_SHOOT_OFFSCREEN))
		buttons &= ~(1u << 15);
	return buttons;
}

u32 PadHyperBlaster::GetPollSize() const
{
	return 2;
}

u8 PadHyperBlaster::Poll(u32 index, u8 commandByte)
{
	// PS1 games switch the light signal on and off, because all ports share one interrupt.
	if (index == 0)
		m_light_enabled = (commandByte & 0x10) != 0;

	return static_cast<u8>(GetButtons() >> (index * 8));
}

void PadHyperBlaster::VBlankEnd()
{
	s_line = 0;
	for (u8 port = 0; port < s_visible_guns.size(); port++)
	{
		PadBase* const pad = Pad::GetPad(port, 0);
		const bool connected = (pad && pad->GetType() == Pad::ControllerType::HyperBlaster && !pad->ejectTicks);
		PadHyperBlaster* const gun = connected ? static_cast<PadHyperBlaster*>(pad) : nullptr;
		s_visible_guns[port] = (gun && gun->FindLight()) ? gun : nullptr;
	}
}

void PadHyperBlaster::HBlankStart()
{
	for (u32 port = 0; port < s_visible_guns.size(); port++)
	{
		const PadHyperBlaster* const gun = s_visible_guns[port];
		if (gun && s_line >= gun->m_first_line && s_line < gun->m_first_line + LIGHT_LINES)
			gun->SignalLight(port);
	}
	s_line++;
}

bool PadHyperBlaster::FindLight()
{
	const std::optional<BeamPosition> beam = GetBeamPosition();
	if (!beam)
		return false;

	// The timers restart at the end of the blanking, but the beam position is relative to the sync pulses.
	// The pixels match the default calibration of Police 24/7 and include the delay of the gun, the lines are the standard
	// timings of the video signals. Needs proper testing with a real console.
	const bool pal = (gsVideoMode == GS_VideoMode::PAL || gsVideoMode == GS_VideoMode::DVD_PAL);
	const float blank_pixels = 100.0f;
	const float blank_lines = pal ? 22.0f : 19.0f;
	m_first_line = static_cast<u32>(std::max(beam->line - blank_lines - static_cast<float>(LIGHT_CENTER), 0.0f));
	m_pixel = static_cast<u16>(std::max(beam->clock / 4.0f - blank_pixels, 0.0f));
	return true;
}

void PadHyperBlaster::SignalLight(u32 port) const
{
	if (psxHu32(HW_ICFG) & (1 << 3))
	{
		// PS1 mode: the game reads the timers in the interrupt handler. Not tested with a game.
		if (m_light_enabled)
			iopIntcIrq(IRQ_PS1_LIGHTGUN);
		return;
	}

	if (((psxHu32(HW_TIMER_HOLD_MODE) >> (port * 4)) & 0xf) == 0)
		return;

	// This runs at the end of the scanline, so the pixel counter has to be replaced by the position of the beam.
	const u32 pixel = psxCounters[0].mode.extSignal ? m_pixel : psxRcntRcount16(0);
	psxHu32(HW_TIMER_HOLD + port * 4) = (static_cast<u32>(psxRcntRcount16(1)) << 16) | pixel;
	iopIntcIrq(IRQ_TIMER_HOLD + port);
}

bool PadHyperBlaster::Freeze(StateWrapper& sw)
{
	if (!PadBase::Freeze(sw) || !sw.DoMarker("PadHyperBlaster"))
		return false;

	sw.Do(&m_light_enabled);
	return !sw.HasError();
}
