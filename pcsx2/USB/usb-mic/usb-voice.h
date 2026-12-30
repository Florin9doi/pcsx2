// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "USB/deviceproxy.h"
#include "USB/qemu-usb/desc.h"

#include <string>
#include <vector>

namespace usb_mic
{
	enum VoiceControlID
	{
		CID_VOICE_ONES, // 10 buttons
		CID_VOICE_TENS = 10, // 10 buttons
		CID_VOICE_PREVIOUS = 20,
		CID_VOICE_NEXT,
		CID_VOICE_SAY,
		CID_VOICE_QUICK,
		CID_VOICE_COUNT = CID_VOICE_QUICK + 17,
	};

	struct VoiceState
	{
		USBDevice dev{};
		USBDesc desc{};
		USBDescDevice desc_dev{};

		struct Word
		{
			std::string japanese;
			std::string english;
			bool enabled;
		};

		u32 port = 0;
		bool show_words = true;

		std::vector<Word> words;
		bool recognizing = false;
		u32 said_word = 0;
		u32 said_frame = 0;

#pragma pack(push, 1)
		enum State : u16
		{
			STATE_RESULT = 0, // the game reads it only if it has seen STATE_EVALUATING
			STATE_SPEECH = 1,
			STATE_WAITING = 3,
			STATE_EVALUATING = 5,
		};

		struct
		{
			u16 state : 3;
			u16 : 3;
			u16 busy : 1;
			u16 : 1;
			u16 error : 8;

			u16 error_info;
		} status = {};

		// Big endian
		struct
		{
			u16 unknown1[2];
			u16 candidates_count;
			u16 volume; // the games accept 200 to 4500
			u16 unknown2[2];
			struct
			{
				u16 word;
				u16 distance; // 0 is a perfect match, the limit depends on the word
			} candidates[5];
		} result = {};
#pragma pack(pop)

		static_assert(sizeof(status) == 4);
		static_assert(sizeof(result) == 32);

		// Only for the selection with the buttons
		u32 selected = 0;
		s32 tens = -1;
		s32 ones = -1;
		u64 buttons = 0;
		std::string quick_words[17];
	};

	class VoiceDevice final : public DeviceProxy
	{
	public:
		const char* Name() const override;
		const char* TypeName() const override;
		const char* IconName() const override;
		float GetBindingValue(const USBDevice* dev, u32 bind_index) const override;
		void SetBindingValue(USBDevice* dev, u32 bind_index, float value) const override;
		bool Freeze(USBDevice* dev, StateWrapper& sw) const override;
		void UpdateSettings(USBDevice* dev, SettingsInterface& si) const override;
		std::span<const InputBindingInfo> Bindings(u32 subtype) const override;
		std::span<const SettingInfo> Settings(u32 subtype) const override;
		USBDevice* CreateDevice(SettingsInterface& si, u32 port, u32 subtype) const override;
	};
} // namespace usb_mic
