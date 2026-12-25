#include "LogicalBodyTypes/XMLInteger.h"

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
