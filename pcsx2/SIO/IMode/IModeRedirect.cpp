// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "SIO/IMode/IModeRedirect.h"

#include "Host.h"

#include "common/StringUtil.h"

#include "fmt/format.h"

static constexpr std::string_view RULE_SEPARATOR = "=>";

// Splits "scheme://rest". The scheme is empty if there is none.
static void SplitScheme(const std::string_view url, std::string_view* scheme, std::string_view* rest)
{
	const size_t pos = url.find("://");
	if (pos == std::string_view::npos)
	{
		*scheme = {};
		*rest = url;
	}
	else
	{
		*scheme = url.substr(0, pos);
		*rest = url.substr(pos + 3);
	}
}

static size_t GetHostLength(const std::string_view rest)
{
	const size_t pos = rest.find_first_of("/?#");
	return (pos == std::string_view::npos) ? rest.size() : pos;
}

// Host names are case insensitive, paths are not.
static bool MatchPrefix(const std::string_view rest, const std::string_view prefix)
{
	const size_t host_length = GetHostLength(prefix);
	if (host_length == 0 || rest.size() < prefix.size() ||
		!StringUtil::compareNoCase(rest.substr(0, host_length), prefix.substr(0, host_length)) ||
		rest.substr(host_length, prefix.size() - host_length) != prefix.substr(host_length))
	{
		return false;
	}

	// Only match whole hosts and path components: "ne-net.com" must not match "ne-net.com.example".
	if (rest.size() == prefix.size() || prefix.back() == '/')
		return true;
	const char next = rest[prefix.size()];
	return next == '/' || next == '?' || next == '#' || (next == ':' && host_length == prefix.size());
}

IMode::RedirectTable::RedirectTable()
	: RedirectTable(DEFAULT_HOST, GetDefaultRules())
{
}

IMode::RedirectTable::RedirectTable(std::string default_host, std::vector<RedirectRule> rules)
	: m_default_host(std::move(default_host))
	, m_rules(std::move(rules))
{
	// Accept "http://host/" as well as "host".
	std::string_view scheme, rest;
	SplitScheme(StringUtil::StripWhitespace(m_default_host), &scheme, &rest);
	m_default_host = std::string(rest.substr(0, GetHostLength(rest)));
	if (m_default_host.empty())
		m_default_host = DEFAULT_HOST;
}

std::vector<IMode::RedirectRule> IMode::RedirectTable::GetDefaultRules()
{
	return {
		{"http://checkitv.jp.playstation.com/", "http://{host}/"}, // Check-i-TV (SCPS-11011)
		{"http://www.pg-net.co.jp/", "http://{host}/"}, // America Oudan Ultra Quiz (SLPS-25106)
		{"http://sb0.genki.co.jp/", "http://{host}/"}, // Shutokou Battle 0 (SLPS-25028)
		{"http://moimoi8933.taito.co.jp/", "http://{host}/"}, // Uchuujin tte Naani? (SLPM-62070)
		{"http://ps2.gallopracer.net/", "http://{host}/"}, // Gallop Racer 5 (SLPS-25036)
		{"http://ps2i.genki.co.jp/", "http://{host}/"}, // Tamamayu Monogatari 2 (SLPS-25054)
		{"http://dk-vpachi.isao.net/", "http://{host}/"}, // Neppachi Gold: CR Monster Mansion (SLPS-20212)
		{"http://aba.newtype-i.com/", "http://{host}/"}, // Abarenbou Princess (SLPM-65054)
		{"http://drecla.bandai.co.jp/", "http://{host}/"}, // Jitsumei Jikkyou Keiba: Dream Classic 2001 Spring, 2001 Autumn, 2002 (SLPS-25021, SLPS-25068, SLPS-25125)
	};
}

bool IMode::RedirectTable::ParseRule(const std::string_view line, RedirectRule* rule)
{
	const size_t pos = line.find(RULE_SEPARATOR);
	if (pos == std::string_view::npos)
		return false;

	rule->from = StringUtil::StripWhitespace(line.substr(0, pos));
	rule->to = StringUtil::StripWhitespace(line.substr(pos + RULE_SEPARATOR.size()));
	return !rule->from.empty() && !rule->to.empty();
}

std::string IMode::RedirectTable::FormatRule(const RedirectRule& rule)
{
	return fmt::format("{} {} {}", rule.from, RULE_SEPARATOR, rule.to);
}

IMode::RedirectTable IMode::RedirectTable::Load()
{
	std::vector<RedirectRule> rules;
	for (const std::string& line : Host::GetStringListSetting(CONFIG_SECTION, CONFIG_KEY_RULES))
	{
		RedirectRule rule;
		if (ParseRule(line, &rule))
			rules.push_back(std::move(rule));
	}
	if (rules.empty())
		rules = GetDefaultRules();

	return RedirectTable(Host::GetStringSettingValue(CONFIG_SECTION, CONFIG_KEY_HOST, DEFAULT_HOST), std::move(rules));
}

std::string IMode::RedirectTable::Apply(const std::string_view url) const
{
	std::string_view scheme, rest;
	SplitScheme(url, &scheme, &rest);
	if (GetHostLength(rest) == 0 ||
		(!StringUtil::compareNoCase(scheme, "http") && !StringUtil::compareNoCase(scheme, "https")))
	{
		return {};
	}

	const RedirectRule* best = nullptr;
	std::string_view best_prefix;
	for (const RedirectRule& rule : m_rules)
	{
		std::string_view rule_scheme, prefix;
		SplitScheme(rule.from, &rule_scheme, &prefix);
		if (!rule_scheme.empty() && !StringUtil::compareNoCase(rule_scheme, scheme))
			continue;
		if (prefix.size() > best_prefix.size() && MatchPrefix(rest, prefix))
		{
			best = &rule;
			best_prefix = prefix;
		}
	}

	if (!best)
	{
		const std::string_view path = rest.substr(GetHostLength(rest));
		return fmt::format("http://{}{}{}", m_default_host, path.starts_with('/') ? "" : "/", path);
	}

	std::string target = best->to;
	if (target.find("://") == std::string::npos)
		target.insert(0, "http://");
	for (size_t pos = 0; (pos = target.find(HOST_PLACEHOLDER, pos)) != std::string::npos; pos += m_default_host.size())
		target.replace(pos, std::string_view(HOST_PLACEHOLDER).size(), m_default_host);

	// Join without losing or doubling the slash between both parts.
	std::string_view tail = rest.substr(best_prefix.size());
	if (target.ends_with('/') && tail.starts_with('/'))
		tail.remove_prefix(1);
	else if (!target.ends_with('/') && best_prefix.ends_with('/') && !tail.empty())
		target.push_back('/');
	target.append(tail);
	return target;
}
