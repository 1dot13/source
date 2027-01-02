# Working on JA2 v1.13

For a mod, start with [the modding guide](MODDING.md). Check whether a setting,
table or Lua callback already controls the requested behavior. If so, edit only
the mod's own files. Playtest in a disposable copy. Keep personal profiles,
saves and local paths out of the patch.

## Find the code that runs

Start from an option name, XML tag, Lua function or visible string. Follow it
through the reader to the code that uses it. From the repository root, trace
the overhead health bars in the checked-in revision like this.

```sh
git grep -n -F SHOW_HEALTHBARSOVERHEAD HEAD -- Ja2
git grep -n -F ubShowHealthBarsOnHead HEAD -- Ja2 Tactical
```

| Working on | Start here |
| --- | --- |
| Startup and data loading | `sgp/sgp.cpp` for the virtual file system, `Ja2/GameSettings.cpp` for options, `Ja2/Init.cpp` for external tables |
| Tactical actions and enemy decisions | `Tactical/Soldier Control.cpp`, `Tactical/Weapons.cpp`, `TacticalAI/DecideAction.cpp` |
| Campaign events and scripts | `Strategic/`, `Strategic/LuaInitNPCs.cpp` and the active mod's `Scripts/` |
| Maps and terrain | `TileEngine/worlddef.cpp` for `LoadWorld` and `SaveWorld`, `TileEngine/SaveLoadMap.cpp` for per-sector changes, `TileEngine/renderworld.cpp` and `Editor/` |
| Text | Find the string in `i18n/_EnglishText.cpp` or `i18n/_Ja25EnglishText.cpp`, then trace the table and index to the caller |

Omit `HEAD` to search checked-out files including local edits. For code-only
work, [CI](.github/workflows/build.yml) builds without `gamedir/` and
`gamedir-languages/`. In a sparse checkout, `git show HEAD:path/to/file`
reads a tracked file without checking out the entire data tree.

## Keep the diff focused

- Follow [.editorconfig](.editorconfig) and the surrounding code. C++ files use
  tabs and have mixed encodings. Preserve the file's encoding, byte order
  mark and line endings.
- Add source files to the subsystem's `CMakeLists.txt`. Look in the
  [root build file](CMakeLists.txt) for compile definitions such as `JA2UB` and
  `JA2EDITOR`. Shared code can compile differently in each application.
- Before changing IDs, enum order or stored fields, check table lookups, both
  sides of save/load in `Ja2/SaveLoadGame.cpp` and the affected subsystem.
  Check network messages in `Multiplayer/` if the value crosses the network.
- When changing `i18n/_EnglishText.cpp` or `i18n/_Ja25EnglishText.cpp`, update
  every corresponding language file in the same change. Keep translation
  indexes and format arguments aligned across languages.

## Check the change

For a focused Windows build, use an **x86 MSVC developer shell** with CMake
and Ninja at the source root. Use a fresh build directory. This keeps outputs
there, while the [Visual Studio presets](CMakePresets.json) write executables
to `gamedir/` by default.

```sh
cmake -S . -B build/agent -G Ninja -DCMAKE_BUILD_TYPE=Release -DApplications=JA2 -DJA2_TESTS=ON
cmake --build build/agent --target ja2_tests
ctest --test-dir build/agent --output-on-failure
cmake --build build/agent --target JA2
```

- For shared changes, check the affected targets. Omit `-DApplications=JA2`
  in a fresh directory and build without `--target` for all four applications
  (`JA2`, `JA2UB`, `JA2MAPEDITOR`, `JA2UBMAPEDITOR`).
- [CTest](tests/CMakeLists.txt) currently checks translation tables. For a
  gameplay change, reproduce the case before and after and check a nearby
  case that should stay the same.
- For data paths, run `python .github/scripts/check-data-case.py` from the
  root with Python 3.9+. It checks tracked paths for case collisions in the base
  data and each language overlay. New paths must be in the index to be checked.
- Review `git status --short`, the diff and `git diff --check` (add
  `--cached` for staged changes). Report the targets and checks actually run
  and any behavior that still needs in-game verification.
