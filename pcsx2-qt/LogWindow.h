// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Console.h"

#include <QtWidgets/QCheckBox>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QMainWindow>
#include <QtWidgets/QPlainTextEdit>

class LogWindow : public QMainWindow
{
	Q_OBJECT

public:
	LogWindow(bool attach_to_main);
	~LogWindow();

	static void updateSettings();
	static void destroy();

	__fi bool isAttachedToMainWindow() const { return m_attached_to_main_window; }
	void reattachToMainWindow();

	void updateWindowTitle();

private:
	void createUi();

	static void logCallback(LOGLEVEL level, ConsoleColors color, std::string_view message);

protected:
	void closeEvent(QCloseEvent* event);

private Q_SLOTS:
	void onClearTriggered();
	void onSaveTriggered();
	void appendMessage(quint32 level, quint32 color, const QString& message);

private:
	static constexpr int DEFAULT_WIDTH = 750;
	static constexpr int DEFAULT_HEIGHT = 400;

	// A line to type into one of the emulated serial ports.
	enum InputTarget
	{
		INPUT_EE_SIO,
		INPUT_MECHACON_UART,
		INPUT_COUNT
	};
	struct InputRow
	{
		QWidget* widget = nullptr;
		QLineEdit* line = nullptr;
		bool local_echo = false;
		bool newline_on_enter = true;
	};

	void saveSize();
	void restoreSize();
	void createInputRow(InputTarget target);
	void onInputEntered(InputTarget target);
	static const char* inputSettingKey(InputTarget target);

	QPlainTextEdit* m_text;
	QMenu* m_level_menu;
	InputRow m_inputs[INPUT_COUNT];

	bool m_attached_to_main_window = true;
	bool m_destroying = false;
};

extern LogWindow* g_log_window;
