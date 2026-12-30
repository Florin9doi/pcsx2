// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include <QtWidgets/QWidget>

#include <string>

class ControllerSettingsWindow;
class QLabel;
class QTreeWidget;

/// Page of the USB passthrough device in the controller settings: which device of the computer the PS2 gets.
class USBPassthroughWidget final : public QWidget
{
	Q_OBJECT

public:
	USBPassthroughWidget(ControllerSettingsWindow* dialog, std::string config_section, QWidget* parent);
	~USBPassthroughWidget();

private Q_SLOTS:
	void refreshDevices();
	void onSelectionChanged();

private:
	void updateHint();

	ControllerSettingsWindow* m_dialog;
	std::string m_config_section;
	std::string m_config_key;

	QTreeWidget* m_devices;
	QLabel* m_hint;
};
