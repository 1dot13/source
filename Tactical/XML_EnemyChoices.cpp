#include "sgp.h"
#include "FileMan.h"
#include "Strategic Status.h"
#include "Soldier Control.h"
#include "Debug Control.h"
#include "XML.h"

#include <algorithm>
#include <bitset>
#include <climits>
#include <string>
#include <vector>

namespace
{
struct ChoiceTable
{
	const char* listTag;
	const char* rowTag;
	UINT32 rowCount;
};

constexpr ChoiceTable gunChoices = { "ENEMYGUNCHOICESLIST", "ENEMYGUNCHOICES", ARMY_GUN_LEVELS };
constexpr ChoiceTable itemChoices = { "ENEMYITEMCHOICESLIST", "ENEMYITEMCHOICES", MAX_ITEM_TYPES };

// Only canonical bItemNo1 ... bItemNo255 names designate slots. Ignore
// unrelated tags (including names with leading zeros or trailing text).
int ChoiceNumber(const char* name)
{
	if (strncmp(name, "bItemNo", 7) != 0 || name[7] == '0')
		return 0;

	int number = 0;
	for (const char* digit = name + 7; *digit; ++digit)
	{
		if (*digit < '0' || *digit > '9')
			return 0;
		number = number * 10 + (*digit - '0');
		if (number > MAX_ARMY_CHOICES)
			return 0;
	}
	return number;
}

struct ChoiceParser
{
	XML_Parser parser;
	const ChoiceTable& table;
	std::vector<ARMY_GUN_CHOICE_TYPE> rows;
	ARMY_GUN_CHOICE_TYPE row = {};
	std::bitset<MAX_ARMY_CHOICES> present;
	std::string text;
	int depth = 0;
	bool inRow = false;
	std::string error;
	int errorLine = 0;

	ChoiceParser(XML_Parser parser, const ChoiceTable& table)
		: parser(parser), table(table), rows(table.rowCount) {}

	void Fail(const std::string& message)
	{
		error = message;
		errorLine = XML_GetCurrentLineNumber(parser);
	}
};

void XMLCALL StartElement(void* userData, const XML_Char* name, const XML_Char**)
{
	auto& data = *static_cast<ChoiceParser*>(userData);
	if (!data.error.empty())
		return;

	++data.depth;
	if (data.depth == 1 && strcmp(name, data.table.listTag) != 0)
		data.Fail("unexpected choice list");
	else if (data.depth == 2 && strcmp(name, data.table.rowTag) == 0)
	{
		data.inRow = true;
		data.row = {};
		data.row.uiIndex = data.table.rowCount;
		data.present.reset();
	}
	else if (data.inRow && data.depth == 3)
		data.text.clear();
}

void XMLCALL CharacterData(void* userData, const XML_Char* text, int length)
{
	auto& data = *static_cast<ChoiceParser*>(userData);
	if (data.error.empty() && data.inRow && data.depth == 3 && data.text.size() <= MAX_CHAR_DATA_LENGTH)
		data.text.append(text, (std::min)(length, MAX_CHAR_DATA_LENGTH + 1));
}

void ReadProperty(ChoiceParser& data, const char* name)
{
	const bool index = strcmp(name, "uiIndex") == 0;
	const bool count = strcmp(name, "ubChoices") == 0;
	const int number = ChoiceNumber(name);
	if (!index && !count && !number)
		return;

	const char* start = data.text.c_str();
	char* end;
	const long value = strtol(start, &end, index ? 0 : 10);
	const bool valid = data.text.size() <= MAX_CHAR_DATA_LENGTH && end != start &&
		end[strspn(end, " \t\r\n")] == '\0';

	if (index)
	{
		if (valid && value >= 0 && static_cast<UINT32>(value) < data.table.rowCount)
			data.row.uiIndex = static_cast<UINT32>(value);
		else
			data.row.uiIndex = data.table.rowCount; // skip out-of-range rows
	}
	else if (count)
	{
		if (!valid || value < 0 || value > MAX_ARMY_CHOICES)
			data.Fail("ubChoices must be between 0 and " + std::to_string(MAX_ARMY_CHOICES));
		else
			data.row.ubChoices = static_cast<UINT8>(value);
	}
	else
	{
		const bool usable = valid && value >= 0 && value < MAXITEMS;
		data.present.set(number - 1, usable);
		data.row.bItemNo[number - 1] = usable ? static_cast<INT16>(value) : 0;
	}
}

void XMLCALL EndElement(void* userData, const XML_Char* name)
{
	auto& data = *static_cast<ChoiceParser*>(userData);
	if (!data.error.empty())
		return;

	if (data.inRow && data.depth == 3)
		ReadProperty(data, name);
	else if (data.inRow && data.depth == 2)
	{
		data.inRow = false;
		if (data.row.uiIndex < data.table.rowCount)
		{
			// ubChoices defines the weighted prefix. Explicit zeros and repeated
			// IDs are valid, but a missing slot must not add an implicit zero.
			for (int i = 0; i < data.row.ubChoices; ++i)
			{
				if (!data.present[i])
				{
					data.Fail("missing or invalid bItemNo" + std::to_string(i + 1) +
						" for uiIndex " + std::to_string(data.row.uiIndex));
					return;
				}
			}
			data.rows[data.row.uiIndex] = data.row;
		}
	}
	--data.depth;
}

BOOLEAN ReadChoices(const ChoiceTable& table, ARMY_GUN_CHOICE_TYPE* destination, STR fileName)
{
	HWFILE file = FileOpen(fileName, FILE_ACCESS_READ, FALSE);
	if (!file)
		return FALSE;

	XML_Parser parser = XML_ParserCreate(nullptr);
	const UINT32 size = FileGetSize(file);
	void* buffer = nullptr;
	if (parser && size > 0 && size <= INT_MAX)
		buffer = XML_GetBuffer(parser, static_cast<int>(size));
	UINT32 bytesRead = 0;
	const bool loaded = buffer && FileRead(file, buffer, size, &bytesRead) && bytesRead == size;
	FileClose(file);
	if (!loaded)
	{
		if (parser)
			XML_ParserFree(parser);
		return FALSE;
	}

	ChoiceParser data(parser, table);
	XML_SetUserData(parser, &data);
	XML_SetElementHandler(parser, StartElement, EndElement);
	XML_SetCharacterDataHandler(parser, CharacterData);
	if (!XML_ParseBuffer(parser, static_cast<int>(size), TRUE) && data.error.empty())
		data.Fail(XML_ErrorString(XML_GetErrorCode(parser)));
	XML_ParserFree(parser);

	if (!data.error.empty())
	{
		CHAR8 message[512];
		snprintf(message, sizeof(message), "XML error in %s at line %d: %s", fileName, data.errorLine, data.error.c_str());
		LiveMessage(message);
		return FALSE;
	}

	std::copy(data.rows.begin(), data.rows.end(), destination);
	return TRUE;
}

BOOLEAN WriteChoices(const ChoiceTable& table, const ARMY_GUN_CHOICE_TYPE* rows, STR fileName)
{
	HWFILE file = FileOpen(fileName, FILE_ACCESS_WRITE | FILE_CREATE_ALWAYS, FALSE);
	if (!file)
		return FALSE;

	FilePrintf(file, "<%s>\r\n", table.listTag);
	for (UINT32 row = 0; row < table.rowCount; ++row)
	{
		FilePrintf(file, "\t<%s>\r\n", table.rowTag);
		FilePrintf(file, "\t\t<uiIndex>%u</uiIndex>\r\n", row);
		FilePrintf(file, "\t\t<ubChoices>%d</ubChoices>\r\n", rows[row].ubChoices);
		for (int i = 0; i < MAX_ARMY_CHOICES; ++i)
			FilePrintf(file, "\t\t<bItemNo%d>%d</bItemNo%d>\r\n", i + 1, rows[row].bItemNo[i], i + 1);
		FilePrintf(file, "\t</%s>\r\n", table.rowTag);
	}
	FilePrintf(file, "</%s>\r\n", table.listTag);
	FileClose(file);
	return TRUE;
}
}

BOOLEAN ReadInExtendedArmyGunChoicesStats(ARMY_GUN_CHOICE_TYPE* choices, STR fileName)
{
	return ReadChoices(gunChoices, choices, fileName);
}

BOOLEAN ReadInArmyItemChoicesStats(ARMY_GUN_CHOICE_TYPE* choices, STR fileName)
{
	return ReadChoices(itemChoices, choices, fileName);
}

BOOLEAN WriteExtendedArmyGunChoicesStats()
{
	return WriteChoices(gunChoices, gExtendedArmyGunChoices[SOLDIER_CLASS_NONE], "TABLEDATA\\EnemyGunChoices out.xml");
}

BOOLEAN WriteArmyItemChoicesStats()
{
	return WriteChoices(itemChoices, gArmyItemChoices[SOLDIER_CLASS_NONE], "TABLEDATA\\EnemyItemChoices out.xml");
}
