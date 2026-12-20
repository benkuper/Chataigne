#pragma once

namespace PixLite
{
using namespace juce;

inline bool validAddress(const String& address)
{
	const auto octets = StringArray::fromTokens(address, ".", "");
	if (octets.size() != 4 || octets.joinIntoString(".") != address) return false;
	for (const auto& octet : octets)
	{
		if (octet.isEmpty() || octet.length() > 3 || !octet.containsOnly("0123456789")
			|| (octet.length() > 1 && octet.startsWithChar('0')) || octet.getIntValue() > 255) return false;
	}
	return octets[0].getIntValue() > 0 && octets[0].getIntValue() < 224;
}

inline String operatorPath(const String& address, const String& password)
{
	if (!validAddress(address)) return {};
	const auto digest = juce::SHA256(password.toUTF8()).getRawData();
	const auto auth = Base64::toBase64(digest.getData(), digest.getSize())
		.replaceCharacters("+/", "-_").removeCharacters("=");
	return address + ":80/v1.9?user=oper&auth=" + auth;
}

inline bool bounded(const String& message)
{
	if (message.getNumBytesAsUTF8() > 1048576) return false;
	int depth = 0;
	bool started = false;
	bool quoted = false, escape = false;
	for (auto c : message)
	{
		if (!quoted && CharacterFunctions::isWhitespace(c)) continue;
		if (depth == 0)
		{
			if (started || c != '{') return false;
			started = true;
		}
		if (!quoted && c == '\'') return false;
		if (escape) { escape = false; continue; }
		if (quoted && c == '\\') { escape = true; continue; }
		if (c == '"') quoted = !quoted;
		if (quoted) continue;
		if ((c == '{' || c == '[') && ++depth > 32) return false;
		if ((c == '}' || c == ']') && --depth < 0) return false;
	}
	return started && depth == 0 && !quoted;
}

inline bool supported(const var& version)
{
	const auto name = version["prodName"].toString();
	const auto oper = version["operUser"];
	const auto* versions = version["apiVer"].getArray();
	if (!version["prodFamily"].isInt() || int(version["prodFamily"]) != 1349089331
		|| (name != "PixLite A4-S Mk3" && name != "PixLite E16-S Mk3")
		|| !oper["en"].isBool() || !bool(oper["en"]) || !oper["authReqd"].isBool()
		|| versions == nullptr) return false;

	for (const auto& api : *versions)
	{
		const auto* range = api["min"].getArray();
		if (api["maj"].toString() == "v1" && range && range->size() == 2
			&& (*range)[0].isInt() && (*range)[1].isInt()
			&& int((*range)[0]) >= 0 && int((*range)[0]) <= 9 && int((*range)[1]) >= 9) return true;
	}
	return false;
}

struct Snapshot
{
	String model, mode;
	double temperature = 0, cpu = 0;

	bool accept(const var& data, int id)
	{
		if (id < 1 || id > 3 || !data["id"].isInt() || int(data["id"]) != id
			|| data.hasProperty("err") || data.hasProperty("notify")) return false;

		const auto result = data["result"];
		const auto response = data["resp"].toString();
		if (id == 1)
		{
			if (response != "version" || !supported(result)) return false;
			model = result["prodName"].toString();
			return true;
		}
		if (id == 2)
		{
			const auto value = result["status"]["mode"];
			if (response != "statusRead" || !value.isString() || value.toString().isEmpty()) return false;
			mode = value.toString();
			return true;
		}

		const auto dev = result["statistic"]["dev"];
		const auto t = dev["temp"]["current"], usage = dev["cpu"];
		auto numeric = [](const var& v) { return (v.isInt() || v.isDouble()) && std::isfinite(double(v)); };
		if (response != "statisticRead" || !numeric(t) || !numeric(usage)
			|| double(usage) < 0 || double(usage) > 100) return false;
		temperature = double(t);
		cpu = double(usage);
		return true;
	}
};
}
