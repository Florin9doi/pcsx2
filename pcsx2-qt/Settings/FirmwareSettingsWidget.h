// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "SettingsWidget.h"

#include "pcsx2/ps2/ConsoleModels.h"

#include <string>
#include <vector>

class QComboBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QPushButton;

// The files a console is made of: BIOS, DVD ROM, MechaCon firmware, key store and EEPROM, the PSX's XFROM and
// DVRP firmware, and the BIOS of the PocketStation. Global settings only, like the BIOS page. The rows for files named like the BIOS come from the
// table s_file_rows in the .cpp, which also says for which models they are used (ConsoleModels::ModelFlags).
class FirmwareSettingsWidget : public SettingsWidget
{
	Q_OBJECT

public:
	FirmwareSettingsWidget(SettingsWindow* settings_dialog, QWidget* parent);
	~FirmwareSettingsWidget();

private Q_SLOTS:
	void refresh();
	void onKindFilterChanged();
	void onBiosChanged();
	void onFileComboChanged();
	void onEksEditingFinished();
	void onEditEEPROMClicked();

private:
	struct BiosFile
	{
		std::string name; // in the BIOS folder
		std::string description;
		std::string romver;
		u32 version;
		u32 region; // like BiosRegion
		const ConsoleModels::Model* model;
	};
	struct DirFile
	{
		std::string name;
		s64 size;
	};

	QComboBox* addFileRow(QFormLayout* layout, const QString& label, const char* key, const QString& filter,
		QPushButton** extra_button = nullptr, const QString& extra_label = {});
	void addTableRows(QFormLayout* layout, int group);
	void browse(QComboBox* combo, const QString& filter);
	void fillBiosCombo();
	void fillFileCombos();
	void fillMechaCombo();
	void fillPocketStationCombo();
	void setComboValue(QComboBox* combo, const std::string& value, const QString& unlisted_suffix = {});
	void updateInfo();
	void setSetting(const char* section, const char* key, const std::string& value);

	const BiosFile* currentBios() const;
	u32 currentFlags() const;
	std::string companionFile(const char* ext) const;
	std::string resolveFilePath(const char* key, const char* ext) const;

	std::string m_bios_dir;
	std::vector<BiosFile> m_bios_files;
	std::vector<DirFile> m_dir_files;
	std::vector<ConsoleModels::MechaFirmwareFile> m_mecha_files;

	QComboBox* m_kind_filter = nullptr;
	QComboBox* m_bios = nullptr;
	QLabel* m_bios_info = nullptr;
	QComboBox* m_mecha_fw = nullptr;
	QLabel* m_mecha_info = nullptr;
	QLineEdit* m_eks = nullptr;
	QComboBox* m_pocketstation_bios = nullptr;
	std::vector<QComboBox*> m_rows; // one per entry of s_file_rows
};
