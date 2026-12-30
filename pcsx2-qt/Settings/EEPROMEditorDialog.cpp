// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "EEPROMEditorDialog.h"

#include "pcsx2/CDVD/Mecha/MechaLLE.h"

#include "common/FileSystem.h"

#include <QtCore/QDir>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QDialogButtonBox>
#include <QtWidgets/QFormLayout>
#include <QtWidgets/QGridLayout>
#include <QtWidgets/QGroupBox>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QVBoxLayout>

#include <algorithm>
#include <cstring>

using namespace ConsoleModels;

static constexpr size_t EEPROM_SIZE = 0x400;

namespace
{
	enum class FieldType : u8
	{
		Text, // ASCII, zero padded
		Hex,
	};

	enum class Checksum : u8
	{
		None,
		Inverted, // [offset + size] = 0, next byte = 0xFF - sum (Dragon IDs and model name)
		Plain, // [offset + size] = 0, next byte = sum (SPC970 model name)
		EvenOdd, // the two bytes after the field: sums of the even and of the odd bytes (MAC address)
	};

	enum class Content : u8
	{
		Fields,
		RegionCode, // checkboxes, encrypted with the key store
		Settings, // combo boxes for the OSD settings
	};

	// Groups of the dialog, shown when the layout and the model flags fit.
	struct GroupDesc
	{
		const char* title;
		EepromLayout layout;
		u32 required_flags;
		Content content;
	};
	enum GroupId
	{
		GROUP_CONSOLE_DRAGON,
		GROUP_CONSOLE_SPC970,
		GROUP_REGION_PARAMS,
		GROUP_REGION_CODE,
		GROUP_SETTINGS_DRAGON,
		GROUP_SETTINGS_SPC970,
	};
	constexpr GroupDesc s_groups[] = {
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Console"), EepromLayout::Dragon, 0, Content::Fields},
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Console"), EepromLayout::SPC970, 0, Content::Fields},
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Region Parameters"), EepromLayout::Dragon, MODEL_REGION_PARAMS, Content::Fields},
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Region Code"), EepromLayout::Dragon, 0, Content::RegionCode},
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "System Configuration"), EepromLayout::Dragon, 0, Content::Settings},
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "System Configuration"), EepromLayout::SPC970, 0, Content::Settings},
	};

} // namespace

struct EEPROMEditorDialog::FieldDesc
{
	GroupId group;
	u32 required_flags;
	const char* label;
	u32 offset;
	u32 size;
	FieldType type;
	Checksum checksum;
	const char* tooltip;
};

namespace
{
	// Offsets from psdevwiki's MechaCon EEPROM layouts, checksums checked against dumps of real consoles.
	constexpr EEPROMEditorDialog::FieldDesc s_field_table[] = {
		{GROUP_CONSOLE_DRAGON, 0, QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Model name:"), 0x1B0, 16, FieldType::Text, Checksum::Inverted,
			QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Model number, e.g. SCPH-70004. The OSD blocks the DVD player when it starts with DTL-H.")},
		{GROUP_CONSOLE_DRAGON, 0, QT_TRANSLATE_NOOP("EEPROMEditorDialog", "i.LINK ID:"), 0x1E0, 8, FieldType::Hex, Checksum::Inverted,
			QT_TRANSLATE_NOOP("EEPROMEditorDialog", "EMCS ID (plant), model ID (3 bytes), i.LINK number (3 bytes), 0x80 (0xB0 on a PSX).")},
		{GROUP_CONSOLE_DRAGON, 0, QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Console ID:"), 0x1F0, 8, FieldType::Hex, Checksum::Inverted,
			QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Console model ID (2 bytes), 01 11, serial number (3 bytes), EMCS ID.")},
		{GROUP_CONSOLE_SPC970, 0, QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Model name:"), 0x1A0, 16, FieldType::Text, Checksum::Plain,
			QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Model number, e.g. SCPH-39004. Not present with MechaCon 1.02 and 1.03.")},
		{GROUP_CONSOLE_SPC970, 0, QT_TRANSLATE_NOOP("EEPROMEditorDialog", "i.LINK ID:"), 0x1C0, 8, FieldType::Hex, Checksum::None,
			QT_TRANSLATE_NOOP("EEPROMEditorDialog", "07 (Sony), model ID (3 bytes), category and i.LINK number (4 bytes).")},
		{GROUP_CONSOLE_SPC970, 0, QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Console ID:"), 0x1C8, 8, FieldType::Hex, Checksum::None,
			QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Console model ID (2 bytes), 01 11, serial number (3 bytes), EMCS ID.")},
		{GROUP_REGION_PARAMS, 0, QT_TRANSLATE_NOOP("EEPROMEditorDialog", "PS2 region:"), 0x180, 1, FieldType::Text, Checksum::None,
			QT_TRANSLATE_NOOP("EEPROMEditorDialog", "J, A, E, H or C. Patches ROMVER on the SCPH-79000 and later.")},
		{GROUP_REGION_PARAMS, 0, QT_TRANSLATE_NOOP("EEPROMEditorDialog", "OSD region and language:"), 0x181, 4, FieldType::Text, Checksum::None,
			QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Jjpn, Aeng, Eeng, Heng, Reng, Csch, Kkor, Htch or Aspa.")},
		{GROUP_REGION_PARAMS, 0, QT_TRANSLATE_NOOP("EEPROMEditorDialog", "PS1 region:"), 0x185, 1, FieldType::Text, Checksum::None,
			QT_TRANSLATE_NOOP("EEPROMEditorDialog", "J, A or E.")},
		{GROUP_REGION_PARAMS, 0, QT_TRANSLATE_NOOP("EEPROMEditorDialog", "DVD player region:"), 0x186, 1, FieldType::Text, Checksum::None,
			QT_TRANSLATE_NOOP("EEPROMEditorDialog", "J (2 NTSC), U (1), E (2 PAL), A (3), O (4 PAL), R (5), C (6) or M (4 NTSC).")},
		{GROUP_REGION_PARAMS, MODEL_MAC, QT_TRANSLATE_NOOP("EEPROMEditorDialog", "MAC address:"), 0x198, 6, FieldType::Hex, Checksum::EvenOdd,
			QT_TRANSLATE_NOOP("EEPROMEditorDialog", "6 bytes, hexadecimal.")},
	};

	// Bits of the region code.
	constexpr std::pair<const char*, u32> s_region_bits[] = {
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Japan"), 0}, {QT_TRANSLATE_NOOP("EEPROMEditorDialog", "USA"), 1},
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Europe"), 2}, {QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Oceania"), 3},
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Asia"), 4}, {QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Russia"), 5},
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "China"), 6}, {QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Mexico"), 7},
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Development"), 16},
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Retail keys on development"), 17},
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Arcade"), 18}, {QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Prototype"), 19},
	};

	// OSD settings: config block 1 of the EEPROM, two blocks of 16 bytes (15 bytes and their sum). Block 0 belongs to the
	// PlayStation driver, block 1 to the browser. Mapped by changing each setting in the browser and logging the S-command 42
	// writes, with BIOS 1.00, 1.01, 1.10, 1.20, 1.60, 1.70 and 2.30 on MechaCon 1.02 to 6.12: the MechaCon makes no difference.
	// BIOS 1.00 and 1.01 keep the language in block 1 byte 0 bit 4 only and have no clock options.
	enum class SettingKind : u8
	{
		Bits,
		Language, // also the Japanese/English bit of the oldest BIOSes
		TimeZone, // zone ID and its offset
	};

	constexpr const char* s_disc_speed[] = {QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Standard"), QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Fast")};
	constexpr const char* s_texture[] = {QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Standard"), QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Smooth")};
	constexpr const char* s_screen[] = {QT_TRANSLATE_NOOP("EEPROMEditorDialog", "4:3"), QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Full"),
		QT_TRANSLATE_NOOP("EEPROMEditorDialog", "16:9")};
	constexpr const char* s_digital_out[] = {QT_TRANSLATE_NOOP("EEPROMEditorDialog", "On"), QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Off")};
	constexpr const char* s_video_out[] = {QT_TRANSLATE_NOOP("EEPROMEditorDialog", "RGB"),
		QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Y Cb/Pb Cr/Pr")};
	constexpr const char* s_languages[] = {QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Japanese"), QT_TRANSLATE_NOOP("EEPROMEditorDialog", "English"),
		QT_TRANSLATE_NOOP("EEPROMEditorDialog", "French"), QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Spanish"),
		QT_TRANSLATE_NOOP("EEPROMEditorDialog", "German"), QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Italian"),
		QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Dutch"), QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Portuguese"),
		QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Russian"), QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Korean"),
		QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Traditional Chinese"), QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Simplified Chinese")};
	constexpr const char* s_summer_time[] = {QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Standard (Winter Time)"),
		QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Daylight Saving Time (Summer Time)")};
	constexpr const char* s_time_format[] = {QT_TRANSLATE_NOOP("EEPROMEditorDialog", "24 Hour Clock"),
		QT_TRANSLATE_NOOP("EEPROMEditorDialog", "12 Hour Clock")};
	constexpr const char* s_date_format[] = {QT_TRANSLATE_NOOP("EEPROMEditorDialog", "YYYY/MM/DD"),
		QT_TRANSLATE_NOOP("EEPROMEditorDialog", "MM/DD/YYYY"), QT_TRANSLATE_NOOP("EEPROMEditorDialog", "DD/MM/YYYY")};
	constexpr const char* s_rc_supported[] = {QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Hidden"),
		QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Shown")};
	constexpr const char* s_off_on[] = {QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Off"), QT_TRANSLATE_NOOP("EEPROMEditorDialog", "On")};

	// Time zones of the browser, in its order. The ID is what the EEPROM stores, the offset (minutes from GMT) is stored
	// next to it. Names of BIOS 2.30, older browsers name the same IDs by country (0x25 Germany, 0x0E Belgium) and have
	// fewer of them, with the same offsets.
	struct TimeZone
	{
		u16 id;
		s16 offset;
		const char* name;
	};
	constexpr TimeZone s_time_zones[] = {
		{68, -660, "Midway Islands"},
		{97, -660, "Samoa Islands"},
		{113, -600, "Hawaii"},
		{114, -540, "Alaska"},
		{17, -480, "Pacific (Canada)"},
		{115, -480, "Pacific (USA)"},
		{65, -480, "Tijuana"},
		{66, -420, "Chihuahua"},
		{18, -420, "Mountain (Canada)"},
		{116, -420, "Mountain (USA)"},
		{19, -360, "Central (Canada)"},
		{117, -360, "Central (USA)"},
		{25, -360, "Easter Island"},
		{67, -360, "Mexico City"},
		{20, -300, "Eastern (Canada)"},
		{118, -300, "Eastern (USA)"},
		{79, -300, "Panama City"},
		{21, -240, "Atlantic (Canada)"},
		{120, -240, "Caracas"},
		{40, -240, "Northwestern Greenland"},
		{83, -240, "Puerto Rico"},
		{24, -240, "Santiago"},
		{22, -210, "Newfoundland"},
		{41, -180, "Southwestern Greenland"},
		{81, -60, "Azores"},
		{42, -60, "Eastern Greenland"},
		{23, -60, "Praia"},
		{103, 0, "Canary Islands"},
		{70, 0, "Casablanca"},
		{48, 0, "Dublin"},
		{82, 0, "Lisbon"},
		{112, 0, "London"},
		{44, 0, "Reykjavik"},
		{2, 60, "Algiers"},
		{73, 60, "Amsterdam"},
		{3, 60, "Andorra la Vella"},
		{121, 60, "Belgrade"},
		{37, 60, "Berlin"},
		{106, 60, "Bern"},
		{100, 60, "Bratislava"},
		{14, 60, "Brussels"},
		{43, 60, "Budapest"},
		{30, 60, "Copenhagen"},
		{38, 60, "Gibraltar"},
		{101, 60, "Ljubljana"},
		{62, 60, "Luxembourg"},
		{104, 60, "Madrid"},
		{69, 60, "Monaco"},
		{76, 60, "Oslo"},
		{35, 60, "Paris"},
		{29, 60, "Prague"},
		{50, 60, "Rome"},
		{98, 60, "San Marino"},
		{15, 60, "Sarajevo"},
		{63, 60, "Skopje"},
		{105, 60, "Stockholm"},
		{1, 60, "Tirana"},
		{108, 60, "Tunis"},
		{60, 60, "Vaduz"},
		{64, 60, "Valletta"},
		{9, 60, "Vienna"},
		{80, 60, "Warsaw"},
		{71, 60, "Windhoek"},
		{27, 60, "Zagreb"},
		{52, 120, "Amman"},
		{39, 120, "Athens"},
		{59, 120, "Beirut"},
		{85, 120, "Bucharest"},
		{31, 120, "Cairo"},
		{107, 120, "Damascus"},
		{34, 120, "Helsinki"},
		{109, 120, "Istanbul"},
		{49, 120, "Jerusalem"},
		{102, 120, "Johannesburg"},
		{86, 120, "Kaliningrad"},
		{110, 120, "Kiev"},
		{13, 120, "Minsk"},
		{28, 120, "Nicosia"},
		{58, 120, "Riga"},
		{16, 120, "Sofia"},
		{32, 120, "Tallinn"},
		{61, 120, "Vilnius"},
		{47, 180, "Baghdad"},
		{56, 180, "Kuwait City"},
		{11, 180, "Manama"},
		{87, 180, "Moscow"},
		{99, 180, "Riyadh"},
		{46, 210, "Tehran"},
		{111, 240, "Abu Dhabi"},
		{10, 240, "Baku"},
		{88, 240, "Izhevsk"},
		{77, 240, "Muscat"},
		{84, 240, "Reunion"},
		{36, 240, "Tbilisi"},
		{53, 240, "Western Kazakhstan"},
		{4, 240, "Yerevan"},
		{0, 270, "Kabul"},
		{57, 300, "Bishkek"},
		{54, 300, "Central Kazakhstan"},
		{78, 300, "Karachi"},
		{89, 300, "Perm"},
		{119, 300, "Tashkent"},
		{45, 330, "Calcutta"},
		{72, 345, "Kathmandu"},
		{12, 360, "Dhaka"},
		{55, 360, "Eastern Kazakhstan"},
		{90, 360, "Omsk"},
		{122, 420, "Bangkok"},
		{91, 420, "Norilsk"},
		{26, 480, "Beijing"},
		{92, 480, "Bratsk"},
		{123, 480, "Hong Kong"},
		{124, 480, "Kuala Lumpur"},
		{5, 480, "Perth"},
		{125, 480, "Singapore"},
		{126, 480, "Taipei"},
		{127, 540, "Seoul"},
		{51, 540, "Tokyo"},
		{93, 540, "Yakutsk"},
		{6, 570, "Adelaide"},
		{7, 600, "Sydney"},
		{94, 600, "Vladivostok"},
		{8, 630, "Lord Howe Island"},
		{95, 660, "Magadan"},
		{74, 660, "New Caledonia"},
		{96, 720, "Petropavlovsk-Kamchatsky"},
		{33, 720, "Suva"},
		{75, 720, "Wellington"},
	};
} // namespace

struct EEPROMEditorDialog::SettingDesc
{
	const char* label;
	SettingKind kind;
	u8 block; // 0 PlayStation driver, 1 browser
	u8 byte;
	u8 shift;
	u8 bits;
	bool dragon_only;
	const char* const* options;
	u8 option_count;
	const char* tooltip;
};

namespace
{
#define OPTIONS(a) a, static_cast<u8>(std::size(a))
	constexpr EEPROMEditorDialog::SettingDesc s_setting_table[] = {
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Language:"), SettingKind::Language, 1, 1, 0, 5, false, OPTIONS(s_languages),
			QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Only the languages which the browser of this BIOS offers.")},
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Time zone:"), SettingKind::TimeZone, 1, 0, 0, 0, false, nullptr, 0,
			QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Not used by BIOS 1.00 and 1.01.")},
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Summer time:"), SettingKind::Bits, 1, 2, 3, 1, false, OPTIONS(s_summer_time), nullptr},
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Time format:"), SettingKind::Bits, 1, 2, 4, 1, false, OPTIONS(s_time_format), nullptr},
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Date format:"), SettingKind::Bits, 1, 2, 5, 2, false, OPTIONS(s_date_format), nullptr},
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Screen size:"), SettingKind::Bits, 1, 0, 1, 2, false, OPTIONS(s_screen), nullptr},
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Digital out (optical):"), SettingKind::Bits, 1, 0, 0, 1, false, OPTIONS(s_digital_out),
			nullptr},
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Component video out:"), SettingKind::Bits, 1, 0, 3, 1, false, OPTIONS(s_video_out), nullptr},
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Remote control setting:"), SettingKind::Bits, 1, 4, 5, 1, true, OPTIONS(s_rc_supported),
			QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Shows \"Remote Control\" in the System Configuration of BIOS 1.70 and later. Their "
													"initial setup leaves it hidden, an EEPROM of a SCPH-90004 has it shown.")},
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Remote control gameplay function:"), SettingKind::Bits, 1, 4, 6, 1, true, OPTIONS(s_off_on),
			QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Lets the infrared remote control (SCPH-10420) act as a controller. The browser sends it to "
													"the MechaCon at every start (S-command 24).")},
		// From SP193's OSD-Initialization-Libraries (OSDInit.h), set by the DVD player. Needs proper testing.
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "DVD player progressive scan:"), SettingKind::Bits, 1, 4, 4, 1, false, OPTIONS(s_off_on),
			QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Set by the DVD player, not tested.")},
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "PlayStation driver disc speed:"), SettingKind::Bits, 0, 0, 0, 1, false, OPTIONS(s_disc_speed),
			nullptr},
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "PlayStation driver texture mapping:"), SettingKind::Bits, 0, 0, 4, 1, false,
			OPTIONS(s_texture), nullptr},
	};
#undef OPTIONS
} // namespace

static bool FlagsMatch(u32 flags, u32 required)
{
	return (flags & required) == required;
}

// Languages of the browser, as bits of the language numbers. BIOS 1.00 and 1.01 only know Japanese and English. Without
// rom0:OSDVER (up to 1.60) the region of ROMVER decides: Japan Japanese and English, the others English to Portuguese (seen
// in 1.10 USA, 1.20 and 1.60 Europe, 1.60 Asia). From 1.70 on the region letter of OSDVER does, "?" means the OSD region of
// the region parameters in the EEPROM (2.00 and later). The sets per region are those of SP193's OSDIsLanguageValid; Japan,
// USA, Europe and Asia (1.90, English and Traditional Chinese) were seen in the browser, Russia, Korea and China weren't.
static u32 GetBrowserLanguages(u32 bios_version, const std::string& romver, const std::string& osdver, const std::vector<u8>& eeprom,
	u32 model_flags)
{
	constexpr u32 JAPAN = 0x3, WESTERN = 0xFE;
	if (bios_version != 0 && bios_version < 0x10A)
		return JAPAN;
	if (osdver.size() < 5)
	{
		if (romver.size() < 5)
			return ~0u;
		return (romver[4] == 'J') ? JAPAN : WESTERN;
	}
	char region = osdver[4];
	if (region == '?')
		region = (model_flags & MODEL_REGION_PARAMS) ? static_cast<char>(eeprom[0x181]) : 0;
	switch (region)
	{
		case 'J': return JAPAN;
		case 'A':
		case 'E': return WESTERN;
		case 'H': return 0x2 | (1u << 10); // English, Traditional Chinese
		case 'R': return 0x2 | (1u << 8); // Russian
		case 'K': return 0x2 | (1u << 9); // Korean
		case 'C': return 0x2 | (1u << 11); // Simplified Chinese
		default: return ~0u;
	}
}

EEPROMEditorDialog::EEPROMEditorDialog(QWidget* parent, std::string path, EepromLayout layout, u32 model_flags,
	const std::string& eks_path, u32 bios_version, const std::string& romver, const std::string& osdver)
	: QDialog(parent)
	, m_path(std::move(path))
{
	setWindowTitle(tr("Edit EEPROM"));

	std::optional<std::vector<u8>> data = FileSystem::ReadBinaryFile(m_path.c_str());
	if (!data.has_value() || data->size() != EEPROM_SIZE)
	{
		QMessageBox::critical(parent, tr("Edit EEPROM"),
			tr("%1 is not an EEPROM (1024 bytes).").arg(QDir::toNativeSeparators(QString::fromStdString(m_path))));
		return;
	}
	m_data = std::move(*data);
	m_loaded = true;
	// Like nvmlayouts in CDVD_internal.h: config1 of the BIOS 1.70+ layout (Dragon) or of the older one (SPC970).
	m_osd_config_offset = (layout == EepromLayout::Dragon) ? 0x2B0 : 0x300;
	m_languages = GetBrowserLanguages(bios_version, romver, osdver, m_data, model_flags);

	QVBoxLayout* main_layout = new QVBoxLayout(this);
	QLabel* header = new QLabel(this);
	header->setWordWrap(true);
	header->setTextInteractionFlags(Qt::TextSelectableByMouse);
	header->setText(tr("%1<br>Layout: %2 MechaCon")
						.arg(QDir::toNativeSeparators(QString::fromStdString(m_path)).toHtmlEscaped())
						.arg(QString::fromUtf8(GetMechaCpuName(layout == EepromLayout::Dragon ? MechaCpu::Dragon : MechaCpu::SPC970))));
	main_layout->addWidget(header);

	// The console's IDs on the left, the system settings on the right.
	QHBoxLayout* columns = new QHBoxLayout();
	QVBoxLayout* left_column = new QVBoxLayout();
	QVBoxLayout* right_column = new QVBoxLayout();
	columns->addLayout(left_column, 1);
	columns->addLayout(right_column, 1);
	main_layout->addLayout(columns);

	for (size_t g = 0; g < std::size(s_groups); g++)
	{
		const GroupDesc& group = s_groups[g];
		if (group.layout != layout || !FlagsMatch(model_flags, group.required_flags))
			continue;

		QGroupBox* box = new QGroupBox(tr(group.title), this);
		(group.content == Content::Settings ? right_column : left_column)->addWidget(box);

		if (group.content == Content::Settings)
		{
			addSettings(box, layout);
			continue;
		}
		if (group.content == Content::Fields)
		{
			QFormLayout* form = new QFormLayout(box);
			for (const auto& entry : s_field_table)
			{
				if (entry.group != static_cast<GroupId>(g) || !FlagsMatch(model_flags, entry.required_flags))
					continue;
				const FieldDesc* desc = &entry;
				Field f{desc, new QLineEdit(box), readField(*desc)};
				f.edit->setText(f.original);
				f.edit->setMaxLength(static_cast<int>(desc->type == FieldType::Text ? desc->size : desc->size * 3));
				// Wide enough for the whole value, e.g. the 8 bytes of an ID.
				const QString widest = (desc->type == FieldType::Text) ? QString(desc->size, QLatin1Char('W')) :
				                                                         QStringLiteral("00 ").repeated(desc->size);
				f.edit->setMinimumWidth(f.edit->fontMetrics().horizontalAdvance(widest) + 16);
				f.edit->setToolTip(tr(desc->tooltip));
				form->addRow(tr(desc->label), f.edit);
				m_fields.push_back(f);
			}
			continue;
		}

		// Region code.
		QVBoxLayout* code_layout = new QVBoxLayout(box);
		std::optional<std::vector<u8>> eks;
		if (!eks_path.empty())
			eks = FileSystem::ReadBinaryFile(eks_path.c_str());
		m_have_eks = eks.has_value() && eks->size() == sizeof(m_eks);
		QLabel* label = new QLabel(box);
		label->setWordWrap(true);
		code_layout->addWidget(label);
		if (!m_have_eks)
		{
			label->setText(tr("The region code is encrypted, set the encrypted key store to edit it."));
			continue;
		}
		std::memcpy(m_eks.data(), eks->data(), sizeof(m_eks));
		m_have_region_code = MechaLLE::ReadRegionCode(m_data.data(), m_eks.data(), &m_region_flags);
		label->setText(m_have_region_code ? QString() :
		                                    tr("The EEPROM has no region code. The MechaCon firmware writes one from the BIOS region "
		                                       "at the next boot, or select the regions here."));
		label->setVisible(!m_have_region_code);

		QGridLayout* grid = new QGridLayout();
		int i = 0;
		for (const auto& [name, bit] : s_region_bits)
		{
			QCheckBox* check = new QCheckBox(tr(name), box);
			check->setChecked(m_have_region_code && (m_region_flags & (1u << bit)));
			grid->addWidget(check, i / 4, i % 4);
			m_region_boxes.emplace_back(check, 1u << bit);
			i++;
		}
		code_layout->addLayout(grid);
	}

	left_column->addStretch(1);
	right_column->addStretch(1);

	QLabel* note = new QLabel(tr("Checksums of the changed fields are updated. Keep a copy of the file, a wrong ID can make "
								 "MagicGate and DNAS fail."),
		this);
	note->setWordWrap(true);
	main_layout->addWidget(note);

	QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Apply | QDialogButtonBox::Cancel, this);
	connect(buttons->button(QDialogButtonBox::Apply), &QPushButton::clicked, this, &EEPROMEditorDialog::onApply);
	m_reset_button = buttons->addButton(tr("Reset Settings..."), QDialogButtonBox::ResetRole);
	m_reset_button->setToolTip(tr("Clears the system settings of the browser (language, time zone, screen), so the BIOS shows its "
								  "initial setup at the next start. The IDs, the model name and the region stay."));
	connect(m_reset_button, &QPushButton::clicked, this, &EEPROMEditorDialog::onResetSettings);
	connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
	main_layout->addWidget(buttons);

	setMinimumWidth(900);
}

EEPROMEditorDialog::~EEPROMEditorDialog() = default;

QString EEPROMEditorDialog::readField(const FieldDesc& f) const
{
	const u8* p = &m_data[f.offset];
	if (f.type == FieldType::Hex)
	{
		QStringList bytes;
		for (u32 i = 0; i < f.size; i++)
			bytes.append(QStringLiteral("%1").arg(p[i], 2, 16, QLatin1Char('0')).toUpper());
		return bytes.join(QLatin1Char(' '));
	}

	// Text: up to the first byte which isn't printable (zero padding, or 0xFF on fats without the field).
	QString text;
	for (u32 i = 0; i < f.size && p[i] >= 0x20 && p[i] < 0x7F; i++)
		text.append(QLatin1Char(static_cast<char>(p[i])));
	return text;
}

bool EEPROMEditorDialog::parseField(const Field& f, std::vector<u8>* out, QString* error) const
{
	const FieldDesc& d = *f.desc;
	out->assign(d.size, 0);
	const QString text = f.edit->text();
	if (d.type == FieldType::Text)
	{
		const QByteArray bytes = text.toLatin1();
		if (std::any_of(bytes.begin(), bytes.end(), [](char c) { return static_cast<u8>(c) < 0x20 || static_cast<u8>(c) >= 0x7F; }))
		{
			*error = tr("Only ASCII characters are allowed.");
			return false;
		}
		std::memcpy(out->data(), bytes.constData(), std::min<size_t>(bytes.size(), d.size));
		return true;
	}

	QString digits = text;
	digits.remove(QLatin1Char(' ')).remove(QLatin1Char(':')).remove(QLatin1Char('-'));
	if (digits.size() != static_cast<qsizetype>(d.size * 2))
	{
		*error = tr("%1 hexadecimal digits are needed.").arg(d.size * 2);
		return false;
	}
	for (u32 i = 0; i < d.size; i++)
	{
		bool ok;
		(*out)[i] = static_cast<u8>(digits.mid(i * 2, 2).toUInt(&ok, 16));
		if (!ok)
		{
			*error = tr("%1 is not hexadecimal.").arg(digits.mid(i * 2, 2));
			return false;
		}
	}
	return true;
}

void EEPROMEditorDialog::updateChecksum(const FieldDesc& f)
{
	u8* p = &m_data[f.offset];
	u8 sums[2] = {}; // all bytes / even and odd bytes
	for (u32 i = 0; i < f.size; i++)
	{
		sums[0] += p[i];
		sums[1] += (i & 1) ? 0 : p[i];
	}
	switch (f.checksum)
	{
		case Checksum::Inverted:
			p[f.size] = 0;
			p[f.size + 1] = static_cast<u8>(0xFF - sums[0]);
			break;
		case Checksum::Plain:
			p[f.size] = 0;
			p[f.size + 1] = sums[0];
			break;
		case Checksum::EvenOdd:
			p[f.size] = sums[1];
			p[f.size + 1] = static_cast<u8>(sums[0] - sums[1]);
			break;
		default:
			break;
	}
}

u32 EEPROMEditorDialog::readSetting(const SettingDesc& s) const
{
	const u8* block = &m_data[m_osd_config_offset + s.block * 16];
	if (s.kind == SettingKind::TimeZone)
		return block[5] | ((block[4] & 1) << 8);
	return (block[s.byte] >> s.shift) & ((1u << s.bits) - 1);
}

void EEPROMEditorDialog::writeSetting(const SettingDesc& s, u32 value)
{
	u8* block = &m_data[m_osd_config_offset + s.block * 16];
	if (s.kind == SettingKind::TimeZone)
	{
		const auto zone = std::find_if(std::begin(s_time_zones), std::end(s_time_zones), [value](const TimeZone& z) { return z.id == value; });
		const u32 offset = static_cast<u32>(zone->offset) & 0x7FF; // 11 bits, two's complement
		block[2] = static_cast<u8>((block[2] & ~7) | (offset >> 8));
		block[3] = static_cast<u8>(offset);
		block[4] = static_cast<u8>((block[4] & ~1) | (value >> 8));
		block[5] = static_cast<u8>(value);
	}
	else
	{
		const u32 mask = ((1u << s.bits) - 1) << s.shift;
		block[s.byte] = static_cast<u8>((block[s.byte] & ~mask) | ((value << s.shift) & mask));
		if (s.kind == SettingKind::Language)
		{
			// Like the browser: byte 0 bit 4 is the language of BIOS 1.00 and 1.01 (0 Japanese, 1 English), bit 5 says that
			// byte 1 has the language, byte 1 bits 5-7 are 1 from BIOS 1.10 on.
			if (value <= 1)
				block[0] = static_cast<u8>((block[0] & ~0x10) | (value << 4));
			block[0] |= 0x20;
			if ((block[1] & 0xE0) == 0)
				block[1] |= 0x20;
		}
	}
	u8 sum = 0;
	for (int i = 0; i < 15; i++)
		sum += block[i];
	block[15] = sum;
}

static QString FormatOffset(int offset)
{
	const int a = std::abs(offset);
	return QStringLiteral("GMT %1%2:%3").arg(offset < 0 ? QLatin1Char('-') : QLatin1Char('+')).arg(a / 60).arg(a % 60, 2, 10, QLatin1Char('0'));
}

void EEPROMEditorDialog::addTimeZone(QFormLayout* form, const SettingDesc& desc, QComboBox* city, u32 value)
{
	// Two combo boxes in one row: the offset, and the cities which have it.
	const u8* block = &m_data[m_osd_config_offset + desc.block * 16];
	int stored_offset = ((block[2] & 7) << 8) | block[3];
	if (stored_offset & 0x400)
		stored_offset -= 0x800;
	const auto known = std::find_if(std::begin(s_time_zones), std::end(s_time_zones), [value](const TimeZone& z) { return z.id == value; });
	const bool is_known = known != std::end(s_time_zones);
	const int initial_offset = is_known ? known->offset : stored_offset;

	QComboBox* offset = new QComboBox(city->parentWidget());
	for (const TimeZone& z : s_time_zones)
	{
		if (offset->findData(z.offset) < 0)
			offset->addItem(FormatOffset(z.offset), z.offset);
	}
	if (offset->findData(initial_offset) < 0)
		offset->addItem(FormatOffset(initial_offset), initial_offset);

	auto fill_cities = [city, value, is_known, initial_offset, this](int selected_offset) {
		city->clear();
		for (const TimeZone& z : s_time_zones)
		{
			if (z.offset == selected_offset)
				city->addItem(QString::fromUtf8(z.name), z.id);
		}
		// A zone the browser doesn't offer, kept as long as it isn't changed.
		if (!is_known && selected_offset == initial_offset)
			city->addItem(tr("Unknown (%1)").arg(value), value);
	};
	fill_cities(initial_offset);
	city->setCurrentIndex(city->findData(value));
	offset->setCurrentIndex(offset->findData(initial_offset));
	connect(offset, &QComboBox::currentIndexChanged, this, [offset, fill_cities]() { fill_cities(offset->currentData().toInt()); });

	QHBoxLayout* row = new QHBoxLayout();
	row->addWidget(offset);
	row->addWidget(city, 1);
	if (desc.tooltip)
	{
		offset->setToolTip(tr(desc.tooltip));
		city->setToolTip(tr(desc.tooltip));
	}
	form->addRow(tr(desc.label), row);
	m_settings.push_back({&desc, city, value});
	m_time_zone_offset = offset;
}

void EEPROMEditorDialog::addSettings(QWidget* box, EepromLayout layout)
{
	QFormLayout* form = new QFormLayout(box);
	for (const SettingDesc& desc : s_setting_table)
	{
		if (desc.dragon_only && layout != EepromLayout::Dragon)
			continue;
		QComboBox* combo = new QComboBox(box);
		const u32 value = readSetting(desc);
		if (desc.kind == SettingKind::TimeZone)
		{
			addTimeZone(form, desc, combo, value);
			continue;
		}
		for (u32 i = 0; i < desc.option_count; i++)
		{
			// The stored language stays in the list, also when this BIOS doesn't offer it.
			if (desc.kind == SettingKind::Language && !(m_languages & (1u << i)) && i != value)
				continue;
			combo->addItem(tr(desc.options[i]), i);
		}
		int index = combo->findData(value);
		if (index < 0)
		{
			// A value the browser doesn't offer, kept as long as it isn't changed.
			combo->addItem(tr("Unknown (%1)").arg(value), value);
			index = combo->count() - 1;
		}
		combo->setCurrentIndex(index);
		if (desc.tooltip)
			combo->setToolTip(tr(desc.tooltip));
		form->addRow(tr(desc.label), combo);
		m_settings.push_back({&desc, combo, value});
	}
}

void EEPROMEditorDialog::onResetSettings()
{
	if (QMessageBox::question(this, windowTitle(),
			tr("Reset the system settings when you click Apply?\n\nThe language, time zone, date format and screen "
			   "settings are cleared and the BIOS starts with its initial setup. The IDs, the model name and the region "
			   "stay. Shut the emulated console down first, it would write its settings back.")) != QMessageBox::Yes)
	{
		return;
	}
	m_reset_settings = true;
	m_reset_button->setEnabled(false);
	for (const Setting& setting : m_settings)
		setting.combo->setEnabled(false);
	if (m_time_zone_offset)
		m_time_zone_offset->setEnabled(false);
	m_reset_button->setText(tr("Reset on Apply"));
}

void EEPROMEditorDialog::onApply()
{
	bool changed = false;

	if (m_reset_settings)
	{
		// Both blocks of config 1. Block 1 byte 2 bit 7 is the "initialized" flag of the OSD, zeros are a valid
		// block (the last byte is the sum of the others). Tested with BIOS 1.60 on MechaCon 3.06.
		std::fill_n(m_data.begin() + m_osd_config_offset, 32, 0);
		changed = true;
	}
	else
	{
		for (const Setting& setting : m_settings)
		{
			if (setting.combo->currentData().toUInt() == setting.original)
				continue;
			writeSetting(*setting.desc, setting.combo->currentData().toUInt());
			changed = true;
		}
	}
	for (const Field& f : m_fields)
	{
		if (f.edit->text() == f.original)
			continue;
		std::vector<u8> value;
		QString error;
		if (!parseField(f, &value, &error))
		{
			f.edit->setFocus();
			QMessageBox::warning(this, windowTitle(), error);
			return;
		}
		std::memcpy(&m_data[f.desc->offset], value.data(), f.desc->size);
		updateChecksum(*f.desc);
		changed = true;
	}

	if (m_have_eks && !m_region_boxes.empty())
	{
		u32 flags = m_have_region_code ? m_region_flags : 0;
		for (const auto& [box, bit] : m_region_boxes)
			flags = box->isChecked() ? (flags | bit) : (flags & ~bit);
		// Without a code, only write one when a region was selected.
		if (flags != (m_have_region_code ? m_region_flags : 0))
		{
			MechaLLE::WriteRegionCode(m_data.data(), m_eks.data(), flags);
			changed = true;
		}
	}

	if (changed && !FileSystem::WriteBinaryFile(m_path.c_str(), m_data.data(), m_data.size()))
	{
		QMessageBox::critical(this, windowTitle(), tr("Can't write %1.").arg(QDir::toNativeSeparators(QString::fromStdString(m_path))));
		return;
	}
	accept();
}

#include "moc_EEPROMEditorDialog.cpp"
