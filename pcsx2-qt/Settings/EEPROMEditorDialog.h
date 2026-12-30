// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "pcsx2/ps2/ConsoleModels.h"

#include <QtWidgets/QDialog>

#include <array>
#include <string>
#include <vector>

class QCheckBox;
class QComboBox;
class QFormLayout;
class QLineEdit;
class QPushButton;

// Edits the fields of a MechaCon EEPROM (NVM file) which identify the console: model name, i.LINK ID, console ID and,
// depending on the model, the region parameters, the MAC address and the encrypted region code, and the system settings
// of the OSD (language, time zone, screen). The fields come from tables in the .cpp (layout and ModelFlags decide which
// are shown). Checksums of the changed fields are updated.
class EEPROMEditorDialog : public QDialog
{
	Q_OBJECT

public:
	// bios_version, romver and osdver (rom0:OSDVER, may be empty) decide which languages the browser offers.
	EEPROMEditorDialog(QWidget* parent, std::string path, ConsoleModels::EepromLayout layout, u32 model_flags,
		const std::string& eks_path, u32 bios_version, const std::string& romver, const std::string& osdver);
	~EEPROMEditorDialog();

	bool isLoaded() const { return m_loaded; }

private Q_SLOTS:
	void onApply();
	void onResetSettings();

public:
	struct FieldDesc; // an entry of the field table
	struct SettingDesc; // an entry of the OSD settings table

private:
	struct Field
	{
		const FieldDesc* desc;
		QLineEdit* edit;
		QString original;
	};

	struct Setting
	{
		const SettingDesc* desc;
		QComboBox* combo; // its data is the value (time zone: the city, the zone ID)
		u32 original;
	};

	QString readField(const FieldDesc& f) const;
	bool parseField(const Field& f, std::vector<u8>* out, QString* error) const;
	void updateChecksum(const FieldDesc& f);
	void addSettings(QWidget* box, ConsoleModels::EepromLayout layout);
	void addTimeZone(QFormLayout* form, const SettingDesc& desc, QComboBox* city, u32 value);
	u32 readSetting(const SettingDesc& s) const;
	void writeSetting(const SettingDesc& s, u32 value);

	std::string m_path;
	std::vector<u8> m_data;
	bool m_loaded = false;

	// System settings of the OSD (config block 1), cleared on Apply after the reset button.
	u32 m_osd_config_offset = 0;
	bool m_reset_settings = false;
	QPushButton* m_reset_button = nullptr;
	std::vector<Setting> m_settings;
	u32 m_languages = ~0u; // bits of the languages the browser offers
	QComboBox* m_time_zone_offset = nullptr;

	std::vector<Field> m_fields;

	// Region code (Dragon, needs the key store).
	std::array<u16, 0x200> m_eks{};
	bool m_have_eks = false;
	bool m_have_region_code = false;
	u32 m_region_flags = 0;
	std::vector<std::pair<QCheckBox*, u32>> m_region_boxes;
};
