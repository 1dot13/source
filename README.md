
# JA2 v1.13

<br />
<br />
<br />

<p align="center">
  <img src="ja2v1.13.png" alt="JA2 v1.13">
</p>

<br />
<br />



### Preamble

Jagged Alliance 2 v1.13 is a modification for the Jagged Alliance 2 game.

Original development was done through SVN, this however ended abruptly in 2022, to keep the development going the step to Github has been made.

Feel free to participate in the development!
  
  
For more information you can visit the following locations:
- [The Bear's Pit Forum](https://thepit.ja-galaxy-forum.com) 
- [Jagged Alliance 2 v1.13 - Starter Documentation](https://github.com/1dot13/documentation)
- [How to get: latest 1.13, 7609, feature-descriptions and more](http://thepit.ja-galaxy-forum.com/index.php?t=msg&th=24648&start=0&)
- [JA2 v1.13 pbworks wiki (outdated)](http://ja2v113.pbworks.com/w/page/4218339/FrontPage)
- [The Bear's Pit Discord](https://discord.gg/GqrVZUM)


In case of any issues, look at [Reports](#Reports) or [Participation](#Participation)  

### Downloads

> **Note**
> All-in-one releases come for different languages and include
> JA2 v1.13, the Map Editor and JA2 Unfinished Business.

Visit the [releases page](https://github.com/1dot13/source/releases) to download the latest all-in-one.


### Installation

1. Install the original Jagged Alliance 2
2. Download the latest all-in-one release and copy its content to JA2 game directory.
3. Modify ini settings if you like.
4. Play the game.

   Some additional information on can be found in folder "docs" inside download.  
     
   If you face issues with higher resolutions, alt+tab not working, blackscreen, etc.,  
   run the "cnc-ddraw-config.exe" in game-folder and adjust settings to your liking.  
   (those issues can occur due to the combination of old game and modern OS/hardware, cnc-ddraw helps to avoid those) 


### Gameplay shortcuts

The tactical and strategic map screens support a custom layout for 27 shortcut keys, A–Z and semicolon. To keep their QWERTY positions on an ANSI keyboard using Colemak-DH, add this section to your active `Ja2_Options.INI` and restart the game.

```ini
[Keyboard Settings]
GAMEPLAY_KEY_LAYOUT = QWFPBJLUY:ARSTGMNEIOXCDVZKH
```

For another layout, enter the characters produced with Shift held at the positions `QWERTYUIOPASDFGHJKL:ZXCVBNM`, in that order. Use each uppercase letter and the colon exactly once. The colon represents the semicolon key. In the example above, pressing F invokes the usual E shortcut. Shift, Ctrl and Alt combinations follow the same mapping.

Layouts that move a letter outside these 27 positions, such as Colemak-DH on an ISO keyboard, cannot be mapped in full. Text entry, shortcut labels, function keys and the separate `FAST_FORWARD_KEY` setting stay unchanged. Remove `GAMEPLAY_KEY_LAYOUT` to restore the defaults. Invalid layouts also use the defaults.

### Crash reports

When the game crashes it writes a `crash_report_*.txt` file into the game folder. On the next launch it asks once whether it may send these reports to the developers, and remembers the answer in `telemetry.consent`; delete that file to be asked again.

Every `.exe` comes with a `.pdb` file of the same name. The game itself does not need it: it is what lets the developers read a crash report, and it is large. Keep the `.pdb` files only if you agreed to send crash reports. If you declined, or would rather have the disk space, delete them — the game runs the same without them. An executable whose `.pdb` is missing never asks about crash reports and sends none.


### Visual Studio setup

1. Run `Visual Studio 2019` or newer.
2. Clone and open the location with the source code using one of these two options:
    * Click `Clone a repository`
        * Enter `git@github.com:1dot13/source.git` or `https://github.com/1dot13/source.git` in the Repository location field, select the path you want to clone the repository to and click `Clone`.
        * Double-click on `Folder View` in the `Solution Explorer`
    * Click `Open a local folder`
        * Use this option if you already cloned the repository yourself.
3. Visual Studio detects `CMakePresets.json` and lists the `msvc-*` configurations. Executables are written to `gamedir/`.
4. To build only some applications, or to debug against a different JA2 1.13 install, add/modify a `CMakeUserPresets.json` in the source root that inherits one of the shipped presets and sets the `Applications` and/or `CMAKE_RUNTIME_OUTPUT_DIRECTORY` `cacheVariables`. Language is chosen at runtime, not at configure time.
5. Use `Build -> Build All` to build.


### Reports

For more information and reports, visit [Bug reports at Bear's Pit Forum](http://thepit.ja-galaxy-forum.com/index.php?t=thread&frm_id=216&) or join the [Bear's Pit Discord](https://discord.gg/GqrVZUM "Bear's Pit Discord")


### Participation 

Feel free to participate on GitHub. If you want to know how, or simply wanna share your thoughts on a topic join the [Bear's Pit Discord](https://discord.gg/GqrVZUM "Bear's Pit Discord")


