#pragma once

#include "XMLInteger.h"

namespace LogicalBodyTypes {

struct SurfaceNumbers {
	std::uint8_t flags;
	std::int8_t profile;
	std::uint32_t directions;
	std::uint32_t framesPerDir;
};

// Use the loader's attribute lookup without requiring file or graphics services.
template<typename Lookup>
const char* ParseSurfaceNumbers(Lookup attribute, SurfaceNumbers& numbers) {
	const auto flags = attribute("flags");
	const auto profile = attribute("profile");
	const auto directions = attribute("directions");
	const auto frames = attribute("framesperdir");
	if (!flags || !profile || !directions || !frames) return "Mandatory attribute missing!";

	if (!ParseXMLInteger(flags, numbers.flags)) return "Invalid flags attribute!";
	if (!ParseXMLInteger(profile, numbers.profile)) return "Attribute 'profile' doesn't have a valid value!";
	if (!ParseXMLInteger(directions, numbers.directions)) return "Attribute 'directions' doesn't have a valid value!";
	if (!ParseXMLInteger(frames, numbers.framesPerDir)) return "Attribute 'framesperdir' doesn't have a valid value!";
	return nullptr;
}

}
