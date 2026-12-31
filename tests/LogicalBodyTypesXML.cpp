#include "LogicalBodyTypes/XMLInteger.h"
#include "LogicalBodyTypes/SurfaceNumbers.h"

#include <gtest/gtest.h>

#include <cstdint>

using LogicalBodyTypes::ParseXMLInteger;

TEST(LogicalBodyTypesXML, AcceptsPaddedNumbersIncludingZero) {
	std::int32_t value = 42;
	ASSERT_TRUE(ParseXMLInteger(" \t0\r\n", value));
	EXPECT_EQ(0, value);
	ASSERT_TRUE(ParseXMLInteger(" +012 ", value));
	EXPECT_EQ(12, value);
	ASSERT_TRUE(ParseXMLInteger("\t-3 ", value));
	EXPECT_EQ(-3, value);
}

TEST(LogicalBodyTypesXML, RejectsIncompleteNumbersWithoutChangingTheOutput) {
	std::int32_t value = 42;
	for (const auto text : {"", " \t", "+", "-", "+-1", "12abc", "1 2", "3.5"}) {
		EXPECT_FALSE(ParseXMLInteger(text, value)) << text;
		EXPECT_EQ(42, value);
	}
}

TEST(LogicalBodyTypesXML, ChecksByteRanges) {
	std::int8_t profile = 0;
	ASSERT_TRUE(ParseXMLInteger("-128", profile));
	EXPECT_EQ(-128, profile);
	EXPECT_FALSE(ParseXMLInteger("-129", profile));
	EXPECT_FALSE(ParseXMLInteger("128", profile));

	std::uint8_t flags = 0;
	ASSERT_TRUE(ParseXMLInteger("255", flags));
	EXPECT_EQ(255, flags);
	EXPECT_FALSE(ParseXMLInteger("256", flags));
	EXPECT_FALSE(ParseXMLInteger("-1", flags));
}

TEST(LogicalBodyTypesXML, Checks32BitRanges) {
	std::int32_t index = 0;
	ASSERT_TRUE(ParseXMLInteger("-2147483648", index));
	EXPECT_EQ(INT32_MIN, index);
	ASSERT_TRUE(ParseXMLInteger("2147483647", index));
	EXPECT_EQ(INT32_MAX, index);
	EXPECT_FALSE(ParseXMLInteger("-2147483649", index));
	EXPECT_FALSE(ParseXMLInteger("2147483648", index));
	EXPECT_EQ(INT32_MAX, index);

	std::uint32_t size = 0;
	ASSERT_TRUE(ParseXMLInteger("4294967295", size));
	EXPECT_EQ(UINT32_MAX, size);
	EXPECT_FALSE(ParseXMLInteger("4294967296", size));
	EXPECT_FALSE(ParseXMLInteger("-1", size));
	EXPECT_EQ(UINT32_MAX, size);
}

TEST(LogicalBodyTypesXML, ConvertsUnsignedBooleansWithoutTruncating) {
	std::uint8_t value = 1;
	ASSERT_TRUE(LogicalBodyTypes::ParseXMLBoolean(" \t0\r\n", value));
	EXPECT_EQ(0, value);
	for (const auto text : {"+1", "256", "4294967295"}) {
		ASSERT_TRUE(LogicalBodyTypes::ParseXMLBoolean(text, value));
		EXPECT_EQ(1, value);
	}
	for (const auto text : {"", "-1", "1abc", "4294967296"}) {
		EXPECT_FALSE(LogicalBodyTypes::ParseXMLBoolean(text, value)) << text;
		EXPECT_EQ(1, value);
	}
}

TEST(LogicalBodyTypesXML, ReadsProfileAndFramesFromSeparateAttributes) {
	const char* profile = "-1";
	const char* frames = "24";
	auto attribute = [&](std::string_view key) -> const char* {
		if (key == "profile") return profile;
		if (key == "framesperdir") return frames;
		if (key == "directions") return "8";
		if (key == "flags") return "0";
		return nullptr;
	};

	LogicalBodyTypes::SurfaceNumbers numbers;
	ASSERT_EQ(nullptr, ParseSurfaceNumbers(attribute, numbers));
	EXPECT_EQ(-1, numbers.profile);
	EXPECT_EQ(24u, numbers.framesPerDir);
	EXPECT_EQ(8u, numbers.directions);
	EXPECT_EQ(0, numbers.flags);

	frames = "256";
	ASSERT_EQ(nullptr, ParseSurfaceNumbers(attribute, numbers));
	EXPECT_EQ(-1, numbers.profile);
	EXPECT_EQ(256u, numbers.framesPerDir);

	frames = "24";
	for (const auto invalid : {"", "x", "128"}) {
		profile = invalid;
		EXPECT_STREQ("Attribute 'profile' doesn't have a valid value!", ParseSurfaceNumbers(attribute, numbers));
	}
	profile = nullptr;
	EXPECT_STREQ("Mandatory attribute missing!", ParseSurfaceNumbers(attribute, numbers));
	profile = "1";
	frames = "-1";
	EXPECT_STREQ("Attribute 'framesperdir' doesn't have a valid value!", ParseSurfaceNumbers(attribute, numbers));
}
