// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "Settings/IModeSettingsWidget.h"

#include "pcsx2/Host.h"
#include "pcsx2/SIO/IMode/IModeRedirect.h"

#include <QtCore/QSignalBlocker>
#include <QtWidgets/QFormLayout>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QHeaderView>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QTableWidget>
#include <QtWidgets/QVBoxLayout>

using IMode::RedirectRule;
using IMode::RedirectTable;

IModeSettingsWidget::IModeSettingsWidget(ControllerBindingWidget* parent)
	: ControllerBindingWidget_Base(parent)
{
	QVBoxLayout* layout = new QVBoxLayout(this);

	QLabel* description = new QLabel(tr("The adaptor connects games to the i-mode internet service of a mobile phone. The "
										"original servers no longer exist, so requests are sent to another web server."),
		this);
	description->setWordWrap(true);
	layout->addWidget(description);

	m_host = new QLineEdit(this);
	m_host->setPlaceholderText(QString::fromUtf8(RedirectTable::DEFAULT_HOST));
	m_host->setText(QString::fromStdString(Host::GetBaseStringSettingValue(
		RedirectTable::CONFIG_SECTION, RedirectTable::CONFIG_KEY_HOST, RedirectTable::DEFAULT_HOST)));
	m_host->setToolTip(tr("Host name or address, optionally with a port. Without one, port 80 is used."));
	QFormLayout* form = new QFormLayout();
	form->addRow(tr("Default server:"), m_host);
	layout->addLayout(form);

	m_rules = new QTableWidget(0, 2, this);
	m_rules->setHorizontalHeaderLabels({tr("Address requested by the game"), tr("Redirect to")});
	m_rules->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
	m_rules->verticalHeader()->hide();
	m_rules->setSelectionBehavior(QAbstractItemView::SelectRows);
	layout->addWidget(m_rules, 1);

	QLabel* help = new QLabel(tr("Everything after the listed address is kept, and the longest match is used. {host} stands for "
								 "the default server. Addresses which are not in the table also go to the default server."),
		this);
	help->setWordWrap(true);
	layout->addWidget(help);

	QPushButton* add = new QPushButton(tr("Add"), this);
	QPushButton* remove = new QPushButton(tr("Remove"), this);
	QPushButton* restore = new QPushButton(tr("Restore Defaults"), this);
	QHBoxLayout* buttons = new QHBoxLayout();
	buttons->addWidget(add);
	buttons->addWidget(remove);
	buttons->addStretch(1);
	buttons->addWidget(restore);
	layout->addLayout(buttons);

	std::vector<RedirectRule> rules;
	for (const std::string& line :
		Host::GetBaseStringListSetting(RedirectTable::CONFIG_SECTION, RedirectTable::CONFIG_KEY_RULES))
	{
		RedirectRule rule;
		if (RedirectTable::ParseRule(line, &rule))
			rules.push_back(std::move(rule));
	}
	if (rules.empty())
		rules = RedirectTable::GetDefaultRules();
	for (const RedirectRule& rule : rules)
		addRow(QString::fromStdString(rule.from), QString::fromStdString(rule.to));

	// Not editingFinished: a running game should see the new server even if the focus is still in this field.
	connect(m_host, &QLineEdit::textEdited, this, &IModeSettingsWidget::saveHost);
	connect(m_rules, &QTableWidget::cellChanged, this, &IModeSettingsWidget::saveRules);
	connect(add, &QPushButton::clicked, this, &IModeSettingsWidget::onAddClicked);
	connect(remove, &QPushButton::clicked, this, &IModeSettingsWidget::onRemoveClicked);
	connect(restore, &QPushButton::clicked, this, &IModeSettingsWidget::onRestoreDefaultsClicked);
}

IModeSettingsWidget::~IModeSettingsWidget() = default;

QIcon IModeSettingsWidget::getIcon() const
{
	return QIcon::fromTheme("imode-line");
}

void IModeSettingsWidget::addRow(const QString& from, const QString& to)
{
	const QSignalBlocker blocker(m_rules);
	const int row = m_rules->rowCount();
	m_rules->insertRow(row);
	m_rules->setItem(row, 0, new QTableWidgetItem(from));
	m_rules->setItem(row, 1, new QTableWidgetItem(to));
}

void IModeSettingsWidget::onAddClicked()
{
	// Incomplete rows are not saved, so nothing to do until the user has filled in both columns.
	addRow(QString(), QStringLiteral("http://%1/").arg(QString::fromUtf8(RedirectTable::HOST_PLACEHOLDER)));
	const int row = m_rules->rowCount() - 1;
	m_rules->setCurrentCell(row, 0);
	m_rules->editItem(m_rules->item(row, 0));
}

void IModeSettingsWidget::onRemoveClicked()
{
	const int row = m_rules->currentRow();
	if (row < 0)
		return;

	m_rules->removeRow(row);
	saveRules();
}

void IModeSettingsWidget::onRestoreDefaultsClicked()
{
	m_rules->setRowCount(0);
	for (const RedirectRule& rule : RedirectTable::GetDefaultRules())
		addRow(QString::fromStdString(rule.from), QString::fromStdString(rule.to));
	saveRules();
}

void IModeSettingsWidget::saveHost()
{
	// The adaptor reads the settings again for every request, so there is no need to apply them.
	const std::string host = m_host->text().trimmed().toStdString();
	Host::SetBaseStringSettingValue(RedirectTable::CONFIG_SECTION, RedirectTable::CONFIG_KEY_HOST,
		host.empty() ? RedirectTable::DEFAULT_HOST : host.c_str());
	Host::CommitBaseSettingChanges();
}

void IModeSettingsWidget::saveRules()
{
	std::vector<std::string> lines;
	for (int row = 0; row < m_rules->rowCount(); row++)
	{
		RedirectRule rule = {m_rules->item(row, 0)->text().trimmed().toStdString(),
			m_rules->item(row, 1)->text().trimmed().toStdString()};
		if (!rule.from.empty() && !rule.to.empty())
			lines.push_back(RedirectTable::FormatRule(rule));
	}
	Host::SetBaseStringListSettingValue(RedirectTable::CONFIG_SECTION, RedirectTable::CONFIG_KEY_RULES, lines);
	Host::CommitBaseSettingChanges();
}

#include "moc_IModeSettingsWidget.cpp"
