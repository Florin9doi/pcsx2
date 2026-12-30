// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include <string>
#include <string_view>
#include <vector>

// URL redirection for the i-mode adaptor. The original i-mode servers are long gone, so every URL a game asks for is
// mapped to a replacement server. This file knows nothing about the PS2 side, it only maps strings.
namespace IMode
{
	struct RedirectRule
	{
		std::string from; ///< URL prefix the game asks for, e.g. "http://checkitv.jp.playstation.com/".
		std::string to; ///< Replacement prefix. "{host}" stands for the default host.
	};

	class RedirectTable
	{
	public:
		static constexpr const char* CONFIG_SECTION = "IMode";
		static constexpr const char* CONFIG_KEY_HOST = "DefaultHost";
		static constexpr const char* CONFIG_KEY_RULES = "Redirects";
		static constexpr const char* DEFAULT_HOST = "127.0.0.1:8080";
		static constexpr const char* HOST_PLACEHOLDER = "{host}";

		RedirectTable();
		RedirectTable(std::string default_host, std::vector<RedirectRule> rules);

		/// Rules for the servers used by known games. Used until the user edits the table.
		static std::vector<RedirectRule> GetDefaultRules();

		/// Rules are stored as "from => to" strings in the configuration.
		static bool ParseRule(const std::string_view line, RedirectRule* rule);
		static std::string FormatRule(const RedirectRule& rule);

		/// Reads the current table from the settings.
		static RedirectTable Load();

		/// Maps a URL. The longest matching prefix wins. URLs without a matching rule keep their path and go to the
		/// default host, so the original domain is only ever contacted if a rule explicitly points to it.
		/// Returns an empty string if the URL is not http(s).
		std::string Apply(const std::string_view url) const;

	private:
		std::string m_default_host;
		std::vector<RedirectRule> m_rules;
	};
} // namespace IMode
