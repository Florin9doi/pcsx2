// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "pcsx2/ps2/ConsoleModels.h"

#include <QtWidgets/QDialog>

#include <array>
#include <string>
#include <vector>

class QCheckBox;
class QLineEdit;

// Edits the fields of a MechaCon EEPROM (NVM file) which identify the console: model name, i.LINK ID, console ID and,
// depending on the model, the region parameters, the MAC address and the encrypted region code. The fields come from
// a table in the .cpp (layout and ModelFlags decide which are shown). Checksums of the changed fields are updated.
class EEPROMEditorDialog : public QDialog
{
	Q_OBJECT

public:
	EEPROMEditorDialog(QWidget* parent, std::string path, ConsoleModels::EepromLayout layout, u32 model_flags,
		const std::string& eks_path);
	~EEPROMEditorDialog();

	bool isLoaded() const { return m_loaded; }

private Q_SLOTS:
	void onApply();

public:
	struct FieldDesc; // an entry of the field table

private:
	struct Field
	{
		const FieldDesc* desc;
		QLineEdit* edit;
		QString original;
	};

	QString readField(const FieldDesc& f) const;
	bool parseField(const Field& f, std::vector<u8>* out, QString* error) const;
	void updateChecksum(const FieldDesc& f);

	std::string m_path;
	std::vector<u8> m_data;
	bool m_loaded = false;

	std::vector<Field> m_fields;

	// Region code (Dragon, needs the key store).
	std::array<u16, 0x200> m_eks{};
	bool m_have_eks = false;
	bool m_have_region_code = false;
	u32 m_region_flags = 0;
	std::vector<std::pair<QCheckBox*, u32>> m_region_boxes;
};
