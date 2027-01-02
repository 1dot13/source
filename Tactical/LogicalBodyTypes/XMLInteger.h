#pragma once

#include <charconv>
#include <cstdint>
#include <string_view>

namespace LogicalBodyTypes {

template<typename T>
bool ParseXMLInteger(std::string_view text, T& value) {
	constexpr auto whitespace = " \t\r\n";
	const auto first = text.find_first_not_of(whitespace);
	if (first == std::string_view::npos) return false;
	text = text.substr(first, text.find_last_not_of(whitespace) - first + 1);

	// from_chars handles a minus for signed types, but not a leading plus.
	if (text.front() == '+') {
		text.remove_prefix(1);
		if (text.empty() || text.front() == '-') return false;
	}

	T parsed;
	const auto end = text.data() + text.size();
	const auto result = std::from_chars(text.data(), end, parsed);
	if (result.ec != std::errc{} || result.ptr != end) return false;

	value = parsed;
	return true;
}

inline bool ParseXMLBoolean(std::string_view text, std::uint8_t& value) {
	std::uint32_t number;
	if (!ParseXMLInteger(text, number)) return false;
	value = number != 0;
	return true;
}

}
