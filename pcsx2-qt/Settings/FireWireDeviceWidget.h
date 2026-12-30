// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "pcsx2/Config.h"

#include "ui_FireWireDeviceWidget.h"
#include "ui_FireWireBindingWidget_Python1.h"

#include <QtGui/QIcon>
#include <QtCore/QString>
#include <QtWidgets/QWidget>

class ControllerSettingsWindow;
class InputBindingWidget;

class FireWireDeviceWidget final : public QWidget
{
	Q_OBJECT

public:
	FireWireDeviceWidget(QWidget* parent, ControllerSettingsWindow* dialog, u32 port);
	~FireWireDeviceWidget();

	QIcon getIcon() const;

	__fi ControllerSettingsWindow* getDialog() const { return m_dialog; }
	__fi const std::string& getConfigSection() const { return m_config_section; }
	__fi const std::string& getDeviceType() const { return m_device_type; }

private Q_SLOTS:
	void onTypeChanged();
	void onBindingsClicked();
	void onSettingsClicked();
	void onAutomaticBindingClicked();
	void onClearBindingsClicked();

private:
	void populateDeviceTypes();
	void populatePages();
	void updateHeaderToolButtons();
	void initializeBindingWidgets();
	void reloadBindingWidgets();
	QString getCurrentIOMode() const;
	QString getBindingWidgetIOMode(const InputBindingWidget* widget) const;
	void doDeviceAutomaticBinding(const QString& device);

	Ui::FireWireDeviceWidget m_ui;

	ControllerSettingsWindow* m_dialog;
	std::string m_config_section;
	std::string m_device_type;
	u32 m_port_number;
	QWidget* m_bindings_widget = nullptr;
	QWidget* m_settings_widget = nullptr;
};
