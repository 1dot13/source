#!/usr/bin/env python3
"""Read or edit NPC dialogue grid numbers, including destinations on big maps.

  python tools/npc-grid.py 084.npc
  python tools/npc-grid.py 084.npc --require 7 125000 --goto 8 130001 -o new/084.npc

Records are numbered 0 to 49. Use -1 to clear a grid. Check that the grid is
on the intended map. The script file contains no map dimensions.

Edits always create a new 1.13 (B113) file. Keep the original for older editors.
"""
import argparse
import struct
from pathlib import Path


# TacticalAI/NPC.h and LoadQuoteFile in TacticalAI/NPC.cpp
COUNT = 50
SIGNATURE = b"B113"
LEGACY = struct.Struct("<Hh20sHh4x")
# Flags, item, unchanged conditions and actions, reserved field, action data,
# required grid, destination and the two reserved dialogue levels.
RECORD = struct.Struct("<Hh20sHhiiHH")
NOWHERE = -1
ITEM, REQUIRED, DESTINATION = 1, 5, 6


def read_records(data):
    if data.startswith(SIGNATURE):
        if len(data) != len(SIGNATURE) + COUNT * RECORD.size:
            raise ValueError("expected 50 B113 records")
        return list(RECORD.iter_unpack(data[len(SIGNATURE):]))

    if len(data) != COUNT * LEGACY.size or data.startswith(b"9\x005\x00"):
        raise ValueError("expected a standard 1600-byte NPC file or a B113 file")

    records = []
    for flags, item, fields, dest, action in LEGACY.iter_unpack(data):
        # The old union stored a location as a negative item requirement.
        required = -item if item < 0 else NOWHERE
        if dest >= 160 * 160:
            dest = NOWHERE
        records.append((flags, max(item, 0), fields, 0, action, required, dest, 0, 0))
    return records


def edit(records, changes, field):
    for index, grid in changes:
        if not 0 <= index < COUNT:
            raise ValueError(f"record {index} is outside 0 to {COUNT - 1}")
        if not NOWHERE <= grid < 2000 * 2000:
            raise ValueError(f"grid {grid} is outside the engine limits")
        record = list(records[index])
        if field == REQUIRED and grid != NOWHERE and record[ITEM] > 0:
            raise ValueError(f"record {index} already requires item {record[ITEM]}, which takes priority")
        record[field] = grid
        records[index] = tuple(record)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("input", type=Path)
    parser.add_argument("-o", "--output", type=Path, help="new file for the edited records")
    for option, description in (("--require", "required NPC location"), ("--goto", "walk destination")):
        parser.add_argument(option, nargs=2, type=int, action="append", default=[],
                            metavar=("RECORD", "GRID"), help=description + " (repeatable)")
    args = parser.parse_args()
    if bool(args.require or args.goto) != bool(args.output):
        parser.error("use -o with --require or --goto to write changes")

    try:
        records = read_records(args.input.read_bytes())
        if args.output:
            edit(records, args.require, REQUIRED)
            edit(records, args.goto, DESTINATION)
            data = SIGNATURE + b"".join(RECORD.pack(*row) for row in records)
            with args.output.open("xb") as out:
                out.write(data)
        else:
            print("record  item  required grid  destination")
            for i, row in enumerate(records):
                print(f"{i:6}  {row[ITEM]:4}  {row[REQUIRED]:13}  {row[DESTINATION]:11}")
    except (OSError, ValueError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
