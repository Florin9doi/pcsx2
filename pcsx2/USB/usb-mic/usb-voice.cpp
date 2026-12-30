// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "Common.h"
#include "Counters.h"
#include "Host.h"
#include "IconsPromptFont.h"
#include "StateWrapper.h"
#include "USB/USB.h"
#include "USB/qemu-usb/USBinternal.h"
#include "USB/usb-mic/usb-voice-words.h"
#include "USB/usb-mic/usb-voice.h"
#include "common/ByteSwap.h"
#include "common/Console.h"
#include "common/StringUtil.h"
#include "fmt/format.h"

// Taito Voice Recognition controller. The microphone recognizes the words itself: the game sends it a list of words, enables the ones
// which can be said in the current menu, and gets the number of the word back. Here every
// quick word button says one word, the other buttons choose from the whole list.

namespace usb_mic
{
	static const USBDescStrings desc_strings = {
		"",
		"TAITO",
		"TAITO Voice-R System"};

	static const uint8_t dev_descriptor[] = {
		0x12,        // bLength
		0x01,        // bDescriptorType (Device)
		0x10, 0x01,  // bcdUSB 1.10
		0xff,        // bDeviceClass
		0x00,        // bDeviceSubClass
		0x00,        // bDeviceProtocol
		0x08,        // bMaxPacketSize0 8
		0xe4, 0x0a,  // idVendor 0x0ae4
		0x01, 0x00,  // idProduct 0x0001
		0x00, 0x01,  // bcdDevice 1.00
		0x01,        // iManufacturer (String Index)
		0x02,        // iProduct (String Index)
		0x00,        // iSerialNumber (String Index)
		0x01,        // bNumConfigurations 1
	};

	static const uint8_t config_descriptor[] = {
		0x09,        // bLength
		0x02,        // bDescriptorType (Configuration)
		0x19, 0x00,  // wTotalLength 25
		0x01,        // bNumInterfaces 1
		0x01,        // bConfigurationValue
		0x00,        // iConfiguration (String Index)
		0x80,        // bmAttributes
		0x32,        // bMaxPower 100mA

		0x09,        // bLength
		0x04,        // bDescriptorType (Interface)
		0x00,        // bInterfaceNumber 0
		0x00,        // bAlternateSetting
		0x01,        // bNumEndpoints 1
		0xFF,        // bInterfaceClass
		0x00,        // bInterfaceSubClass
		0x00,        // bInterfaceProtocol
		0x00,        // iInterface (String Index)

		0x07,        // bLength
		0x05,        // bDescriptorType (Endpoint)
		0x81,        // bEndpointAddress (IN/D2H)
		0x03,        // bmAttributes (Interrupt)
		0x08, 0x00,  // wMaxPacketSize 8
		0x0A,        // bInterval 10 (unit depends on device speed)
	};

	enum VoiceRequest
	{
		REQ_RESET = VendorDeviceOutRequest | 0x01,
		REQ_WORD_COUNT = VendorDeviceOutRequest | 0x02,
		REQ_ADD_WORD = VendorDeviceOutRequest | 0x03,
		REQ_SET_MASK = VendorDeviceOutRequest | 0x04,
		REQ_START = VendorDeviceOutRequest | 0x05,
		REQ_GET_RESULT = VendorDeviceRequest | 0x06,
		REQ_STOP = VendorDeviceOutRequest | 0x07,
		REQ_GET_STATUS = VendorDeviceRequest | 0x0f,
	};

	static constexpr u32 STATE_FRAMES = 3; // how long the games have to see a state
	static constexpr u16 VOLUME = 0x0555;
	static constexpr u16 DISTANCE = 100;
	static constexpr u16 NO_WORD = 0x7fff;
	static constexpr u32 MAX_WORDS = 1024;
	static constexpr u32 LINES_SHOWN = 9;

	// Greatest Striker / Mahjong Sengen
	static constexpr const char* s_quick_word_defaults[] = {
		"しゅーと,ろん", // shoot / ron
		"ぱす,つも,つもる", // pass / tsumo, draw
		"するーぱす,りーち", // through pass / riichi
		"ろんぐぱす,ぽん", // long pass / pon
		"せんたりんぐ,ちー", // centering / chi
		"わんつー,かん", // one-two / kan
		"すらいでぃんぐ,すてる", // sliding / discard
		"くりあ,まて", // clear / wait
		"ろんぐしゅーと", // long shot
		"るーぷしゅーと", // loop shoot
		"ぎゃくさいど", // reverse side
		"ぞーんぷれす,ぷれす", // press
		"おしあげ", // push up
		"きーぱーでろ", // keeper out
		"けってい,はい", // OK
		"もどる,きゃんせる,いいえ", // back
		"すたーと", // start
	};

	static constexpr const char* s_quick_word_description =
		TRANSLATE_NOOP("USB", "Words said by the button, in Japanese or as in the translated list. Of several words separated by commas, the first one the game accepts now is said.");

	static VoiceState::Word ParseWord(const u8* data, int length)
	{
		// Shift-JIS between two pairs of zeros
		std::string sjis;
		for (int i = 2; i < length && data[i] != 0; i++)
			sjis.push_back(static_cast<char>(data[i]));

		VoiceState::Word word = {ShiftJIS_ConvertString(sjis.c_str()), {}, true};
		for (const VoiceWordTranslation& it : s_voice_translations)
		{
			if (word.japanese == it.japanese)
			{
				word.english = it.english;
				break;
			}
		}
		return word;
	}

	static std::string GetWordText(const VoiceState::Word& word)
	{
		return word.english.empty() ? word.japanese : fmt::format("{} ({})", word.japanese, word.english);
	}

	static void ShowWords(VoiceState* s)
	{
		std::string key = fmt::format("usb_voice_{}", s->port);
		std::vector<u32> enabled;
		u32 pos = 0;
		for (u32 i = 0; i < s->words.size(); i++)
		{
			if (!s->words[i].enabled)
				continue;
			if (i <= s->selected)
				pos = static_cast<u32>(enabled.size());
			enabled.push_back(i);
		}

		if (enabled.empty())
		{
			s->selected = 0;
			Host::RemoveKeyedOSDMessage(std::move(key));
			return;
		}

		s->selected = enabled[pos];
		if (!s->show_words)
			return;

		const u32 count = static_cast<u32>(enabled.size());
		const u32 first = std::min(pos - std::min(pos, LINES_SHOWN / 2), count - std::min(count, LINES_SHOWN));
		std::string text = fmt::format(TRANSLATE_FS("USB", "Voice recognition: word {} of {}"), pos + 1, count);
		for (u32 i = first; i < std::min(first + LINES_SHOWN, count); i++)
			text += fmt::format("\n{} {:02}  {}", (i == pos) ? '>' : ' ', enabled[i], GetWordText(s->words[enabled[i]]));
		Host::AddKeyedOSDMessage(std::move(key), std::move(text), Host::OSD_INFO_DURATION);
	}

	static void MoveSelection(VoiceState* s, int step)
	{
		const int count = static_cast<int>(s->words.size());
		int index = static_cast<int>(s->selected);
		for (int i = 0; i < count; i++)
		{
			index = (index + step + count) % count;
			if (s->words[index].enabled)
			{
				s->selected = index;
				break;
			}
		}
		ShowWords(s);
	}

	static void SayWord(VoiceState* s, u32 index)
	{
		if (!s->recognizing || s->status.state != VoiceState::STATE_WAITING || index >= s->words.size() || !s->words[index].enabled)
		{
			DevCon.WriteLn("Voice recognition: word %u can't be said now", index);
			return;
		}

		DevCon.WriteLn("Voice recognition: said %u %s", index, GetWordText(s->words[index]).c_str());
		s->selected = index;
		s->said_word = index;
		s->said_frame = g_FrameCount;
		s->status.state = VoiceState::STATE_SPEECH;
		if (s->show_words)
			Host::AddKeyedOSDMessage(fmt::format("usb_voice_{}", s->port), GetWordText(s->words[index]), Host::OSD_QUICK_DURATION);
	}

	// Says the first of the words (separated by commas, Japanese or English) which the game accepts now.
	static void SayQuickWord(VoiceState* s, const std::string& list)
	{
		for (const std::string_view text : StringUtil::SplitString(list, ',', true))
		{
			const std::string_view name = StringUtil::StripWhitespace(text);
			for (u32 i = 0; i < s->words.size(); i++)
			{
				const VoiceState::Word& word = s->words[i];
				if (word.enabled && (name == word.japanese || StringUtil::compareNoCase(name, word.english)))
				{
					SayWord(s, i);
					return;
				}
			}
		}
	}

	static void UpdateState(VoiceState* s)
	{
		const u32 frames = g_FrameCount - s->said_frame;
		if (s->status.state == VoiceState::STATE_SPEECH && frames >= STATE_FRAMES)
			s->status.state = VoiceState::STATE_EVALUATING;
		else if (s->status.state == VoiceState::STATE_EVALUATING && frames >= STATE_FRAMES * 2)
			s->status.state = VoiceState::STATE_RESULT;
	}

	static void voice_handle_control(USBDevice* dev, USBPacket* p,
		int request, int value, int index, int length, uint8_t* data)
	{
		VoiceState* s = USB_CONTAINER_OF(dev, VoiceState, dev);

		switch (request)
		{
			case REQ_RESET:
				s->recognizing = false;
				s->status = {};
				break;
			case REQ_WORD_COUNT:
				DevCon.WriteLn("Voice recognition: %d words", value);
				s->words.clear();
				s->selected = 0;
				break;
			case REQ_ADD_WORD:
				if (s->words.size() < MAX_WORDS)
				{
					s->words.push_back(ParseWord(data, length));
					DevCon.WriteLn("Voice recognition: word %zu %s", s->words.size() - 1, GetWordText(s->words.back()).c_str());
				}
				break;
			case REQ_SET_MASK:
				// A set bit disables the word, the bytes of each halfword are swapped.
				for (u32 i = 0; i < s->words.size(); i++)
				{
					const int byte = static_cast<int>((i / 8) ^ 1);
					s->words[i].enabled = byte < length && !((data[byte] >> (i % 8)) & 1);
				}
				break;
			case REQ_START:
				DevCon.WriteLn("Voice recognition: start");
				s->recognizing = true;
				s->status.state = VoiceState::STATE_WAITING;
				break;
			case REQ_STOP:
				DevCon.WriteLn("Voice recognition: stop");
				s->recognizing = false;
				s->status = {};
				Host::RemoveKeyedOSDMessage(fmt::format("usb_voice_{}", s->port));
				break;
			case REQ_GET_RESULT:
				s->result = {};
				s->result.candidates_count = ByteSwap<u16>(1);
				s->result.volume = ByteSwap(VOLUME);
				for (auto& candidate : s->result.candidates)
					candidate = {ByteSwap(NO_WORD), 0xffff};
				s->result.candidates[0].word = ByteSwap(static_cast<u16>(s->said_word));
				s->result.candidates[0].distance = ByteSwap(DISTANCE);
				p->actual_length = std::min<int>(sizeof(s->result), length);
				std::memcpy(data, &s->result, p->actual_length);
				break;
			case REQ_GET_STATUS:
				p->actual_length = std::min<int>(sizeof(s->status), length);
				std::memcpy(data, &s->status, p->actual_length);
				break;
			default:
				if (usb_desc_handle_control(dev, p, request, value, index, length, data) < 0)
					p->status = USB_RET_STALL;
				break;
		}
	}

	static void voice_handle_data(USBDevice* dev, USBPacket* p)
	{
		VoiceState* s = USB_CONTAINER_OF(dev, VoiceState, dev);

		if (p->pid != USB_TOKEN_IN || p->ep->nr != 1)
		{
			p->status = USB_RET_STALL;
			return;
		}

		UpdateState(s);
		usb_packet_copy(p, &s->status, std::min<size_t>(sizeof(s->status), p->buffer_size));
	}

	static void voice_unrealize(USBDevice* dev)
	{
		VoiceState* s = USB_CONTAINER_OF(dev, VoiceState, dev);
		delete s;
	}

	const char* VoiceDevice::Name() const
	{
		return TRANSLATE_NOOP("USB", "Voice Recognition (Taito)");
	}

	const char* VoiceDevice::TypeName() const
	{
		return "VoiceRecognition";
	}

	const char* VoiceDevice::IconName() const
	{
		return ICON_PF_SINGSTAR_MIC;
	}

	USBDevice* VoiceDevice::CreateDevice(SettingsInterface& si, u32 port, u32 subtype) const
	{
		VoiceState* s = new VoiceState();
		s->port = port;

		s->desc.full = &s->desc_dev;
		s->desc.str = desc_strings;

		if (usb_desc_parse_dev(dev_descriptor, sizeof(dev_descriptor), s->desc, s->desc_dev) < 0)
			goto fail;
		if (usb_desc_parse_config(config_descriptor, sizeof(config_descriptor), s->desc_dev) < 0)
			goto fail;

		s->dev.speed = USB_SPEED_FULL;
		s->dev.klass.handle_attach = usb_desc_attach;
		s->dev.klass.handle_reset = nullptr;
		s->dev.klass.handle_control = voice_handle_control;
		s->dev.klass.handle_data = voice_handle_data;
		s->dev.klass.unrealize = voice_unrealize;
		s->dev.klass.usb_desc = &s->desc;
		s->dev.klass.product_desc = nullptr;

		usb_desc_init(&s->dev);
		usb_ep_init(&s->dev);

		UpdateSettings(&s->dev, si);

		return &s->dev;

	fail:
		voice_unrealize(&s->dev);
		return nullptr;
	}

	bool VoiceDevice::Freeze(USBDevice* dev, StateWrapper& sw) const
	{
		VoiceState* s = USB_CONTAINER_OF(dev, VoiceState, dev);

		if (!sw.DoMarker("VoiceDevice"))
			return false;

		u32 count = static_cast<u32>(s->words.size());
		sw.Do(&count);
		if (sw.HasError() || count > MAX_WORDS)
			return false;

		s->words.resize(count);
		for (VoiceState::Word& word : s->words)
		{
			sw.Do(&word.japanese);
			sw.Do(&word.english);
			sw.Do(&word.enabled);
		}
		sw.Do(&s->recognizing);
		sw.Do(&s->said_word);
		sw.Do(&s->said_frame);
		sw.DoPOD(&s->status);
		sw.Do(&s->selected);
		return !sw.HasError();
	}

	void VoiceDevice::UpdateSettings(USBDevice* dev, SettingsInterface& si) const
	{
		VoiceState* s = USB_CONTAINER_OF(dev, VoiceState, dev);
		s->show_words = USB::GetConfigBool(si, s->port, TypeName(), "show_words", true);
		for (u32 i = 0; i < std::size(s->quick_words); i++)
			s->quick_words[i] = USB::GetConfigString(si, s->port, TypeName(), fmt::format("quick_word{}", i + 1).c_str(), s_quick_word_defaults[i]);
	}

	float VoiceDevice::GetBindingValue(const USBDevice* dev, u32 bind_index) const
	{
		const VoiceState* s = USB_CONTAINER_OF(dev, const VoiceState, dev);
		return (bind_index < CID_VOICE_COUNT && ((s->buttons >> bind_index) & 1)) ? 1.0f : 0.0f;
	}

	void VoiceDevice::SetBindingValue(USBDevice* dev, u32 bind_index, float value) const
	{
		VoiceState* s = USB_CONTAINER_OF(dev, VoiceState, dev);
		if (bind_index >= CID_VOICE_COUNT)
			return;

		const u64 mask = 1ull << bind_index;
		const bool pressed = (value >= 0.5f);
		const bool was_pressed = (s->buttons & mask) != 0;
		s->buttons = pressed ? (s->buttons | mask) : (s->buttons & ~mask);
		if (pressed == was_pressed)
			return;

		if (bind_index >= CID_VOICE_PREVIOUS)
		{
			if (!pressed || !s->recognizing)
				return;
			if (bind_index >= CID_VOICE_QUICK)
				SayQuickWord(s, s->quick_words[bind_index - CID_VOICE_QUICK]);
			else if (bind_index == CID_VOICE_SAY)
				SayWord(s, s->selected);
			else
				MoveSelection(s, (bind_index == CID_VOICE_NEXT) ? 1 : -1);
			return;
		}

		// A word is said when one button of each group is held.
		s32& digit = (bind_index >= CID_VOICE_TENS) ? s->tens : s->ones;
		const s32 number = static_cast<s32>(bind_index % 10);
		if (pressed)
		{
			digit = number;
			if (s->tens >= 0 && s->ones >= 0)
				SayWord(s, s->tens * 10 + s->ones);
		}
		else if (digit == number)
		{
			digit = -1;
		}
	}

	std::span<const InputBindingInfo> VoiceDevice::Bindings(u32 subtype) const
	{
		static constexpr const InputBindingInfo bindings[] = {
			{"QuickWord1", TRANSLATE_NOOP("USB", "Quick Word 1"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_QUICK + 0, GenericInputBinding::Unknown},
			{"QuickWord2", TRANSLATE_NOOP("USB", "Quick Word 2"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_QUICK + 1, GenericInputBinding::Unknown},
			{"QuickWord3", TRANSLATE_NOOP("USB", "Quick Word 3"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_QUICK + 2, GenericInputBinding::Unknown},
			{"QuickWord4", TRANSLATE_NOOP("USB", "Quick Word 4"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_QUICK + 3, GenericInputBinding::Unknown},
			{"QuickWord5", TRANSLATE_NOOP("USB", "Quick Word 5"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_QUICK + 4, GenericInputBinding::Unknown},
			{"QuickWord6", TRANSLATE_NOOP("USB", "Quick Word 6"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_QUICK + 5, GenericInputBinding::Unknown},
			{"QuickWord7", TRANSLATE_NOOP("USB", "Quick Word 7"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_QUICK + 6, GenericInputBinding::Unknown},
			{"QuickWord8", TRANSLATE_NOOP("USB", "Quick Word 8"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_QUICK + 7, GenericInputBinding::Unknown},
			{"QuickWord9", TRANSLATE_NOOP("USB", "Quick Word 9"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_QUICK + 8, GenericInputBinding::Unknown},
			{"QuickWord10", TRANSLATE_NOOP("USB", "Quick Word 10"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_QUICK + 9, GenericInputBinding::Unknown},
			{"QuickWord11", TRANSLATE_NOOP("USB", "Quick Word 11"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_QUICK + 10, GenericInputBinding::Unknown},
			{"QuickWord12", TRANSLATE_NOOP("USB", "Quick Word 12"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_QUICK + 11, GenericInputBinding::Unknown},
			{"QuickWord13", TRANSLATE_NOOP("USB", "Quick Word 13"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_QUICK + 12, GenericInputBinding::Unknown},
			{"QuickWord14", TRANSLATE_NOOP("USB", "Quick Word 14"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_QUICK + 13, GenericInputBinding::Unknown},
			{"QuickWord15", TRANSLATE_NOOP("USB", "Quick Word 15"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_QUICK + 14, GenericInputBinding::Unknown},
			{"QuickWord16", TRANSLATE_NOOP("USB", "Quick Word 16"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_QUICK + 15, GenericInputBinding::Unknown},
			{"QuickWord17", TRANSLATE_NOOP("USB", "Quick Word 17"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_QUICK + 16, GenericInputBinding::Unknown},
			{"PreviousWord", TRANSLATE_NOOP("USB", "Previous Word"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_PREVIOUS, GenericInputBinding::DPadUp},
			{"NextWord", TRANSLATE_NOOP("USB", "Next Word"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_NEXT, GenericInputBinding::DPadDown},
			{"SayWord", TRANSLATE_NOOP("USB", "Say Word"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_SAY, GenericInputBinding::R3},
			{"Word0x", TRANSLATE_NOOP("USB", "Word 0x"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_TENS + 0, GenericInputBinding::Unknown},
			{"Word1x", TRANSLATE_NOOP("USB", "Word 1x"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_TENS + 1, GenericInputBinding::Unknown},
			{"Word2x", TRANSLATE_NOOP("USB", "Word 2x"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_TENS + 2, GenericInputBinding::Unknown},
			{"Word3x", TRANSLATE_NOOP("USB", "Word 3x"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_TENS + 3, GenericInputBinding::Unknown},
			{"Word4x", TRANSLATE_NOOP("USB", "Word 4x"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_TENS + 4, GenericInputBinding::Unknown},
			{"Word5x", TRANSLATE_NOOP("USB", "Word 5x"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_TENS + 5, GenericInputBinding::Unknown},
			{"Word6x", TRANSLATE_NOOP("USB", "Word 6x"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_TENS + 6, GenericInputBinding::Unknown},
			{"Word7x", TRANSLATE_NOOP("USB", "Word 7x"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_TENS + 7, GenericInputBinding::Unknown},
			{"Word8x", TRANSLATE_NOOP("USB", "Word 8x"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_TENS + 8, GenericInputBinding::Unknown},
			{"Word9x", TRANSLATE_NOOP("USB", "Word 9x"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_TENS + 9, GenericInputBinding::Unknown},
			{"Wordx0", TRANSLATE_NOOP("USB", "Word x0"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_ONES + 0, GenericInputBinding::Unknown},
			{"Wordx1", TRANSLATE_NOOP("USB", "Word x1"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_ONES + 1, GenericInputBinding::Unknown},
			{"Wordx2", TRANSLATE_NOOP("USB", "Word x2"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_ONES + 2, GenericInputBinding::Unknown},
			{"Wordx3", TRANSLATE_NOOP("USB", "Word x3"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_ONES + 3, GenericInputBinding::Unknown},
			{"Wordx4", TRANSLATE_NOOP("USB", "Word x4"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_ONES + 4, GenericInputBinding::Unknown},
			{"Wordx5", TRANSLATE_NOOP("USB", "Word x5"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_ONES + 5, GenericInputBinding::Unknown},
			{"Wordx6", TRANSLATE_NOOP("USB", "Word x6"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_ONES + 6, GenericInputBinding::Unknown},
			{"Wordx7", TRANSLATE_NOOP("USB", "Word x7"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_ONES + 7, GenericInputBinding::Unknown},
			{"Wordx8", TRANSLATE_NOOP("USB", "Word x8"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_ONES + 8, GenericInputBinding::Unknown},
			{"Wordx9", TRANSLATE_NOOP("USB", "Word x9"), nullptr, InputBindingInfo::Type::Button, CID_VOICE_ONES + 9, GenericInputBinding::Unknown},
		};

		return bindings;
	}

	std::span<const SettingInfo> VoiceDevice::Settings(u32 subtype) const
	{
		static constexpr const SettingInfo info[] = {
			{SettingInfo::Type::Boolean, "show_words", TRANSLATE_NOOP("USB", "Show Words"),
				TRANSLATE_NOOP("USB", "Shows the word which was said, and the list of words when Previous Word or Next Word is pressed."), "true"},
			{SettingInfo::Type::String, "quick_word1", TRANSLATE_NOOP("USB", "Quick Word 1"), s_quick_word_description, s_quick_word_defaults[0]},
			{SettingInfo::Type::String, "quick_word2", TRANSLATE_NOOP("USB", "Quick Word 2"), s_quick_word_description, s_quick_word_defaults[1]},
			{SettingInfo::Type::String, "quick_word3", TRANSLATE_NOOP("USB", "Quick Word 3"), s_quick_word_description, s_quick_word_defaults[2]},
			{SettingInfo::Type::String, "quick_word4", TRANSLATE_NOOP("USB", "Quick Word 4"), s_quick_word_description, s_quick_word_defaults[3]},
			{SettingInfo::Type::String, "quick_word5", TRANSLATE_NOOP("USB", "Quick Word 5"), s_quick_word_description, s_quick_word_defaults[4]},
			{SettingInfo::Type::String, "quick_word6", TRANSLATE_NOOP("USB", "Quick Word 6"), s_quick_word_description, s_quick_word_defaults[5]},
			{SettingInfo::Type::String, "quick_word7", TRANSLATE_NOOP("USB", "Quick Word 7"), s_quick_word_description, s_quick_word_defaults[6]},
			{SettingInfo::Type::String, "quick_word8", TRANSLATE_NOOP("USB", "Quick Word 8"), s_quick_word_description, s_quick_word_defaults[7]},
			{SettingInfo::Type::String, "quick_word9", TRANSLATE_NOOP("USB", "Quick Word 9"), s_quick_word_description, s_quick_word_defaults[8]},
			{SettingInfo::Type::String, "quick_word10", TRANSLATE_NOOP("USB", "Quick Word 10"), s_quick_word_description, s_quick_word_defaults[9]},
			{SettingInfo::Type::String, "quick_word11", TRANSLATE_NOOP("USB", "Quick Word 11"), s_quick_word_description, s_quick_word_defaults[10]},
			{SettingInfo::Type::String, "quick_word12", TRANSLATE_NOOP("USB", "Quick Word 12"), s_quick_word_description, s_quick_word_defaults[11]},
			{SettingInfo::Type::String, "quick_word13", TRANSLATE_NOOP("USB", "Quick Word 13"), s_quick_word_description, s_quick_word_defaults[12]},
			{SettingInfo::Type::String, "quick_word14", TRANSLATE_NOOP("USB", "Quick Word 14"), s_quick_word_description, s_quick_word_defaults[13]},
			{SettingInfo::Type::String, "quick_word15", TRANSLATE_NOOP("USB", "Quick Word 15"), s_quick_word_description, s_quick_word_defaults[14]},
			{SettingInfo::Type::String, "quick_word16", TRANSLATE_NOOP("USB", "Quick Word 16"), s_quick_word_description, s_quick_word_defaults[15]},
			{SettingInfo::Type::String, "quick_word17", TRANSLATE_NOOP("USB", "Quick Word 17"), s_quick_word_description, s_quick_word_defaults[16]},
		};
		return info;
	}
} // namespace usb_mic
