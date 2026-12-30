# Modding JA2 v1.13 with a coding agent

Want to see action points (AP) above a merc's head? JA2 v1.13 already has
an option for that. Try the two-line change below without rebuilding the game,
then use the same search process to find an item field or a scripted event.

## Give the agent a small task

Replace the brackets and point the agent at a working copy of your mod and
the matching source revision. You can paste this into a chat.

> I'm using [JA2 or Unfinished Business, build, language] with [mod and
> version]. I want [what should happen] when [trigger]. Keep [other behavior]
> unchanged. My test folder is [path] and I start the game with [command].
> First show me the file the game reads and the code that uses it. Check for
> an existing setting, XML field or Lua callback. If you can't see my active
> configuration, tell me what you need to verify. Show the smallest diff for
> my mod, a way to test both cases and how to undo it. Leave my main install
> and saves alone.

## Find the active files

Use a separate, playable test copy with its own profile. The repository's
[`gamedir/`](gamedir/) contains release data. You still need the original game
files to play. A mod or [language overlay](gamedir-languages/) can change the
configuration that ships in this tree.

1. Check the launch options and [`Ja2.ini`](gamedir/Ja2.ini) in the game
   directory. Follow `VFS_CONFIG_INI` to the virtual file system (VFS)
   configuration. If `VFS_CONFIG` points to another file, check its
   `[vfs_config]` section too. See `GetRuntimeSettings` in [sgp.cpp](sgp/sgp.cpp).
2. Follow `PROFILES` to each profile's root, locations and mount points. In
   [the stock 1.13 config](gamedir/vfs_config.JA2113.ini), `v113` mounts
   `Data-1.13` and `UserProf` writes to `Profiles/UserProfile_JA2113`. Check
   that your test profile points inside the test copy.
3. If you have [vfstree](vfstree/main.cpp), run it from the test game directory
   with the actual configuration files as separate arguments. For example,
   `vfstree.exe vfs_config.JA2113.ini` lists each visible path, its profile
   and its source. A merged INI key can come from another file.

## Show action points above a merc

In standard JA2 1.13 the [stock options](gamedir/Data-1.13/Ja2_Options.INI)
use mode `1`. In [GameSettings.cpp](Ja2/GameSettings.cpp),
`LoadGameExternalOptions` reads `SHOW_HEALTHBARSOVERHEAD` into
`ubShowHealthBarsOnHead` with a default of `1` and a range of `0` to `3`.
[Interface.cpp](Tactical/Interface.cpp) checks
this field when drawing the selected merc.

1. In the test copy, confirm that `MERGE_INI_FILES` includes `Ja2_Options.ini`.
   [INIReader.cpp](Utils/INIReader.cpp) merges registered files from lower to
   higher priority. The reader used here then loads `Ja2_Options.Override`
   if present. If it sets this key, it takes precedence. Use a clean test
   setup for this example.
2. With the game closed, save a copy of the test profile's `Ja2_Options.ini`
   if it exists. In the stock setup, edit or create
   `Profiles/UserProfile_JA2113/Ja2_Options.ini`. Update the existing key or
   add it under the section below. For a new file, save just these lines as
   plain UTF-8 and check the file name ends in `.ini`.

   ```ini
   [Tactical Interface Settings]
   SHOW_HEALTHBARSOVERHEAD = 3
   ```

3. Restart and select a visible, idle A.I.M. merc on foot. On your turn in
   turn-based combat, look just left of the alternate bars for the AP count.
   In real time the bars should remain and the AP count should disappear.
4. To undo, restore the original test file or remove the file you created
   for this example. Restart and compare with the original display.

## When the change needs XML or Lua

**An item price.** Start from the complete, active
[`TableData/Items/Items.xml`](gamedir/Data-1.13/TableData/Items/Items.xml).
For example, ask the agent to find the Glock 17, confirm its `uiIndex` in
your mod and show a diff changing only that item's `usPrice`. Check that the
Glock 18 stays unchanged.

[Init.cpp](Ja2/Init.cpp) calls `ReadInItemStats` for the base table and may
load localized text separately. [XML_Items.cpp](Utils/XML_Items.cpp) clears
the item array at the start of the base load. A one-item replacement can
therefore remove the other items. Keep the existing `uiIndex` values and row
order. Check that the XML parses and compare both items in the same shop
under the same conditions before and after the edit.

**A sector event.** To change the first liberation reward at Tixa, search
for the callback from the repository root.

```sh
git grep -n -F HandleSectorLiberation HEAD -- "Strategic/Player Command.cpp" Strategic/LuaInitNPCs.cpp gamedir/Data-1.13/Scripts/strategicmap.lua
```

The caller passes the sector coordinates, depth and a flag based on surface
control history. The [Lua bridge](Strategic/LuaInitNPCs.cpp) registers
`AddVolunteers`. In [strategicmap.lua](gamedir/Data-1.13/Scripts/strategicmap.lua),
find the J9 branch under both `fFirstTime` and `bNewSectorZ == 0`. Ask the
agent to change only the `AddVolunteers( 30 )` call in that branch of your
mod's script.

Use a test campaign with the militia volunteer pool enabled so you can see
the difference. `MILITIA_VOLUNTEER_POOL` is off by default and the Features
screen can override it. Restart after editing the script and replay the
same pre-capture save. Only the first surface capture should give the
changed reward. Check recapture and the separate underground reward too.

If the mod needs engine support, see [the source map and build checks](AGENTS.md).
