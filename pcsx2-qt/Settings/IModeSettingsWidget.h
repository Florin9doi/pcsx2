// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "Settings/ControllerBindingWidget.h"

class QLineEdit;
class QTableWidget;

/// Page of the i-mode adaptor in the controller settings: which server replaces the original i-mode servers.
/// The settings are global, they do not belong to a port or an input profile.
class IModeSettingsWidget final : public ControllerBindingWidget_Base
{
	Q_OBJECT

public:
	IModeSettingsWidget(ControllerBindingWidget* parent);
	~IModeSettingsWidget();

	QIcon getIcon() const override;

private Q_SLOTS:
	void onAddClicked();
	void onRemoveClicked();
	void onRestoreDefaultsClicked();
	void saveHost();
	void saveRules();

private:
	void addRow(const QString& from, const QString& to);

	QLineEdit* m_host;
	QTableWidget* m_rules;
};
